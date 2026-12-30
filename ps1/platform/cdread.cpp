#include <psyqo/xprintf.h>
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
 * (g_ps1CdReadStray) instead of aborting; the read's own Complete, in PAUSE_ACK, is untouched.
 *
 * REG-180, a console and a disc that reads badly (psx-spx cdromdrive.md, "ReadN" and "Buffer Overrun Timings"; Sonic R's
 * SR-005):
 *  - a drive does not queue sectors: a data ready served late is followed by the newest one, those between are skipped
 *    without an error. So sectors are read whole (mode bit 5) and the address in each header is compared with the
 *    expected one: an earlier sector is dropped, a later one makes the drive seek back (at most kMaxReseeks a run);
 *  - a sector it cannot read is tried again by the drive itself, silently. A read that fails, or brings no sector for a
 *    while, goes on from the last good sector at single speed, with more patience each time (cdRead).
 *
 * REG-182: a sector can also arrive damaged without an error (a drive that corrects wrongly, a sector overwritten in the
 * controller while it is copied). Each one carries a CRC of its subheader and data (psx-spx cdromformat.md, "EDC"): it
 * is worked out over what landed in RAM, and a sector that fails is read again.
 */
#include <EASTL/atomic.h>

#include <common/hardware/dma.h>
#include <psyqo/cdrom-device.hh>
#include <psyqo/gpu.hh>
#include <psyqo/hardware/cdrom.hh>
#include <psyqo/hardware/sbus.hh>
#include <psyqo/kernel.hh>
#include <psyqo/msf.hh>

#include "srbuild.h"
#include "platform/cdread.hh"
#include "platform/perf.hh"
#include "render/disc_error.hh"
#include "render/loading.hh"

#include <psyqo/kernel.hh>

extern psyqo::CDRomDevice *g_ps1CDRom; /* main.cpp */

volatile uint32_t g_ps1CdReadStray;
/* blocking-read census (reads, sectors, vertical blanks spent waiting): load-time evidence */
volatile uint32_t g_srCdReads, g_srCdSectors, g_srCdVblanks, g_srCdRetries, g_srCdAborts, g_srCdGiveUps;
/* ~3 s without a sector: the first attempt's patience */
constexpr uint32_t kCdWaitHbl = 3u * 15734u;
static uint32_t s_waitHbl;
volatile uint32_t g_srCdSkips; /* sectors the drive skipped, each read again */
volatile uint32_t g_srCdBad; /* sectors that arrived damaged, each read again */
volatile uint32_t g_srCdDropTest, g_srCdDropMore, g_srCdRetryTest, g_srCdStallTest, g_srCdBadTest, g_srCdBadMade, g_srCdSum;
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
    RESEEK, /* the drive skipped a sector: its Pause, then SETLOC again */
    RESEEK_ACK,
};
constexpr uint32_t kMaxReseeks = 16;

/* a damaged sector counts as this many skips: after 4 the run is tried again at single speed */
constexpr uint32_t kBadReseeks = 5;

struct EdcTable {
    uint32_t t[256];
    constexpr EdcTable() : t() {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t e = i;
            for (int k = 0; k < 8; k++) e = (e >> 1) ^ ((e & 1u) ? 0xD8018001u : 0u);
            t[i] = e;
        }
    }
};
constexpr EdcTable kEdc;

/* the sector's CRC over whole words, about 0.9 ms for a sector, of the 6.7 ms the drive takes */
__attribute__((optimize("O2"))) uint32_t edc(uint32_t e, const uint32_t *p, uint32_t words) {
    const uint32_t *const t = kEdc.t;
    for (const uint32_t *const end = p + words; p != end; p++) {
        e ^= *p;
        e = (e >> 8) ^ t[e & 255u];
        e = (e >> 8) ^ t[e & 255u];
        e = (e >> 8) ^ t[e & 255u];
        e = (e >> 8) ^ t[e & 255u];
    }
    return e;
}

inline uint32_t bcd(uint32_t v) { return (v >> 4 & 15u) * 10u + (v & 15u); }

