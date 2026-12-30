/*
 * P10 WP3: Hardened 8x-interleaved CD-XA music streamer for Sonic Rush PS1.
 * Ported from RSDKv5-ps1/ps1/xa_music.cpp with MUSIC.TBL v2, bounded two-stage
 * CdlPause abort recovery (docs/ports/rsdk-common/40-cd-lost-answer-recovery.md),
 * exact sector loop jumps, and zero-seek CdlSetfilter Ch0 <-> Ch1 dual-layer switching.
 */
#include "audio/xa_music.hh"
#include "srbuild.h"
#include "audio/snd_out_ps1.hh"
#include "platform/cdread.hh"
#include "platform/perf.hh"

#include <EASTL/atomic.h>
#include <stdlib.h>
#include <string.h>

#include <psyqo/cdrom-device.hh>
#include <psyqo/gpu.hh>
#include <psyqo/hardware/cdrom.hh>
#include <psyqo/kernel.hh>
#include <psyqo/msf.hh>
#include <psyqo/xprintf.h>

extern psyqo::CDRomDevice *g_ps1CDRom;
extern psyqo::GPU *g_ps1GPU;
extern "C" void ps1_sound_sequencer(void);   /* dreamcast/game/sound/sound.c */
extern "C" void *snd_out_read_file(const char *path, uint32_t off, uint32_t size);

volatile uint32_t g_srXaReady = 0;
volatile uint32_t g_srXaStarts = 0;
volatile uint32_t g_srXaLoops = 0;
volatile uint32_t g_srXaEnds = 0;
volatile uint32_t g_srXaLayerSwitches = 0;
volatile uint32_t g_srXaPauses = 0;
volatile uint32_t g_srXaResumes = 0;
volatile uint32_t g_srXaForcedStops = 0;
volatile uint32_t g_srXaAborts = 0;
volatile uint32_t g_srXaGiveUps = 0;
volatile uint32_t g_srXaLost = 0;     /* the drive ended the play by itself: a bad place on the disc, the lid (REG-181) */
volatile uint32_t g_srXaLostTest = 0; /* debug/test: it does so N frames from now */
volatile uint32_t g_srXaUnderruns = 0;
volatile int32_t g_srXaLate = -1; /* rows the count was ahead of the drive at the last check */
volatile int32_t g_srXaTrack = -1;
volatile int32_t g_srXaChannel = -1;

using psyqo::Hardware::CDRom::CDL;

