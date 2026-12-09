/*
 * P16 WP3.5: the port's own sector read.
 *
 * psyqo's read action (cdrom-device-readsectors.cpp) aborts on a Complete before its own Pause ("got CDROM complete
 * in wrong state"). The stock PCSX-Redux app (before its October 2026 CD rewrite) posts a response that arrives while
 * another one is queued (upstream fix 7d3bf4bd0 "a CD response queued behind an older one is not posted"), so the play
 * our music's Pause leaves armed lands inside the next read's SETLOC interrupt and is served to the read in state
 * SETMODE; platform/irq_guard.cpp runs at interrupt entry only and cannot see it (P12b "PCSX-Redux runs"). A console
 * and DuckStation never send that Complete.
 *
 * This is psyqo's action, copied, with the one change: a Complete in the read's early states is dropped and counted
 * (g_ps1CdReadStray) instead of aborting; the read's own Complete, in PAUSE_ACK, is untouched. The rest - commands,
 * the DMA of each sector, the Pause at the end, the dataReady handling - is psyqo's, verbatim.
 */
#include <EASTL/atomic.h>

#include <common/hardware/dma.h>
#include <psyqo/cdrom-device.hh>
#include <psyqo/hardware/cdrom.hh>
#include <psyqo/hardware/sbus.hh>
#include <psyqo/kernel.hh>
#include <psyqo/msf.hh>

#include "platform/cdread.hh"

#include <psyqo/kernel.hh>

extern psyqo::CDRomDevice *g_ps1CDRom; /* main.cpp */

volatile uint32_t g_ps1CdReadStray;
/* blocking-read census (reads, sectors, vertical blanks spent waiting): load-time evidence */
volatile uint32_t g_srCdReads, g_srCdSectors, g_srCdVblanks;
alignas(4) uint8_t g_srSector2k[2048];
#include <psyqo/gpu.hh>
extern psyqo::GPU *g_ps1GPU;

namespace {

enum class SrReadState : uint8_t {
    IDLE,
    SETLOC,
    SETMODE,
    READ,
    READ_ACK,
    PAUSE,
    PAUSE_ACK,
};

class SrReadAction : public psyqo::CDRomDevice::Action<SrReadState> {
  public:
    SrReadAction() : Action("SrReadAction") {}
    void start(psyqo::CDRomDevice *device, uint32_t sector, uint32_t count, void *buffer,
               eastl::function<void(bool)> &&callback) {
        psyqo::Kernel::assert(device->isIdle(), "sr_cdReadSectors called while another action is in progress");
        registerMe(device);
        setCallback(eastl::move(callback));
        setState(SrReadState::SETLOC);
        m_count = count;
        m_ptr = reinterpret_cast<uint8_t *>(buffer);
        m_mode = device->isDoubleSpeed() ? 0x80 : 0;
        eastl::atomic_signal_fence(eastl::memory_order_release);
        psyqo::MSF msf(sector + 150);
        uint8_t bcd[3];
        msf.toBCD(bcd);
        psyqo::Hardware::CDRom::Command.send(psyqo::Hardware::CDRom::CDL::SETLOC, bcd[0], bcd[1], bcd[2]);
    }
    bool dataReady(const psyqo::CDRomDevice::Response &) override {
        // A sector can land behind the Pause when the last interrupt was served late.
        if (getState() == SrReadState::PAUSE || getState() == SrReadState::PAUSE_ACK) {
            psyqo::Hardware::CDRom::Ctrl.throwAway();
            psyqo::Hardware::CDRom::DataRequest = 0;
            psyqo::Hardware::CDRom::InterruptControl.throwAway();
            return false;
        }
        psyqo::Kernel::assert(getState() == SrReadState::READ_ACK, "SrReadAction got CDROM dataReady in wrong state");
        psyqo::Hardware::CDRom::Ctrl.throwAway();
        psyqo::Hardware::CDRom::DataRequest = 0;
        psyqo::Hardware::CDRom::InterruptControl.throwAway();
        psyqo::Hardware::CDRom::DataRequest = 0x80;
        psyqo::Hardware::SBus::Dev5Ctrl = 0x20943;
        psyqo::Hardware::SBus::ComCtrl = 0x132c;
        DMA_CTRL[DMA_CDROM].MADR = reinterpret_cast<uintptr_t>(m_ptr);
        DMA_CTRL[DMA_CDROM].BCR = 512 | 0x10000;
        psyqo::Kernel::dmaReleaseBarrier();
        DMA_CTRL[DMA_CDROM].CHCR = 0x11000000;
        m_ptr += 2048;
        if (--m_count == 0) {
            setState(SrReadState::PAUSE);
            psyqo::Hardware::CDRom::Command.send(psyqo::Hardware::CDRom::CDL::PAUSE);
        }
        eastl::atomic_signal_fence(eastl::memory_order_release);
        return false;
    }
    bool complete(const psyqo::CDRomDevice::Response &) override {
        // P16 WP3.5: the old PCSX-Redux model's stray, before the read's own Pause. Dropped: the read's sectors
        // still come and its Pause's Complete, in PAUSE_ACK, finishes it.
        if (getState() != SrReadState::PAUSE_ACK) {
            g_ps1CdReadStray = g_ps1CdReadStray + 1;
            return false;
        }
        setSuccess(true);
        return true;
    }
    bool acknowledge(const psyqo::CDRomDevice::Response &) override {
        switch (getState()) {
            case SrReadState::SETLOC:
                setState(SrReadState::SETMODE);
                psyqo::Hardware::CDRom::Command.send(psyqo::Hardware::CDRom::CDL::SETMODE, m_mode);
                break;
            case SrReadState::SETMODE:
                setState(SrReadState::READ);
                psyqo::Hardware::CDRom::Command.send(psyqo::Hardware::CDRom::CDL::READN);
                break;
            case SrReadState::READ:
                setState(SrReadState::READ_ACK);
                break;
            case SrReadState::PAUSE:
                setState(SrReadState::PAUSE_ACK);
                break;
            default:
                psyqo::Kernel::abort("SrReadAction got CDROM acknowledge in wrong state");
                break;
        }
        return false;
    }