class SrReadAction : public psyqo::CDRomDevice::Action<SrReadState> {
  public:
    SrReadAction() : Action("SrReadAction") {}
    /* P18 R9: where the sectors go. One command for a whole transfer: a command costs ~11 vertical blanks (SETLOC, the
     * seek and the PAUSE), 16 KiB of data only 3 to 4, so chunked loads spent three quarters of their time restarting.
     *  - plain (m_ring 0, m_bytes null): sector i at buffer + 2048 i;
     *  - ring (m_ring sectors at buffer): sr_cdStream's consumer frees them; the drive outrunning it pauses the read;
     *  - bytes: an unaligned byte range, its first and last sector through g_srSector2k. */
    uint32_t m_ring = 0;
    volatile uint32_t m_got = 0, m_freed = 0;
    uint8_t *m_bytes = nullptr;
    uint32_t m_skip = 0, m_len = 0;
    void plain() {
        m_ring = 0;
        m_bytes = nullptr;
    }
    static void dmaDrained() {
        for (uint32_t spin = 0; (DMA_CTRL[DMA_CDROM].CHCR & 0x01000000) && spin < 0x100000u; spin++) {
        }
    }

    /* sectors m_got .. count - 1 of the run at `sector`: what an attempt before this one brought stays */
    void start(uint32_t sector, uint32_t count, void *buffer, bool slow, eastl::function<void(bool)> &&callback) {
        registerMe(g_ps1CDRom);
        setCallback(eastl::move(callback));
        m_lba = sector + 150u;
        m_count = count;
        m_ptr = reinterpret_cast<uint8_t *>(buffer);
        m_mode = slow ? 0x20 : 0xA0;
        m_reseeks = 0;
        m_abort = false;
        eastl::atomic_signal_fence(eastl::memory_order_release);
        seek();
    }
    void seek() {
        setState(SrReadState::SETLOC);
        psyqo::MSF msf(m_lba + m_got);
        uint8_t b[3];
        msf.toBCD(b);
        psyqo::Hardware::CDRom::Command.send(psyqo::Hardware::CDRom::CDL::SETLOC, b[0], b[1], b[2]);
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
    static void fifoDma(void *to, uint32_t words) {
        DMA_CTRL[DMA_CDROM].MADR = reinterpret_cast<uintptr_t>(to);
        DMA_CTRL[DMA_CDROM].BCR = words | 0x10000;
        psyqo::Kernel::dmaReleaseBarrier();
        DMA_CTRL[DMA_CDROM].CHCR = 0x11000000;
        dmaDrained();
    }
    void pause(SrReadState s) {
        setState(s);
        psyqo::Hardware::CDRom::Command.send(psyqo::Hardware::CDRom::CDL::PAUSE);
    }
    bool dataReady(const psyqo::CDRomDevice::Response &) override {
        using namespace psyqo::Hardware;
#if SR_DEBUG_OVERLAY || SR_TEST
        /* test aid (SRDEBUG.TXT cdstall=N): every Nth sector is served three sector times late, so the drive skips */
        if (g_srCdStallTest && getState() == SrReadState::READ_ACK && m_got && ++s_stall % g_srCdStallTest == 0)
            for (uint32_t t = sr::lines(); ((sr::lines() - t) & 0xFFFFu) < 330u;) {
            }
#endif
        CDRom::Ctrl.throwAway();
        CDRom::DataRequest = 0;
        CDRom::InterruptControl.throwAway();
        // A sector can land behind a Pause when the last interrupt was served late.
        if (m_abort || getState() != SrReadState::READ_ACK) return aborted();
        const uint32_t idx = m_got;
        if (m_ring && idx - m_freed >= m_ring) { /* the consumer is late: stop here, cdRead goes on from it */
            pause(SrReadState::PAUSE);
            return false;
        }
        CDRom::DataRequest = 0x80;
        SBus::Dev5Ctrl = 0x20943;
        /* as psyqo since nugget def3aede: 32 cycles a word instead of the BIOS setting's 68; the CPU is stopped for the
         * transfer in both cases. Put back at once: with 0x1323 the SPU loses half of the 32-bit writes. */
        SBus::ComCtrl = 0x1323;
        for (uint32_t spin = 0; !(CDRom::Ctrl.access() & 0x40) && spin < 4096u; spin++) { /* DRQSTS: there is data */
        }
        uint32_t head[3]; /* minute, second, frame, mode; the subheader twice */
        fifoDma(head, 3);
        psyqo::Kernel::dmaAcquireBarrier();
        const uint32_t h = head[0];
        const int32_t ahead = (int32_t)((bcd(h) * 60u + bcd(h >> 8)) * 75u + bcd(h >> 16) - m_lba - idx);
        if (ahead == 0) {
            uint8_t *to = m_ptr + (m_ring ? idx % m_ring : idx) * 2048u;
            if (m_bytes) {
                const uint32_t at = idx * 2048u;
                to = (at < m_skip || at + 2048u > m_skip + m_len) ? g_srSector2k : m_bytes + (at - m_skip);
            }
            fifoDma(to, 512);
            uint32_t want;
            fifoDma(&want, 1);
            psyqo::Kernel::dmaAcquireBarrier();
#if SR_DEBUG_OVERLAY || SR_TEST
            /* test aid (SRDEBUG.TXT cdbad=N): every Nth sector arrives with one word wrong */
            if (g_srCdBadTest && ++s_badAt % g_srCdBadTest == 0) {
                g_srCdBadMade = g_srCdBadMade + 1;
                reinterpret_cast<uint32_t *>(to)[s_badAt * 37u & 511u] ^= 0x00FFFF00u;
            }
#endif
            const uint32_t crc = edc(edc(0, head + 1, 2), reinterpret_cast<const uint32_t *>(to), 512);
            if (crc == want) {
#if SR_DEBUG_OVERLAY || SR_TEST
                g_srCdSum = g_srCdSum + crc; /* what the game was given: the same with and without damaged sectors */
#endif
                if (idx == 0 && m_bytes && m_skip) /* the first sector, whole in the bounce buffer */
                    __builtin_memcpy(m_bytes, g_srSector2k + m_skip, 2048u - m_skip);
                m_got = idx + 1;
                if (idx + 1 == m_count) pause(SrReadState::PAUSE);
            } else {
                g_srCdBad = g_srCdBad + 1;
                m_reseeks += kBadReseeks - 1u;
                pause(SrReadState::RESEEK);
            }
        } else if (ahead > 0) {
            g_srCdSkips = g_srCdSkips + 1;
            pause(SrReadState::RESEEK);
        }
        SBus::ComCtrl = 0x132c;
        CDRom::DataRequest = 0; /* the error correction's 276 bytes stay unread */
        eastl::atomic_signal_fence(eastl::memory_order_release);
        return false;
    }
    /* INT4, the end of a track the music may have left behind: nothing to a read */
    bool end(const psyqo::CDRomDevice::Response &) override { return aborted(); }
    bool complete(const psyqo::CDRomDevice::Response &) override {
        if (aborted()) return true;
        // P16 WP3.5: the old PCSX-Redux model's stray, before the read's own Pause. Dropped: the read's sectors
        // still come and its Pause's Complete, in PAUSE_ACK, finishes it.
        if (getState() == SrReadState::RESEEK_ACK) {
            setSuccess(false);
            if (++m_reseeks > kMaxReseeks) return true;
            seek();
            return false;
        }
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
                if (g_srCdDropTest && --g_srCdDropTest == 0) {
                    if (g_srCdDropMore) {
                        g_srCdDropMore = g_srCdDropMore - 1;
                        g_srCdDropTest = 1;
                    }
                    break;
                }
#endif
                psyqo::Hardware::CDRom::Command.send(psyqo::Hardware::CDRom::CDL::READN);
                break;
            case SrReadState::READ:
                setState(SrReadState::READ_ACK);
                break;
            case SrReadState::PAUSE:
                setState(SrReadState::PAUSE_ACK);
                break;
            case SrReadState::RESEEK:
                setState(SrReadState::RESEEK_ACK);
                break;
            default:
                /* an answer the read did not ask for: end it as a failure (cdRead goes on) */
                setSuccess(false);
                return true;
        }
        return false;
    }