namespace {

#define XA_MODE       0xE8u /* 2x speed | XA-ADPCM | 2340-byte sectors | XA filter */
#define XA_INTERLEAVE 8u
#define XA_MAX_FILES  16u
#define XA_MAX_TRACKS 132u
#define XA_WAIT_HBL   (3u * 15734u) /* ~3 s bounded CD wait */
#define XA_END_ROWS   6u            /* a one-shot plays this much longer when the drive has not told its place yet */
#define XA_LOCP_LINES 12000u        /* 0.76 s after a start or a jump: the seek is over, ask the drive where it is */
#define SEAM_HBL      800u          /* 1 XA row (53 ms) */
#define SEAM_HOLD_HBL 200u          /* ~1/4 row drive refill hold */

struct MusicRec {
    uint32_t hash;
    char slug[24];
    uint8_t file;
    uint8_t channel;
    uint16_t flags;
    uint32_t startRow;
    uint32_t audioRows;
    uint32_t loopStart;
    uint32_t loopEnd;
};
static_assert(sizeof(MusicRec) == 48, "MUSIC.TBL v2 record");

/* what stays of a record: a third of its size (the slug's hash stands for its 24 characters: the 123 differ) */
struct Track {
    uint32_t hash;
    uint8_t file;
    uint8_t channel;
    uint16_t startRow, audioRows, loopStart, loopEnd; /* rows of 8 sectors: a file is under 65,535 (checked at load) */
};
Track s_tracks[XA_MAX_TRACKS];
uint32_t s_trackCount = 0;
uint32_t s_fileCount = 0;
uint32_t s_fileLba[XA_MAX_FILES];
bool s_ready = false;

inline uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
inline uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
inline uint32_t hblNow() { return sr::lines(); }
inline uint32_t hblSince(uint32_t t0) { return (sr::lines() - t0) & 0xFFFFu; }

enum class XaState : uint8_t {
    IDLE,
    SETLOC,
    SETFILTER,
    SETMODE,
    READS,
    PLAYING,
    SWITCH_FILTER,
    GETLOC,
    LOOP_SETLOC,
    LOOP_READS,
    PAUSE,
    PAUSE_ACK,
};

struct Xa {
    volatile bool running = false;
    volatile bool ended = false;
    volatile bool paused = false;
    volatile bool stopping = false;
    volatile bool lost = false; /* the play ended with an error, not by our pause */
    uint8_t lostWait = 0;
    int track = -1;
    uint8_t fileNo = 0;
    uint8_t channel = 0;
    bool loop = false;
    uint32_t startRow = 0;
    uint32_t audioRows = 0;
    uint32_t loopStart = 0;
    uint32_t loopEnd = 0;
    uint32_t resumeRow = 0;
    volatile uint32_t posBase = 0;
    volatile uint32_t posT0 = 0;    /* line counter at the last roll of posLines */
    volatile uint32_t posLines = 0; /* lines played since posBase, up to posT0 */
    volatile bool located = false;  /* the count was set from the drive's own position (REG-096) */
    uint32_t askAt = 0;             /* posLines of the next question */
    volatile uint32_t seamMode = 0;
    uint32_t seamT0 = 0;
    struct {
        bool on;
        int track;
        bool loop;
        int channel; /* -1: the track's own; else a layer chosen while the start was deferred (RV-62) */
    } pend = {false, -1, false, -1};
    bool resumeAfterRead = false; /* paused by a data read (PS1XaStopForFileRead): PS1XaService resumes it */
};
Xa s_xa;

uint32_t rowLba(uint8_t fileNo, uint8_t channel, uint32_t row) {
    if (fileNo == 0 || fileNo > s_fileCount) return 0;
    return s_fileLba[fileNo - 1] + row * XA_INTERLEAVE + (uint32_t)channel;
}

/* GetlocP's answer while the track plays (REG-096): track, index, the place in the track (3), the place on the disc (3),
 * BCD. The count of rows starts with the read command, 0.1 to 0.4 s before the drive's seek ends. */
void setPositionFrom(uint32_t mm, uint32_t ss, uint32_t ff) {
    const auto dec = [](uint32_t v) { return (v >> 4) * 10u + (v & 15u); };
    const uint32_t lba = (dec(mm) * 60u + dec(ss)) * 75u + dec(ff) - 150u;
    const uint32_t first = rowLba(s_xa.fileNo, 0, s_xa.startRow);
    const uint32_t line = hblNow();
    const uint32_t counted = s_xa.posBase + (s_xa.posLines + ((line - s_xa.posT0) & 0xFFFFu)) / 839u;
    const uint32_t row = (lba - first) / XA_INTERLEAVE;
    if (lba < first || row > counted + 2u || row + 60u < counted) return; /* still seeking: asked again */
    s_xa.located = true;
    g_srXaLate = (int32_t)(counted - row);
    s_xa.posBase = row;
    s_xa.posLines = (lba - first) % XA_INTERLEAVE * 105u;
    s_xa.posT0 = line;
}

void sendSetloc(uint32_t lba) {
    psyqo::MSF msf(lba + 150u);
    uint8_t bcd[3];
    msf.toBCD(bcd);
    psyqo::Hardware::CDRom::Command.send(CDL::SETLOC, bcd[0], bcd[1], bcd[2]);
}

class XaAction : public psyqo::CDRomDevice::Action<XaState> {
  public:
    XaAction() : Action("SrXaAction") {}

    bool isPlaying() const { return getState() == XaState::PLAYING; }
    bool isStreaming() const {
        const XaState s = getState();
        return s == XaState::PLAYING || s == XaState::GETLOC || s == XaState::SWITCH_FILTER;
    }

    void requestPosition() {
        psyqo::Kernel::fastEnterCriticalSection();
        if (getState() == XaState::PLAYING && !m_pauseRequested) {
            setState(XaState::GETLOC);
            psyqo::Hardware::CDRom::Command.send(CDL::GETLOCP);
        }
        psyqo::Kernel::fastLeaveCriticalSection();
    }