  private:
    uint32_t m_count = 0;
    uint8_t *m_ptr = nullptr;
    uint8_t m_mode = 0x80;
};

SrReadAction s_read;
void (*s_preReadHook)() = nullptr;

constexpr uint32_t kMaxFtbFiles = 192;
struct FtbEntry {
    uint32_t hash, lba, size;
};
FtbEntry s_ftb[kMaxFtbFiles];
uint32_t s_ftbCount = 0;

inline uint32_t ftbLe32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

uint32_t ftbHashCont(uint32_t h, const char *s) {
    for (; *s; ++s) {
        char c = *s;
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        h = (h ^ (uint8_t)c) * 16777619u;
    }
    return h;
}
uint32_t ftbHash(const char *s) { return ftbHashCont(2166136261u, s); }

}  // namespace

void sr_ftbBind(const uint8_t *ftb, uint32_t files) {
    if (!ftb) {
        s_ftbCount = 0;
        return;
    }
    if (files > kMaxFtbFiles) files = kMaxFtbFiles;
    for (uint32_t i = 0; i < files; ++i) {
        const uint8_t *e = ftb + 16u + i * 12u;
        s_ftb[i].hash = ftbLe32(e);
        s_ftb[i].lba = ftbLe32(e + 4);
        s_ftb[i].size = ftbLe32(e + 8);
    }
    s_ftbCount = files;
}

bool sr_ftbFind(const char *name, uint32_t *lba, uint32_t *size) {
    if (!name || !s_ftbCount) return false;
    const uint32_t want = ftbHash(name);
    for (uint32_t i = 0; i < s_ftbCount; ++i) {
        if (s_ftb[i].hash != want) continue;
        if (lba) *lba = s_ftb[i].lba;
        if (size) *size = s_ftb[i].size;
        return true;
    }
    /* Full all-zones discs place secondary assets in DATA/ so root stays <= 1 ISO sector for retail SCPH-101 BIOS! */
    const uint32_t wantData = ftbHashCont(ftbHash("DATA/"), name);
    for (uint32_t i = 0; i < s_ftbCount; ++i) {
        if (s_ftb[i].hash != wantData) continue;
        if (lba) *lba = s_ftb[i].lba;
        if (size) *size = s_ftb[i].size;
        return true;
    }
    return false;
}

uint32_t sr_ftbCount() { return s_ftbCount; }

void sr_cdSetPreReadHook(void (*fn)()) { s_preReadHook = fn; }

void sr_cdReadSectors(uint32_t lba, uint32_t count, void *dst, eastl::function<void(bool)> &&callback) {
    if (s_preReadHook) s_preReadHook();
    psyqo::Kernel::assert(g_ps1CDRom && g_ps1CDRom->isIdle(), "sr_cdReadSectors called with a pending action");
    s_read.start(g_ps1CDRom, lba, count, dst, eastl::move(callback));
}

bool sr_cdReadBlocking(uint32_t lba, uint32_t count, void *dst) {
    bool done = false, success = false;
    const uint32_t v0 = g_ps1GPU ? g_ps1GPU->getFrameCount() : 0;
    g_srCdReads = g_srCdReads + 1;
    g_srCdSectors = g_srCdSectors + count;
    sr_cdReadSectors(lba, count, dst, [&done, &success](bool ok) {
        success = ok;
        done = true;
    });
    while (!done) psyqo::Kernel::Internal::pumpCallbacks();
    /* The Pause Complete can arrive before the last sector's CD DMA has drained; a following read that
     * reprograms CD DMA while channel 3 is busy dies in its first dataReady (bench, 2026-12-01). */
    while (DMA_CTRL[DMA_CDROM].CHCR & 0x01000000) {
    }
    if (g_ps1GPU) g_srCdVblanks = g_srCdVblanks + (g_ps1GPU->getFrameCount() - v0);
    return success;
}
