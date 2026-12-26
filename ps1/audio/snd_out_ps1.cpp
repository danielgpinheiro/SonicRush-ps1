/*
 * P10 WP1/WP2: Bare-metal PS1 SPU output backend for dreamcast/game/sound/
 * (replaces snd_out_kos.c with zero floats and zero large RAM copies).
 *
 * SPU RAM layout (508 KiB usable, 0x01000..0x7FFFF):
 *   0x01000..0x30FFF (192 KiB) : CORE.SRB (sys_a05, resident from boot)
 *   0x31000..0x38FFF ( 32 KiB) : JINGLE.SRB (SEQ_1up / SEQ_muteki / SEQ_brethless)
 *   0x39000..0x68FFF (192 KiB) : Active zone Z_*.SRB (streamed via SPU DMA4)
 *   0x7AFC0..0x7F7FF ( 18 KiB) : the loading picture (render/loading.cpp)
 *   0x7F800..0x7FBFF (  1 KiB) : 8 exact 224-sample (7x32) DS PSG duty ADPCM loops
 *   0x7FFE0..0x7FFEF (  16 B ) : Silent looping ADPCM park block
 */
#include "srbuild.h"
#include "audio/snd_out_ps1.hh"
#include "audio/xa_music.hh"
#include "audio/spu.hh"
#include "debug_overlay.h"
#include "platform/arena.hh"
#include "platform/cdread.hh"
#include "platform/perf.hh"

#include <psyqo/xprintf.h>
#include <stdlib.h>
#include <string.h>

extern "C" {
#include "sound/snd_internal.h"
extern uint32_t g_sound_frame;
}

volatile uint32_t g_srSndStarts = 0;
volatile uint32_t g_srSndStops = 0;
volatile uint32_t g_srSndVoicePeak = 0;
volatile uint32_t g_srSndSpuBytes = 0;
volatile uint32_t g_srSndCoreLoaded = 0;
volatile uint32_t g_srSndJingleLoaded = 0;
volatile uint32_t g_srSndZoneLoaded = 0;
volatile uint32_t g_srSndLogCount = 0;
#if SR_AUDIO_TEST
Ps1SndEvent g_srSndLog[128]; /* tools/ps1/sndcheck.py; 2 KiB of the resident image, so only in the audio test */
#endif