  private:
    uint32_t m_lba = 0, m_count = 0, m_reseeks = 0;
#if SR_DEBUG_OVERLAY || SR_TEST
    uint32_t s_stall = 0, s_badAt = 0;
#endif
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

static bool s_fullDisc;
void sr_ftbFullDisc(bool full) { s_fullDisc = full; }
bool sr_ftbNeed(const char *name, uint32_t *lba, uint32_t *size) {
    if (sr_ftbFind(name, lba, size)) return true;
    if (s_fullDisc) sr::discFileMissing(name);
    return false;
}

uint32_t sr_ftbCount() { return s_ftbCount; }

void sr_cdSetPreReadHook(void (*fn)()) { s_preReadHook = fn; }
static void (*s_waitHook)();
void sr_cdSetWaitHook(void (*fn)()) { s_waitHook = fn; }

/* One attempt at the rest of a run, to its end. docs/ports/rsdk-common/40: every CD wait is bounded. A read that brings
 * no sector for `patience` is aborted (a PAUSE always answers), and one that does not even answer that is given up.
 * 1 = done, 0 = failed, -1 = given up (the device still holds the action: retrying would assert). */
static int cdRun(uint32_t lba, uint32_t count, void *dst, bool slow, uint32_t patience, void (*poll)(void *), void *ctx) {
    volatile bool done = false;
    bool success = false;
    if (s_preReadHook) s_preReadHook();
    s_read.start(lba, count, dst, slow, [&done, &success](bool ok) {
        success = ok;
        done = true;
    });
    uint32_t last = sr::lines(), waited = 0, got = s_read.m_got;
    bool abortSent = false;
    int ret = -2;
    while (!done) {
        psyqo::Kernel::Internal::pumpCallbacks();
        if (poll) poll(ctx);
        sr::loadingTick();
        {   /* a frame of the reads' time is over: the sounds go on */
            static uint32_t s_frame;
            const uint32_t f = *const_cast<const volatile uint32_t *>(&psyqoFrameCounter);
            if (f != s_frame) {
                s_frame = f;
                if (s_waitHook) s_waitHook();
            }
        }
        const uint32_t now = sr::lines();
        const uint32_t d = (now - last) & 0xFFFFu;
        waited += d;
        s_waitHbl += d;
        last = now;
        if (got != s_read.m_got) {
            got = s_read.m_got;
            waited = 0;
        }
        if (waited > patience) {
            waited = 0;
            if (!abortSent) {
                abortSent = true;
                g_srCdAborts = g_srCdAborts + 1;
                s_read.abort();
            } else {
                g_srCdGiveUps = g_srCdGiveUps + 1;
                ret = -1;
                break;
            }
        }
    }
    /* The Pause Complete can arrive before the last sector's CD DMA has drained; a following read that
     * reprograms CD DMA while channel 3 is busy dies in its first dataReady (bench, 2026-12-01). */
    SrReadAction::dmaDrained();
    g_srCdVblanks = s_waitHbl / 263u; /* total wait in NTSC frames (load-time evidence) */
    return ret == -1 ? -1 : success ? 1 : 0;
}

/* three attempts failed. After the player's START the drive starts afresh: it refuses to read after its lid was open */
static void cdFailed(int r) {
    sr::discReadError(r == 0);
    volatile bool done = false;
    g_ps1CDRom->reset([&done](bool) { done = true; });
    for (uint32_t from = *const_cast<const volatile uint32_t *>(&psyqoFrameCounter); !done;) {
        psyqo::Kernel::Internal::pumpCallbacks();
        /* the reset still holds the drive after 10 s: nothing more can be asked of it */
        if (*const_cast<const volatile uint32_t *>(&psyqoFrameCounter) - from > 600u) sr::discReadError(false);
    }
}

/* A run of sectors through as many attempts as it takes; what one brought is kept. Three in a row that bring nothing
 * (about 3, 6 and 9 s: a drive searches a bad sector by itself) show the player the disc error screen. After the first
 * failure the rest is read at single speed, which a worn drive or a bad burn stands better.
 * false only when the consumer of a ring took no more. */
static bool cdRead(uint32_t lba, uint32_t count, void *dst, void (*poll)(void *), void *ctx) {
    g_srCdReads = g_srCdReads + 1;
    g_srCdSectors = g_srCdSectors + count;
    s_read.m_got = s_read.m_freed = 0;
    bool slow = false;
    for (uint32_t fails = 0;;) {
        const uint32_t from = s_read.m_got;
        const int r = cdRun(lba, count, dst, slow, kCdWaitHbl * (fails + 1u), poll, ctx);
        if (poll) poll(ctx);
        if (r >= 0 && s_read.m_got == count) return true;
        if (r > 0) { /* the ring was full */
            if (s_read.m_got - s_read.m_freed >= s_read.m_ring) return false;
            continue;
        }
        slow = true;
        fails = s_read.m_got != from ? 0 : fails + 1;
        if (r < 0 || fails == 3) {
            cdFailed(r);
            fails = 0;
        } else {
            g_srCdRetries = g_srCdRetries + 1;
        }
    }
}

/* the sector g_srSector2k holds whole (one-sector reads of the same place come from memory), else kNoSector */
constexpr uint32_t kNoSector = 0xFFFFFFFFu;
static uint32_t s_sector2kLba = kNoSector;

void sr_cdCensusBegin() { g_srCdReads = g_srCdSectors = g_srCdVblanks = s_waitHbl = 0; }

bool sr_cdReadBlocking(uint32_t lba, uint32_t count, void *dst) {
    const bool bounce = dst == g_srSector2k;
    if (bounce && count == 1 && lba == s_sector2kLba) return true;
    if (bounce) s_sector2kLba = kNoSector;
    s_read.plain();
    cdRead(lba, count, dst, nullptr, nullptr);
    if (bounce && count == 1) s_sector2kLba = lba;
    return true;
}

bool sr_cdReadBytes(uint32_t lba, uint32_t off, uint32_t size, void *dst) {
    if (!size) return true;
    lba += off >> 11;
    off &= 2047u;
    uint8_t *d = static_cast<uint8_t *>(dst);
    const uint32_t count = (off + size + 2047u) >> 11;
    if (count == 1) {
        if (!sr_cdReadBlocking(lba, 1, g_srSector2k)) return false;
        __builtin_memcpy(d, g_srSector2k + off, size);
        return true;
    }
    const uint32_t end = (off + size) & 2047u;
    if ((reinterpret_cast<uintptr_t>(d) - off) & 3u) { /* the DMA needs whole words: sector by sector */
        for (uint32_t at = 0; at < size;) {
            const uint32_t in = (off + at) & 2047u;
            const uint32_t take = 2048u - in < size - at ? 2048u - in : size - at;
            if (!sr_cdReadBlocking(lba + ((off + at) >> 11), 1, g_srSector2k)) return false;
            __builtin_memcpy(d + at, g_srSector2k + in, take);
            at += take;
        }
        return true;
    }
    s_sector2kLba = kNoSector;
    s_read.m_ring = 0;
    s_read.m_bytes = d;
    s_read.m_skip = off;
    s_read.m_len = size;
    cdRead(lba, count, d, nullptr, nullptr);
    s_read.plain();
    if (end) {
        __builtin_memcpy(d + size - end, g_srSector2k, end);
        s_sector2kLba = lba + count - 1;
    }
    return true;
}

namespace {
struct StreamCtx {
    SrCdSink sink;
    void *user;
    uint8_t *buf;
    uint32_t half, count, done; /* sectors; done: given to the sink, from the start of the whole transfer */
    bool ok;
};
void streamPoll(void *p) {
    StreamCtx &c = *static_cast<StreamCtx *>(p);
    for (;;) {
        uint32_t n = c.count - c.done;
        if (n > c.half) n = c.half;
        if (!n || !c.ok || s_read.m_got - c.done < n) return;
        /* the DMA of the piece's last sector may still run when it is also the newest one */
        if (s_read.m_got == c.done + n) SrReadAction::dmaDrained();
        if (!c.sink(c.user, c.buf + (c.done % (2u * c.half)) * 2048u, c.done, n)) c.ok = false;
        c.done += n;
        s_read.m_freed = c.done;
    }
}
}  // namespace

bool sr_cdStream(uint32_t lba, uint32_t count, void *buf, uint32_t bufSectors, SrCdSink sink, void *user) {
    StreamCtx c = {sink, user, static_cast<uint8_t *>(buf), bufSectors / 2u, count, 0, true};
    if (!c.half || buf == g_srSector2k) return false;
    s_read.plain();
    s_read.m_ring = 2u * c.half;
    const bool ok = cdRead(lba, count, buf, streamPoll, &c);
    s_read.plain();
    return ok && c.ok;
}
