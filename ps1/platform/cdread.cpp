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

#include "srbuild.h"
#include "platform/cdread.hh"
#include "platform/perf.hh"
#include "render/loading.hh"

#include <psyqo/kernel.hh>

extern psyqo::CDRomDevice *g_ps1CDRom; /* main.cpp */

volatile uint32_t g_ps1CdReadStray;
/* blocking-read census (reads, sectors, vertical blanks spent waiting): load-time evidence */
volatile uint32_t g_srCdReads, g_srCdSectors, g_srCdVblanks, g_srCdRetries, g_srCdAborts, g_srCdGiveUps;
/* ~3 s plus one 2x-speed sector time (1/150 s = 105 lines) per sector of the read */
constexpr uint32_t kCdWaitHbl = 3u * 15734u, kCdSectorHbl = 105u;
static uint32_t s_waitHbl;
volatile uint32_t g_srCdDropTest;
alignas(4) uint8_t g_srSector2k[2048];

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
        m_abort = false;
        eastl::atomic_signal_fence(eastl::memory_order_release);
        psyqo::MSF msf(sector + 150);
        uint8_t bcd[3];
        msf.toBCD(bcd);
        psyqo::Hardware::CDRom::Command.send(psyqo::Hardware::CDRom::CDL::SETLOC, bcd[0], bcd[1], bcd[2]);
    }
    /* docs/ports/rsdk-common/40: from the main loop when the drive has not answered in time. PAUSE always answers;
     * the next response of any kind ends the action with success false through psyqo's own IRQ path. */
    void abort() {
        psyqo::Kernel::fastEnterCriticalSection();
        m_abort = true;
        psyqo::Hardware::CDRom::Command.send(psyqo::Hardware::CDRom::CDL::PAUSE);
        psyqo::Kernel::fastLeaveCriticalSection();
    }
    bool aborted() {
        if (!m_abort) return false;
        m_abort = false;
        setSuccess(false);
        return true;
    }
    bool dataReady(const psyqo::CDRomDevice::Response &) override {
        if (m_abort) {
            psyqo::Hardware::CDRom::Ctrl.throwAway();
            psyqo::Hardware::CDRom::DataRequest = 0;
            psyqo::Hardware::CDRom::InterruptControl.throwAway();
            return aborted();
        }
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
        if (aborted()) return true;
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
        if (aborted()) return true;
        switch (getState()) {
            case SrReadState::SETLOC:
                setState(SrReadState::SETMODE);
                psyqo::Hardware::CDRom::Command.send(psyqo::Hardware::CDRom::CDL::SETMODE, m_mode);
                break;
            case SrReadState::SETMODE:
                setState(SrReadState::READ);
#if SR_DEBUG_OVERLAY || SR_TEST
                /* test aid (SRDEBUG.TXT cddrop=N): read N loses its READN, as a drive that drops a command */
                if (g_srCdDropTest && --g_srCdDropTest == 0) break;
#endif
                psyqo::Hardware::CDRom::Command.send(psyqo::Hardware::CDRom::CDL::READN);
                break;
            case SrReadState::READ:
                setState(SrReadState::READ_ACK);
                break;
            case SrReadState::PAUSE:
                setState(SrReadState::PAUSE_ACK);
                break;
            default:
                /* an answer the read did not ask for: end it as a failure (sr_cdReadBlocking retries) */
                setSuccess(false);
                return true;
        }
        return false;
    }

  private:
    uint32_t m_count = 0;
    uint8_t *m_ptr = nullptr;
    uint8_t m_mode = 0x80;
    volatile bool m_abort = false;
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
    g_srCdReads = g_srCdReads + 1;
    g_srCdSectors = g_srCdSectors + count;
    /* docs/ports/rsdk-common/40: every CD wait is bounded. A read the drive does not finish in ~3 s is aborted (a
     * PAUSE always answers), and one that does not even answer that is given up; then the read is issued again,
     * up to three times, before the caller sees a failure. */
    for (int attempt = 0; attempt < 3; attempt++) {
        if (attempt) g_srCdRetries = g_srCdRetries + 1;
        volatile bool done = false;
        bool success = false;
        sr_cdReadSectors(lba, count, dst, [&done, &success](bool ok) {
            success = ok;
            done = true;
        });
        uint32_t last = sr::lines(), waited = 0;
        bool abortSent = false, gaveUp = false;
        while (!done) {
            psyqo::Kernel::Internal::pumpCallbacks();
            sr::loadingTick();
            const uint32_t now = sr::lines();
            const uint32_t d = (now - last) & 0xFFFFu;
            waited += d;
            s_waitHbl += d;
            last = now;
            if (waited > kCdWaitHbl + count * kCdSectorHbl) {
                waited = 0;
                if (!abortSent) {
                    abortSent = true;
                    g_srCdAborts = g_srCdAborts + 1;
                    s_read.abort();
                } else {
                    g_srCdGiveUps = g_srCdGiveUps + 1;
                    gaveUp = true;
                    break;
                }
            }
        }
        /* The Pause Complete can arrive before the last sector's CD DMA has drained; a following read that
         * reprograms CD DMA while channel 3 is busy dies in its first dataReady (bench, 2026-12-01). */
        for (uint32_t spin = 0; (DMA_CTRL[DMA_CDROM].CHCR & 0x01000000) && spin < 0x100000u; spin++) {
        }
        g_srCdVblanks = s_waitHbl / 263u; /* total wait in NTSC frames (load-time evidence) */
        if (gaveUp) return false; /* the device still holds the action: retrying would assert */
        if (success) return true;
    }
    return false;
}