    void start(uint32_t lba) {
        registerMe(g_ps1CDRom);
        setCallback([](bool ok) {
            if (!ok && !s_xa.stopping && !s_xa.paused) s_xa.lost = true;
            s_xa.running = false;
            eastl::atomic_signal_fence(eastl::memory_order_release);
        });
        setState(XaState::SETLOC);
        sendSetloc(lba);
    }

    void requestPause() {
        psyqo::Kernel::fastEnterCriticalSection();
        m_pauseRequested = true;
        if (getState() == XaState::PLAYING) {
            setState(XaState::PAUSE);
            psyqo::Hardware::CDRom::Command.send(CDL::PAUSE);
        }
        psyqo::Kernel::fastLeaveCriticalSection();
    }

    /* Zero-seek channel filter update while streaming (Water Palace / Dead Line dual layers). */
    bool requestSwitchChannel(uint8_t newChannel) {
        bool ok = false;
        psyqo::Kernel::fastEnterCriticalSection();
        if (getState() == XaState::PLAYING && !m_pauseRequested) {
            s_xa.channel = newChannel;
            g_srXaChannel = (int32_t)newChannel;
            setState(XaState::SWITCH_FILTER);
            psyqo::Hardware::CDRom::Command.send(CDL::SETFILTER, s_xa.fileNo, newChannel);
            ok = true;
        }
        psyqo::Kernel::fastLeaveCriticalSection();
        return ok;
    }

    /* Loop jump directly inside the live action without tearing down the CD stream. */
    bool requestLoopJump(uint32_t targetLba) {
        bool ok = false;
        psyqo::Kernel::fastEnterCriticalSection();
        if (getState() == XaState::PLAYING && !m_pauseRequested) {
            setState(XaState::LOOP_SETLOC);
            sendSetloc(targetLba);
            ok = true;
        }
        psyqo::Kernel::fastLeaveCriticalSection();
        return ok;
    }

    void clearPauseRequest() { m_pauseRequested = false; }
    void clearAbort() { m_abort = false; }

    void abort() {
        psyqo::Kernel::fastEnterCriticalSection();
        m_abort = true;
        m_pauseRequested = true;
        psyqo::Hardware::CDRom::Command.send(CDL::PAUSE);
        psyqo::Kernel::fastLeaveCriticalSection();
    }

    bool aborted() {
        if (!m_abort) return false;
        m_abort = false;
        setSuccess(false);
        return true;
    }

    bool dataReady(const psyqo::CDRomDevice::Response &) override {
        /* Drain any stray data sector cleanly. */
        psyqo::Hardware::CDRom::Ctrl.throwAway();
        psyqo::Hardware::CDRom::DataRequest = 0;
        psyqo::Hardware::CDRom::InterruptControl.throwAway();
        return aborted();
    }

    bool complete(const psyqo::CDRomDevice::Response &) override {
        if (aborted()) return true;
        if (getState() != XaState::PAUSE_ACK) return false;
        setSuccess(true);
        return true;
    }

    bool acknowledge(const psyqo::CDRomDevice::Response &response) override {
        if (aborted()) return true;
        switch (getState()) {
            case XaState::SETLOC:
                setState(XaState::SETFILTER);
                psyqo::Hardware::CDRom::Command.send(CDL::SETFILTER, s_xa.fileNo, s_xa.channel);
                break;
            case XaState::SETFILTER:
                setState(XaState::SETMODE);
                psyqo::Hardware::CDRom::Command.send(CDL::SETMODE, XA_MODE);
                break;
            case XaState::SETMODE:
                setState(XaState::READS);
                psyqo::Hardware::CDRom::Command.send(CDL::READS);
                break;
            case XaState::GETLOC:
                if (!m_pauseRequested) setPositionFrom(response[5], response[6], response[7]);
                [[fallthrough]];
            case XaState::SWITCH_FILTER:
                if (m_pauseRequested) {
                    setState(XaState::PAUSE);
                    psyqo::Hardware::CDRom::Command.send(CDL::PAUSE);
                } else {
                    setState(XaState::PLAYING);
                }
                break;
            case XaState::LOOP_SETLOC:
                setState(XaState::LOOP_READS);
                psyqo::Hardware::CDRom::Command.send(CDL::READS);
                break;
            case XaState::READS:
            case XaState::LOOP_READS:
                s_xa.posLines = 0;
                s_xa.posT0 = hblNow();
                s_xa.located = false;
                if (getState() == XaState::LOOP_READS) {
                    s_xa.seamMode = 2;
                    s_xa.seamT0 = hblNow();
                }
                if (m_pauseRequested) {
                    setState(XaState::PAUSE);
                    psyqo::Hardware::CDRom::Command.send(CDL::PAUSE);
                } else {
                    setState(XaState::PLAYING);
                }
                break;
            case XaState::PAUSE:
                setState(XaState::PAUSE_ACK);
                break;
            default:
                break;
        }
        return false;
    }