namespace {

constexpr uint32_t kStreamChunk = 16u * 1024u;
constexpr uint32_t kMaxJingles = 8;

bool s_spuInited = false;
uint32_t s_coreBytes = 0;
uint32_t s_jingleBytes = 0;
uint32_t s_zoneBytes = 0;
uint32_t s_zone2Bytes = 0;
uint32_t s_zonePsgStart = 0;
uint32_t s_zonePsgEnd = 0;
uint32_t s_corePsgStart = 0;
uint32_t s_corePsgEnd = 0;
uint32_t s_chMask = 0;
int s_chVol[SND_CH_NUM];
uint8_t s_chOver[SND_CH_NUM];

Ps1JingleInfo s_jingles[kMaxJingles];
uint32_t s_jingleCount = 0;

inline uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
inline uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

void updateSpuTelemetry() {
    const uint32_t total = s_coreBytes + s_jingleBytes + s_zoneBytes + s_zone2Bytes + 1024u + 16u;
    g_srSndSpuBytes = total;
    SR_DBG(sr_dbgSpuSet(total));
}

/* Convert freq in Hz to PS1 SPU pitch register (0x1000 = 44100 Hz, clamped 1..0x3FFF); over: samples for each of the
 * DS's, 1 but for the square waves. */
uint32_t freqToPitch(uint32_t freq, uint32_t over) {
    uint64_t p = ((uint64_t)freq * over * 4096u + 22050u) / 44100u;
    if (p < 1u) p = 1u;
    if (p > 0x3FFFu) p = 0x3FFFu;
    return (uint32_t)p;
}

/* Exact DS linear stereo balance (vol q16 0..65535, DS pan 0..127 -> PS1 SPU volL/volR 0..0x3FFF). */
void calcStereoVol(int ch, int vol, uint16_t &volL, uint16_t &volR) {
    if (vol <= 0) {
        volL = volR = 0;
        return;
    }
    if (vol > 65535) vol = 65535;
    const SndChanRegs *r = snd_drv_regs(ch);
    int dp = r ? r->pan : 64;
    if (dp < 0) dp = 0;
    if (dp > 127) dp = 127;
    const uint32_t gl = (uint32_t)(128 - dp);
    const uint32_t gr = (uint32_t)dp;
    const uint32_t mx = gl > gr ? gl : gr;
    const uint32_t peak = ((uint32_t)vol * 0x3FFFu + 32767u) / 65535u;
    volL = (uint16_t)((peak * gl) / mx);
    volR = (uint16_t)((peak * gr) / mx);
}

/* Map a Dreamcast sound path ("/cd/sound/z1s.srb", "/cd/sound/sys.srb", "/cd/music/streams.txt",
 * or bare uppercase FILES.TBL name) to an uppercase 8.3 FILES.TBL filename. */
bool mapPathToFtb(const char *path, char out[32]) {
    if (!path || !path[0]) return false;
    const char *base = path;
    for (const char *p = path; *p; ++p) {
        if (*p == '/' || *p == '\\') base = p + 1;
    }
    if (!base[0]) return false;

    /* Uppercase copy of basename */
    char up[32];
    size_t n = 0;
    while (base[n] && n + 1 < sizeof(up)) {
        char c = base[n];
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        up[n++] = c;
    }
    up[n] = 0;

    /* Direct match in FILES.TBL first (e.g. "CORE.SRB", "JINGLE.SRB", "STREAMS.TXT", "MUSIC.TBL") */
    if (sr_ftbFind(up, nullptr, nullptr)) {
        memcpy(out, up, n + 1);
        return true;
    }
    /* Map Dreamcast "sys.srb" / "sys_a05.srb" -> "CORE.SRB" */
    if (!strcmp(up, "SYS.SRB") || !strcmp(up, "SYS_A05.SRB")) {
        strcpy(out, "CORE.SRB");
        return sr_ftbFind(out, nullptr, nullptr);
    }
    /* Map Dreamcast zone SRB ("Z1S.SRB", "Z2B.SRB", "ZE.SRB") -> "Z_Z1S.SRB" */
    if (n > 4 && up[0] == 'Z' && !strcmp(up + n - 4, ".SRB") && n + 2 < 32) {
        out[0] = 'Z';
        out[1] = '_';
        memcpy(out + 2, up, n + 1);
        if (sr_ftbFind(out, nullptr, nullptr)) return true;
    }
    return false;
}

/* A temporary CD scratch: the largest chunk (16, 8, 4 or 2 KiB) whose `perChunk` buffers (each chunk + `extra`
 * bytes) fit in the overlay arena, else in the pool. A cutscene's 3D work can leave the overlay slot with less than
 * the 16 KiB chunk (CS_SCRIPT 0: TR0's work, then the sound bank of PlayerDemo 30): smaller chunks, more reads. The
 * caller releases `*arena` to `*mark`. */
void *(*s_tempAlloc)(uint32_t) = nullptr;   /* ps1_audio_set_temp_heap: the scene's heap, when the arenas are full */
void (*s_tempFree)(void *) = nullptr;

uint32_t cdScratch(unsigned perChunk, uint32_t extra, uint8_t **bufs, sr::Arena **arena, uint8_t **mark) {
    static const sr::ArenaKind kinds[1] = {sr::kArOverlay};
    for (uint32_t chunk = kStreamChunk; chunk >= 2048u; chunk >>= 1) {
        for (const sr::ArenaKind k : kinds) {
            sr::Arena &a = sr::g_arena[k];
            if (a.room() < perChunk * (chunk + extra + 64u)) continue;
            uint8_t *m = a.mark();
            bool ok = true;
            for (unsigned i = 0; i < perChunk && ok; i++) ok = (bufs[i] = a.alloc(chunk + (i == 0 ? extra : 0u), 64)) != nullptr;
            if (!ok) { a.release(m); continue; }
            *arena = &a;
            *mark = m;
            return chunk;
        }
        /* last: a block of the scene's heap (no arena; *mark is the block to free) */
        if (s_tempAlloc) {
            uint8_t *blk = static_cast<uint8_t *>(s_tempAlloc(perChunk * (chunk + 64u) + extra + 64u));
            if (blk) {
                uint8_t *p = reinterpret_cast<uint8_t *>(((uintptr_t)blk + 63u) & ~(uintptr_t)63u);
                for (unsigned i = 0; i < perChunk; i++) {
                    bufs[i] = p;
                    p += ((chunk + (i == 0 ? extra : 0u)) + 63u) & ~63u;
                }
                *arena = nullptr;
                *mark = blk;
                return chunk;
            }
        }
    }
    return 0;
}

struct SpuStream {
    uint32_t skip, left, dst; /* bytes to drop at the start, bytes still to come, the next SPU address */
    uint32_t have;            /* bytes in `part` */
    alignas(4) uint8_t part[16]; /* SPU writes are whole 16-byte blocks: one that crosses two pieces */
};
bool spuSink(void *user, uint8_t *data, uint32_t, uint32_t sectors) {
    SpuStream &s = *static_cast<SpuStream *>(user);
    uint32_t n = sectors * 2048u - s.skip;
    data += s.skip;
    s.skip = 0;
    if (n > s.left) n = s.left;
    s.left -= n;
    if (s.have) {
        uint32_t take = 16u - s.have;
        if (take > n) take = n;
        memcpy(s.part + s.have, data, take);
        s.have += take;
        data += take;
        n -= take;
        if (s.have == 16u) {
            PS1SpuWrite(s.dst, s.part, 16);
            s.dst += 16;
            s.have = 0;
        }
    }
    const uint32_t whole = n & ~15u;
    if (whole) {
        PS1SpuWrite(s.dst, data, whole);
        s.dst += whole;
    }
    if (n > whole) {
        memcpy(s.part, data + whole, n - whole);
        s.have = n - whole;
    }
    if (!s.left && s.have) {
        memset(s.part + s.have, 0, 16u - s.have);
        PS1SpuWrite(s.dst, s.part, 16);
        s.have = 0;
    }
    return true;
}

/* Stream `size` bytes from CD (`lba`, byte offset `fileOff`) into SPU RAM at `spuDst`, one CD command through a
 * temporary scratch of OverlaySlot (released before returning -> 0 permanent RAM). `fileOff` is a multiple of 4 (DMA). */
bool streamCdToSpu(uint32_t lba, uint32_t fileOff, uint32_t size, uint32_t spuDst) {
    if (size == 0) return true;
    if ((spuDst & 7u) || (fileOff & 3u) || spuDst + size > PS1_SPU_PSG_BASE) return false;
    uint8_t *buf = nullptr, *mark = nullptr;
    sr::Arena *arena = nullptr;
    const uint32_t chunk = cdScratch(1, 2048u, &buf, &arena, &mark); /* 2 KiB at least + 2 KiB: two halves */
    if (!chunk) return false;
    SpuStream s = {fileOff & 2047u, size, spuDst, 0, {}};
    const bool ok = sr_cdStream(lba + (fileOff >> 11), (s.skip + size + 2047u) >> 11, buf,
                                chunk > 2048u ? chunk >> 11 : 2u, spuSink, &s);
    if (arena) arena->release(mark);
    else if (s_tempFree) s_tempFree(mark);
    return ok;
}

/* Read `size` bytes from CD (`lba`, byte offset `fileOff`) into `dst`. */
bool readCdRange(uint32_t lba, uint32_t fileOff, uint32_t size, uint8_t *dst) {
    return sr_cdReadBytes(lba, fileOff, size, dst);
}

void logEvent(uint8_t kind, int ch, uint16_t wave, uint32_t freq, uint16_t vol, uint8_t pan) {
    const uint32_t idx = g_srSndLogCount;
#if SR_AUDIO_TEST
    if (idx < 128u) {
        g_srSndLog[idx].frame = g_sound_frame;
        g_srSndLog[idx].kind = kind;
        g_srSndLog[idx].ch = (uint8_t)ch;
        g_srSndLog[idx].wave = wave;
        g_srSndLog[idx].freq = freq;
        g_srSndLog[idx].vol = vol;
        g_srSndLog[idx].pan = pan;
        g_srSndLog[idx].pad = 0;
    }
#else
    (void)kind; (void)ch; (void)wave; (void)freq; (void)vol; (void)pan;
#endif
    g_srSndLogCount = idx + 1u;
}

/* Remap SRB PSG wave addresses to our exact 224-sample (7x32) PSG loops at PS1_SPU_PSG_BASE. */
uint32_t remapWaveAddr(uint32_t aram, uint32_t samples, int loop) {
    if (samples == 8u && loop) {
        if (s_zonePsgStart && aram >= s_zonePsgStart && aram < s_zonePsgEnd) {
            return PS1SpuPsgAddr((int)((aram - s_zonePsgStart) >> 5));
        }
        if (s_corePsgStart && aram >= s_corePsgStart && aram < s_corePsgEnd) {
            return PS1SpuPsgAddr((int)((aram - s_corePsgStart) >> 5));
        }
    }
    return aram;
}

void notePsgRange(const SndBank *b, bool isCore) {
    uint32_t lo = 0, hi = 0;
    if (b && b->hdr && b->waves && b->hdr->psg_wave + 8u <= b->hdr->n_waves) {
        lo = b->aram + b->waves[b->hdr->psg_wave].data_off;
        hi = lo + 8u * 32u;
    }
    if (isCore) {
        s_corePsgStart = lo;
        s_corePsgEnd = hi;
    } else {
        s_zonePsgStart = lo;
        s_zonePsgEnd = hi;
    }
}

}  // namespace