  private:
    volatile bool m_pauseRequested = false;
    volatile bool m_abort = false;
};

XaAction s_action;

/* Custom Demute action (INT3 ack only; psyqo's unmute() wrongly waits for INT2). */
enum class DemuteState : uint8_t { IDLE, DEMUTE };
class DemuteAction : public psyqo::CDRomDevice::Action<DemuteState> {
  public:
    DemuteAction() : Action("SrDemuteAction") {}
    void start(volatile bool *done) {
        registerMe(g_ps1CDRom);
        m_done = done;
        setCallback([this](bool) {
            *m_done = true;
            eastl::atomic_signal_fence(eastl::memory_order_release);
        });
        setState(DemuteState::DEMUTE);
        psyqo::Hardware::CDRom::Command.send(CDL::UNMUTE);
    }
    bool acknowledge(const psyqo::CDRomDevice::Response &) override {
        setSuccess(true);
        return true;
    }

  private:
    volatile bool *m_done = nullptr;
};

DemuteAction s_demute;

void waitIdle() {
    uint32_t last = hblNow(), waited = 0;
    bool aborted = false;
    while (s_xa.running && g_ps1GPU) {
        g_ps1GPU->pumpCallbacks();
        const uint32_t now = hblNow();
        waited += (now - last) & 0xFFFFu;
        last = now;
        if (waited > XA_WAIT_HBL) {
            waited = 0;
            if (!aborted) {
                aborted = true;
                g_srXaAborts = g_srXaAborts + 1u;
                s_action.abort();
            } else {
                g_srXaGiveUps = g_srXaGiveUps + 1u;
                s_xa.running = false;
                break;
            }
        }
    }
}

uint32_t currentRows() {
    uint32_t rows = s_xa.posBase;
    if (s_xa.running && !s_xa.paused && !s_xa.ended && s_action.isStreaming()) {
        /* 15,734.27 lines/s over 18.75 rows/s = 839.16 lines a row. Not GPU::now(): it stands still in a load, so a
         * track started after one counted the load as played and ended that much early (RV-99), and it runs 0.7 % fast */
        rows += (s_xa.posLines + hblSince(s_xa.posT0)) / 4u * 100u / 20979u;
    }
    return rows;
}

void startStreamAt(uint32_t rowOffset) {
    const uint32_t lba = rowLba(s_xa.fileNo, s_xa.channel, s_xa.startRow + rowOffset);
    if (!lba) return;
    s_xa.stopping = false;
    s_xa.lost = false;
    s_xa.lostWait = 0;
    s_xa.running = true;
    s_xa.posBase = rowOffset;
    s_xa.posLines = 0;
    s_xa.posT0 = hblNow();
    s_xa.located = false;
    s_action.clearPauseRequest();
    s_action.clearAbort();
    eastl::atomic_signal_fence(eastl::memory_order_release);
    s_action.start(lba);
}

}  // namespace

uint32_t PS1SlugHash(const char *s) {
    if (s[0] == '#') {
        uint32_t v = 0;
        for (unsigned i = 1; i <= 8u && s[i]; i++) v = v << 4 | (uint32_t)(s[i] <= '9' ? s[i] - '0' : s[i] - 'a' + 10);
        return v;
    }
    uint32_t h = 0x811c9dc5u;
    for (unsigned i = 0; i < 24u && s[i]; i++) h = (h ^ (uint8_t)s[i]) * 0x01000193u;
    return h;
}