extern "C" {

int ps1AudioResolvePath(const char *path, uint32_t *lba, uint32_t *size) {
    char ftbName[32];
    if (!mapPathToFtb(path, ftbName)) return 0;
    return sr_ftbFind(ftbName, lba, size) ? 1 : 0;
}

/* the loading picture goes to its place in SPU RAM before the first long load; false without the file */
bool ps1AudioLoadIcon(void) {
    if (!s_spuInited) {
        PS1SpuInit();
        s_spuInited = true;
    }
    uint32_t lba = 0, sz = 0;
    return sr_ftbNeed("LOADICON.BIN", &lba, &sz) && sz == PS1_SPU_ICON_BYTES &&
           streamCdToSpu(lba, 0, sz, PS1_SPU_ICON_BASE);
}

int ps1AudioBootPreload(void) {
    if (!s_spuInited) {
        PS1SpuInit();
        s_spuInited = true;
    }
    /* OverlaySlot is managed by coreStart() (ZONES.OVL sits at its base); streamCdToSpu uses mark()/release(). */

    uint32_t lba = 0, sz = 0;
    /* 1. Preload CORE.SRB wave blob into 0x01000..0x30FFF (192 KiB cap). */
    if (!g_srSndCoreLoaded && sr_ftbNeed("CORE.SRB", &lba, &sz) && sz >= sizeof(SrbHeader)) {
        SrbHeader hdr;
        if (readCdRange(lba, 0, sizeof(hdr), reinterpret_cast<uint8_t *>(&hdr)) &&
            hdr.magic == SRB_MAGIC && hdr.version == SRB_VERSION &&
            hdr.wavedata_size <= PS1_SPU_CORE_CAP) {
            if (streamCdToSpu(lba, hdr.off_wavedata, hdr.wavedata_size, PS1_SPU_CORE_BASE)) {
                s_coreBytes = hdr.wavedata_size;
                g_srSndCoreLoaded = 1;
            }
        }
    }

    /* 2. Preload JINGLE.SRB ("PS1JINGL" v1) into 0x31000..0x38FFF (32 KiB cap). */
    if (!g_srSndJingleLoaded && sr_ftbNeed("JINGLE.SRB", &lba, &sz) && sz >= 16u) {
        uint8_t hdr[16 + kMaxJingles * 36u];
        const uint32_t headBytes = sz < sizeof(hdr) ? sz : (uint32_t)sizeof(hdr);
        if (readCdRange(lba, 0, headBytes, hdr) && memcmp(hdr, "PS1JINGL", 8) == 0 && le16(hdr + 8) == 1u) {
            uint32_t count = le16(hdr + 10);
            const uint32_t blobSz = le32(hdr + 12);
            if (count > kMaxJingles) count = kMaxJingles;
            const uint32_t blobOff = 16u + count * 36u;
            if (blobSz <= PS1_SPU_JINGLE_CAP && blobOff + blobSz <= sz &&
                streamCdToSpu(lba, blobOff, blobSz, PS1_SPU_JINGLE_BASE)) {
                s_jingleCount = count;
                for (uint32_t i = 0; i < count; ++i) {
                    const uint8_t *r = hdr + 16u + i * 36u;
                    memcpy(s_jingles[i].name, r + 4, 16);
                    s_jingles[i].name[15] = 0;
                    s_jingles[i].spuAddr = PS1_SPU_JINGLE_BASE + le32(r + 20);
                    s_jingles[i].spuBytes = le32(r + 24);
                    s_jingles[i].samples = le32(r + 28);
                    s_jingles[i].rate = le16(r + 32);
                    s_jingles[i].loop = r[34];
                }
                s_jingleBytes = blobSz;
                g_srSndJingleLoaded = 1;
            }
        }
    }

    updateSpuTelemetry();
    printf("SRUSH spu: core=%u (%u B) jingle=%u (%u B, %u tracks)\n",
           (unsigned)g_srSndCoreLoaded, (unsigned)s_coreBytes,
           (unsigned)g_srSndJingleLoaded, (unsigned)s_jingleBytes, (unsigned)s_jingleCount);
    return (g_srSndCoreLoaded || g_srSndJingleLoaded) ? 0 : -1;
}

const Ps1JingleInfo *ps1AudioFindJingle(const char *name) {
    if (!name) return nullptr;
    const uint32_t h = PS1SlugHash(name);
    for (uint32_t i = 0; i < s_jingleCount; ++i) {
        if (PS1SlugHash(s_jingles[i].name) == h) return &s_jingles[i];
    }
    return nullptr;
}

uint32_t ps1AudioActiveVoices(void) {
    uint32_t n = 0;
    for (int v = 0; v < 24; ++v) {
        if (PS1SpuVoiceEnvelope(v) != 0) ++n;
    }
    return n;
}

void snd_out_init(void) {
    if (!s_spuInited) {
        PS1SpuInit();
        s_spuInited = true;
    }
    s_chMask = 0;
    memset(s_chVol, 0, sizeof(s_chVol));
    updateSpuTelemetry();
}

void snd_out_shutdown(void) {
    if (!s_spuInited) return;
    PS1SpuVoiceStop(0x00FFFFFFu);
    s_chMask = 0;
}

int snd_out_upload(SndBank *b, const void *blob, uint32_t size) {
    if (!b || !blob || size > PS1_SPU_ZONE_CAP) return -1;
    const bool isCore = b->hdr && memcmp(b->hdr->sdat, "sys", 3) == 0;
    const uint32_t base = isCore ? PS1_SPU_CORE_BASE : PS1_SPU_ZONE_BASE;
    PS1SpuWrite(base, blob, (size + 15u) & ~15u);
    b->aram = base;
    if (isCore) {
        s_coreBytes = size;
        g_srSndCoreLoaded = 1;
    } else {
        s_zoneBytes = size;
        g_srSndZoneLoaded = 1;
    }
    notePsgRange(b, isCore);
    updateSpuTelemetry();
    return 0;
}

int snd_out_upload_stream(SndBank *b, const char *path, uint32_t off, uint32_t size) {
    if (!b || !path) return -1;
    char ftbName[32];
    uint32_t lba = 0, fsz = 0;
    if (!mapPathToFtb(path, ftbName) || !sr_ftbFind(ftbName, &lba, &fsz) || off + size > fsz) return -1;

    /* Only CORE.SRB (gameplay sys_a05 subset) shares the resident 192 KiB core slot;
     * full menu SYS.SRB / SYS_A06.SRB / SYS_A07.SRB load into the 264 KiB zone slot! */
    const bool isCore = (strcmp(ftbName, "CORE.SRB") == 0);
    if (isCore) {
        if (size > PS1_SPU_CORE_CAP) return -1;
        /* CORE.SRB already streamed at boot — reuse resident SPU RAM with 0 extra DMA/seeks! */
        if (!g_srSndCoreLoaded) {
            if (!streamCdToSpu(lba, off, size, PS1_SPU_CORE_BASE)) return -1;
            s_coreBytes = size;
            g_srSndCoreLoaded = 1;
        }
        b->aram = PS1_SPU_CORE_BASE;
        notePsgRange(b, true);
        updateSpuTelemetry();
        return 0;
    }

    /* Zone bank (or optional Battle Play 2nd bank when primary zone slot is already occupied). */
    const bool second = (s_zoneBytes != 0);
    const uint32_t base = second ? PS1_SPU_ZONE2_BASE : PS1_SPU_ZONE_BASE;
    const uint32_t cap = second ? (PS1_SPU_SAMPLE_END - PS1_SPU_ZONE2_BASE) : PS1_SPU_ZONE_CAP;
    if (size > cap) return -1;
    if (!streamCdToSpu(lba, off, size, base)) return -1;
    b->aram = base;
    if (second) {
        s_zone2Bytes = size;
    } else {
        s_zoneBytes = size;
        g_srSndZoneLoaded = 1;
        notePsgRange(b, false);
    }
    updateSpuTelemetry();
    return 0;
}

void snd_out_release(SndBank *b) {
    if (!b || !b->aram) return;
    if (b->aram == PS1_SPU_ZONE_BASE) {
        s_zoneBytes = 0;
        s_zonePsgStart = s_zonePsgEnd = 0;
        g_srSndZoneLoaded = 0;
    } else if (b->aram == PS1_SPU_ZONE2_BASE) {
        s_zone2Bytes = 0;
    }
    b->aram = 0;
    updateSpuTelemetry();
}

void snd_out_start(int ch, uint32_t aram, int fmt, uint32_t samples, int loop, uint32_t loop_start,
                   uint32_t freq, int vol, int pan) {
    (void)fmt;
    (void)loop_start;
    if (ch < 0 || ch >= SND_CH_NUM) return;
    const uint32_t addr = remapWaveAddr(aram, samples, loop);
    s_chOver[ch] = addr >= PS1_SPU_PSG_BASE ? PS1_SPU_PSG_OVER : 1u;
    const uint32_t pitch = freqToPitch(freq, s_chOver[ch]);
    uint16_t volL = 0, volR = 0;
    calcStereoVol(ch, vol, volL, volR);
    s_chVol[ch] = vol;
    PS1SpuVoicePlay(ch, addr, pitch, volL, volR);
    s_chMask |= (1u << ch);
    g_srSndStarts = g_srSndStarts + 1u;

    uint32_t cnt = 0;
    for (int i = 0; i < SND_CH_NUM; ++i) cnt += (s_chMask >> i) & 1u;
    if (cnt > g_srSndVoicePeak) g_srSndVoicePeak = cnt;

    const SndChanRegs *r = snd_drv_regs(ch);
    logEvent(1, ch, (uint16_t)(r ? r->wave : 0), freq, (uint16_t)vol, (uint8_t)pan);
}

void snd_out_update(int ch, unsigned what, uint32_t freq, int vol, int pan) {
    if (ch < 0 || ch >= SND_CH_NUM) return;
    if (what & SND_OUT_FREQ) PS1SpuVoicePitch(ch, freqToPitch(freq, s_chOver[ch]));
    if (what & (SND_OUT_VOL | SND_OUT_PAN)) {
        uint16_t volL = 0, volR = 0;
        s_chVol[ch] = vol;
        calcStereoVol(ch, vol, volL, volR);
        PS1SpuVoiceVolume(ch, volL, volR);
    }
    (void)pan;
}

/* REG-104: how many of the sequencer's steps (82 lines each) this update must make up for. An update is 1/60 s of
 * sound; where the game gives fewer than 60 a second the sounds ran slow. Two updates for one picture come in a row and
 * are not late; a gap of more than four frames is a load. */
int ps1_sound_late_frames(void) {
    static uint32_t s_last;
    static int32_t s_late;
    const uint32_t now = sr::lines();
    const int32_t since = (int32_t)((now - s_last) & 0xFFFFu);
    s_last = now;
    s_late = since > 4 * 263 ? 0 : s_late + since - 263;
    if (s_late < -263) s_late = -263;
    int n = 0;
    for (; s_late > 263 + 82; s_late -= 82) n++;
    return n;
}

void snd_out_stop(int ch) {
    if (ch < 0 || ch >= SND_CH_NUM) return;
    PS1SpuVoiceVolume(ch, 0, 0);
    PS1SpuVoiceStop(1u << ch);
    s_chMask &= ~(1u << ch);
    g_srSndStops = g_srSndStops + 1u;
    logEvent(2, ch, 0, 0, 0, 0);
}

/* CUTSCENE.OVL's heap (cs_ps1.cpp): a cutscene takes the pack and pool arenas for its heap and its 3D work the rest
 * of the overlay slot, so the bank reads borrow their CD scratch from that heap for the length of one read */
void ps1_audio_set_temp_heap(void *(*alloc)(uint32_t), void (*release)(void *)) {
    s_tempAlloc = alloc;
    s_tempFree = release;
}

/* the scene's room for a sound bank's tables where the resident heap cannot hold them (core.cpp bankRoom) */
static uint8_t *s_bankRoom;
static uint32_t s_bankRoomBytes;
void ps1_audio_set_bank_room(void *p, uint32_t bytes) {
    s_bankRoom = static_cast<uint8_t *>(p);
    s_bankRoomBytes = bytes;
}

void *snd_out_read_file(const char *path, uint32_t off, uint32_t size) {
    uint32_t lba = 0, fsz = 0;
    if (!ps1AudioResolvePath(path, &lba, &fsz)) return nullptr;
    if (off > fsz || size > fsz - off) return nullptr;
    /* the tables of a bank go to the room the scene keeps for them, also where the heap could just hold them: the rest of
     * the heap is for the scene (REG-172). One bank at a time; free() leaves arena blocks alone */
    uint8_t *buf = size > 4096u && size <= s_bankRoomBytes ? s_bankRoom : static_cast<uint8_t *>(malloc(size ? size : 1u));
    if (!buf && size <= s_bankRoomBytes) buf = s_bankRoom;
    if (!buf) {
        printf("SRUSH snd: no room for %u B of %s\n", (unsigned)size, path);
        return nullptr;
    }
    if (size && !readCdRange(lba, off, size, buf)) {
        free(buf);
        return nullptr;
    }
    return buf;
}

int snd_out_file_size(const char *path) {
    uint32_t lba = 0, fsz = 0;
    if (!ps1AudioResolvePath(path, &lba, &fsz)) return -1;
    return (int)fsz;
}

void *ps1AudioReadTemp(const char *path, uint32_t *outSize, void **outMark) {
    uint32_t lba = 0, fsz = 0;
    if (!ps1AudioResolvePath(path, &lba, &fsz) || fsz == 0) return nullptr;
    sr::Arena &ovl = sr::g_arena[sr::kArOverlay];
    uint8_t *mark = ovl.mark();
    uint8_t *buf = ovl.alloc(fsz + 1u, 64);
    if (!buf || !readCdRange(lba, 0, fsz, buf)) {
        ovl.release(mark);
        return nullptr;
    }
    buf[fsz] = 0;
    if (outSize) *outSize = fsz;
    if (outMark) *outMark = mark;
    return buf;
}

void ps1AudioReleaseTemp(void *mark) {
    if (mark) sr::g_arena[sr::kArOverlay].release(static_cast<uint8_t *>(mark));
}

}  // extern "C"