bool PS1XaInit() {
    if (s_ready) return true;
    if (!g_ps1CDRom || !g_ps1GPU) return false;

    uint32_t lba = 0, sz = 0;
    if (!sr_ftbNeed("MUSIC.TBL", &lba, &sz) || sz < 24u) {
        printf("SRUSH xa: MUSIC.TBL not on disc\n");
        return false;
    }
    void *mark = nullptr;
    uint8_t *raw = static_cast<uint8_t *>(ps1AudioReadTemp("MUSIC.TBL", &sz, &mark));
    if (!raw) return false;
    const uint16_t ver = le16(raw + 12);
    const uint16_t il = le16(raw + 14);
    const uint32_t nf = le32(raw + 16);
    const uint32_t recOff = 24u + nf * 4u;
    if (memcmp(raw, "MUSIC-TBL", 9) != 0 || ver != 2u || il != XA_INTERLEAVE || nf == 0 || nf > XA_MAX_FILES ||
        recOff > sz) {
        ps1AudioReleaseTemp(mark);
        return false;
    }

    s_fileCount = nf;
    uint32_t presentFiles = 0;
    for (uint32_t i = 0; i < nf; ++i) {
        char fname[16];
        snprintf(fname, sizeof(fname), "MUSIC%02u.XA", (unsigned)(i + 1u));
        uint32_t flba = 0, fsz = 0;
        if (sr_ftbFind(fname, &flba, &fsz) && flba != 0) {
            s_fileLba[i] = flba;
            ++presentFiles;
        } else {
            s_fileLba[i] = 0;
        }
    }

    const uint32_t nRec = (sz - recOff) / sizeof(MusicRec);
    s_trackCount = nRec > XA_MAX_TRACKS ? XA_MAX_TRACKS : nRec;
    for (uint32_t i = 0; i < s_trackCount; ++i) {
        MusicRec r;
        memcpy(&r, raw + recOff + i * sizeof(MusicRec), sizeof(r));
        s_tracks[i] = {PS1SlugHash(r.slug), r.file, r.channel, (uint16_t)r.startRow, (uint16_t)r.audioRows, (uint16_t)r.loopStart,
                       (uint16_t)r.loopEnd};
        if (r.startRow > 0xFFFEu || r.audioRows > 0xFFFEu) printf("SRUSH xa: track %u out of range\n", (unsigned)i);
    }
    ps1AudioReleaseTemp(mark);

    /* Demute CD-XA audio output on the CD-ROM controller. */
    static volatile bool s_demuted = false;
    s_demuted = false;
    s_demute.start(&s_demuted);
    {
        /* bounded (docs/ports/rsdk-common/40): a drive that never answers the demute must not stop the boot */
        uint32_t last = hblNow(), waited = 0;
        while (!s_demuted && waited < XA_WAIT_HBL) {
            g_ps1GPU->pumpCallbacks();
            const uint32_t now = hblNow();
            waited += (now - last) & 0xFFFFu;
            last = now;
        }
        if (!s_demuted) {
            printf("SRUSH xa: no answer to the demute: music off\n");
            return false;
        }
    }

    sr_cdSetPreReadHook(PS1XaStopForFileRead);
    sr_cdSetWaitHook(ps1_sound_sequencer);
    s_ready = true;
    g_srXaReady = 1;
    printf("SRUSH xa: ready (%u tracks, %u/%u XA files on disc)\n",
           (unsigned)s_trackCount, (unsigned)presentFiles, (unsigned)s_fileCount);
    return true;
}

int PS1XaFindTrack(const char *slug) {
    if (!s_ready || !slug || !slug[0]) return -1;
    const uint32_t h = PS1SlugHash(slug);
    for (uint32_t i = 0; i < s_trackCount; ++i)
        if (s_tracks[i].hash == h) return (int)i;
    return -1;
}

void PS1XaPlay(int track, bool loop) {
    if (!s_ready || !g_ps1CDRom || track < 0 || (uint32_t)track >= s_trackCount) return;
    const Track &r = s_tracks[track];
    if (r.file == 0 || r.file > s_fileCount || s_fileLba[r.file - 1] == 0) return;

    if (s_xa.running) {
        PS1XaStopAsync();
        s_xa.pend = {true, track, loop, -1};
        return;
    }
    const int pendCh = s_xa.pend.channel;
    s_xa.pend.on = false;
    s_xa.pend.channel = -1;
    s_xa.resumeAfterRead = false;
    s_xa.track = track;
    s_xa.fileNo = r.file;
    s_xa.channel = pendCh >= 0 ? (uint8_t)pendCh : r.channel;
    s_xa.startRow = r.startRow;
    s_xa.audioRows = r.audioRows;
    s_xa.loopStart = r.loopStart;
    s_xa.loopEnd = r.loopEnd;
    s_xa.loop = loop && (r.loopStart != 0xFFFFu) && (r.loopEnd != 0xFFFFu) && (r.loopEnd > r.loopStart);
    s_xa.ended = false;
    s_xa.paused = false;
    s_xa.resumeRow = 0;
    s_xa.seamMode = 0;

    g_srXaStarts = g_srXaStarts + 1u;
    g_srXaTrack = track;
    g_srXaChannel = (int32_t)s_xa.channel;
    startStreamAt(0);
}

int PS1XaTrackChannel(int track) {
    if (!s_ready || track < 0 || (uint32_t)track >= s_trackCount) return 0;
    return s_tracks[track].channel;
}

bool PS1XaSetChannel(uint8_t newChannel) {
    if (!s_ready || newChannel >= XA_INTERLEAVE) return false;
    if (s_xa.pend.on) {
        /* the requested track starts once the old one has stopped: the layer belongs to it, not to the old one */
        s_xa.pend.channel = (int)newChannel;
        g_srXaChannel = (int32_t)newChannel;
        return true;
    }
    if (s_xa.channel == newChannel) return true;
    if (!s_xa.running || s_xa.stopping || s_xa.paused || s_xa.ended) {
        s_xa.channel = newChannel;
        g_srXaChannel = (int32_t)newChannel;
        return false;
    }
    if (s_action.requestSwitchChannel(newChannel)) {
        g_srXaLayerSwitches = g_srXaLayerSwitches + 1u;
        return true;
    }
    return false;
}

void PS1XaStop() {
    s_xa.pend.on = false;
    s_xa.pend.channel = -1;
    s_xa.resumeAfterRead = false;
    if (s_xa.running) {
        if (!s_xa.stopping) s_action.requestPause();
        waitIdle();
    }
    s_xa.stopping = false;
    s_xa.lost = false;
    s_xa.paused = false;
    s_xa.seamMode = 0;
}

void PS1XaStopAsync() {
    s_xa.pend.on = false;
    s_xa.lost = false;
    if (s_xa.running && !s_xa.stopping) {
        s_action.requestPause();
        s_xa.stopping = true;
    }
    s_xa.paused = false;
    s_xa.seamMode = 0;
}

void PS1XaPause() {
    s_xa.resumeAfterRead = false; /* the game's own pause wins over a read's */
    if (s_xa.running && !s_xa.ended && !s_xa.paused) {
        psyqo::Kernel::fastEnterCriticalSection(); /* the drive's answer may set the count */
        s_xa.resumeRow = currentRows();
        psyqo::Kernel::fastLeaveCriticalSection();
        if (s_xa.audioRows && s_xa.resumeRow >= s_xa.audioRows) {
            s_xa.resumeRow = s_xa.loop ? s_xa.loopStart : (s_xa.audioRows - 1u);
        }
        s_action.requestPause();
        waitIdle();
        s_xa.paused = true;
        s_xa.seamMode = 0;
        g_srXaPauses = g_srXaPauses + 1u;
    }
}

void PS1XaResume() {
    if (s_xa.paused && !s_xa.running && s_xa.track >= 0) {
        s_xa.paused = false;
        s_xa.seamMode = 0;
        g_srXaResumes = g_srXaResumes + 1u;
        startStreamAt(s_xa.resumeRow);
    }
}

void PS1XaService() {
    if (!s_ready) return;
    if (s_xa.resumeAfterRead && !s_xa.running && s_xa.paused) {
        /* a data read paused the music (one frame's loads are done): continue from the paused row */
        s_xa.resumeAfterRead = false;
        PS1XaResume();
        return;
    }
    if (!s_xa.running) {
        s_xa.stopping = false;
        if (s_xa.pend.on) {
            const int tr = s_xa.pend.track;
            const bool lp = s_xa.pend.loop;
            s_xa.pend.on = false;
            PS1XaPlay(tr, lp);
        } else if (s_xa.lost && !s_xa.paused && !s_xa.ended && ++s_xa.lostWait == 30u) {
            /* half a second later on from a little behind the bad place */
            uint32_t row = s_xa.posBase + s_xa.posLines / 839u + 19u;
            g_srXaLost = g_srXaLost + 1u;
            if (s_xa.loop && row >= s_xa.loopEnd) row = s_xa.loopStart;
            if (s_xa.audioRows && row >= s_xa.audioRows) s_xa.ended = true;
            else startStreamAt(row);
        }
        return;
    }
    if (s_xa.stopping || s_xa.paused || s_xa.ended || !s_action.isPlaying()) return;
#if SR_DEBUG_OVERLAY || SR_TEST
    if (g_srXaLostTest && --g_srXaLostTest == 0) {
        s_action.abort();
        return;
    }
#endif

    /* every frame: the line counter is 16 bits (4.2 s). Playing: no command is pending, so its answer cannot write these */
    const uint32_t line = hblNow();
    s_xa.posLines = s_xa.posLines + ((line - s_xa.posT0) & 0xFFFFu);
    s_xa.posT0 = line;
    const uint32_t rows = currentRows();
    if (s_xa.loop) {
        if (rows >= s_xa.loopEnd) {
            const uint32_t target = rowLba(s_xa.fileNo, s_xa.channel, s_xa.startRow + s_xa.loopStart);
            if (target && s_action.requestLoopJump(target)) {
                s_xa.posBase = s_xa.loopStart;
                s_xa.seamMode = 1;
                s_xa.seamT0 = hblNow();
                g_srXaLoops = g_srXaLoops + 1u;
            }
        }
    } else if (s_xa.audioRows && rows >= s_xa.audioRows + (s_xa.located ? 1u : XA_END_ROWS)) {
        s_xa.ended = true;
        s_xa.stopping = true;
        s_action.requestPause();
        g_srXaEnds = g_srXaEnds + 1u;
    }
    if (s_xa.posLines < XA_LOCP_LINES) s_xa.askAt = XA_LOCP_LINES;
    if (!s_xa.located && s_xa.posLines >= s_xa.askAt) {
        s_xa.askAt = s_xa.posLines + XA_LOCP_LINES;
        s_action.requestPosition();
    }
}

uint32_t PS1XaSeamGain() {
    const uint32_t mode = s_xa.seamMode;
    if (mode == 0) return 0x7FFFu;
    const uint32_t t = hblSince(s_xa.seamT0);
    if (mode == 1) {
        if (t >= SEAM_HBL) {
            s_xa.seamMode = 2;
            s_xa.seamT0 = hblNow();
            return 0u;
        }
        return 0x7FFFu - (0x7FFFu * t) / SEAM_HBL;
    }
    if (mode == 2) {
        if (t >= SEAM_HOLD_HBL) {
            s_xa.seamMode = 3;
            s_xa.seamT0 = hblNow();
        }
        return 0u;
    }
    if (mode == 3) {
        if (t >= SEAM_HBL) {
            s_xa.seamMode = 0;
            return 0x7FFFu;
        }
        return (0x7FFFu * t) / SEAM_HBL;
    }
    return 0x7FFFu;
}

bool PS1XaIdle() { return !s_xa.running; }
bool PS1XaPlaying() { return (s_xa.running && !s_xa.ended && !s_xa.stopping) || s_xa.pend.on; }
bool PS1XaPaused() { return s_xa.paused; }
bool PS1XaEnded() { return s_xa.ended && !s_xa.pend.on && !s_xa.stopping; }

/* A data read needs the drive: pause a playing track (resumed from its row by PS1XaService, RV-61), stop anything
 * that is ending or stopping. */
void PS1XaStopForFileRead() {
    if (!s_xa.running) return;
    g_srXaForcedStops = g_srXaForcedStops + 1u;
    if (!s_xa.ended && !s_xa.stopping && !s_xa.paused && !s_xa.pend.on) {
        PS1XaPause();
        s_xa.resumeAfterRead = true;
        return;
    }
    /* a track asked for while the old one was still stopping (a lost life: stop, start, then the title card's picture is
     * read) is not the read's to drop: PS1XaService starts it after the read (REG-176) */
    const auto pend = s_xa.pend;
    PS1XaStop();
    s_xa.pend = pend;
}
