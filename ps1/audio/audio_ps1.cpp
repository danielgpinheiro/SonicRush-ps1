/*
 * P10 WP3: PS1 implementation of dreamcast/game/engine/audio.h.
 * Connects real dreamcast/game/sound/bgm.c directly to:
 *   - Hardened CD-XA streamer (xa_music.cpp): 37.8 kHz stereo BGM + zero-seek Ch0/Ch1 dual layers
 *   - SPU-resident JINGLE.SRB on SPU voices 16..17 (AUDIO_JINGLE_0 / AUDIO_JINGLE_1):
 *       * SEQ_1up (AUDIO_JINGLE_1) pauses CD-XA + mutes CD input, then resumes at exact paused LBA!
 *       * SEQ_muteki / SEQ_brethless (AUDIO_JINGLE_0) play cleanly over muted/faded CD-XA with
 *         sample-exact SPU pause/resume (pitch = 0 + vol = 0).
 * Zero floats (0 COP1, 0 soft-float helpers).
 */
#include "audio/snd_out_ps1.hh"
#include "audio/spu.hh"
#include "audio/xa_music.hh"

#include <string.h>

extern "C" {
#include "engine/audio.h"
}

namespace {

constexpr int kJingleVoiceBase = 16; /* SPU voices 16 (AUDIO_JINGLE_0) and 17 (AUDIO_JINGLE_1) */

struct Fade {
    int32_t cur;    /* Q8 (0..127<<8) */
    int32_t target; /* Q8 */
    int32_t step;   /* Q8 per frame */
    int frames;
};

void fadeSet(Fade &f, int vol, int frames) {
    if (vol < 0) vol = 0;
    if (vol > 127) vol = 127;
    const int32_t tgt = vol << 8;
    if (frames <= 0) {
        f.cur = f.target = tgt;
        f.step = 0;
        f.frames = 0;
    } else {
        f.target = tgt;
        f.step = (tgt - f.cur) / frames;
        f.frames = frames;
    }
}

bool fadeTick(Fade &f) {
    if (f.frames <= 0) return false;
    if (--f.frames == 0) {
        f.cur = f.target;
        f.step = 0;
    } else {
        f.cur += f.step;
    }
    return true;
}

struct JingleSlot {
    bool active;
    bool paused;
    bool stopOnFade;
    bool pausedXa; /* true when SEQ_1up paused XA and must resume it on finish */
    uint32_t spuAddr;
    uint32_t pitch;
    uint32_t framesLeft; /* fallback duration timer (0 = looping) */
    uint8_t loop;
    Fade vol;
};

uint32_t s_gen[3] = {1, 1, 1};
Fade s_layerVol[2];
bool s_musicActive = false;
bool s_musicFadeStop = false;
bool s_musicDual = false;
int s_activeLayer = 0;
uint8_t s_baseChannel = 0;
JingleSlot s_jingle[AUDIO_JINGLES];
AudioStats s_stats;

uint16_t volToSpu(int32_t q8, uint16_t maxVal) {
    int32_t v = q8 >> 8;
    if (v <= 0) return 0;
    if (v > 127) v = 127;
    return (uint16_t)(((uint32_t)v * (uint32_t)maxVal) / 127u);
}

void applyCdVolume() {
    if (!s_musicActive || s_jingle[AUDIO_JINGLE_1].pausedXa) {
        PS1SpuSetCdVolume(0, 0);
        return;
    }
    const int32_t q8 = s_musicDual ? s_layerVol[s_activeLayer].cur : s_layerVol[0].cur;
    uint32_t vol = volToSpu(q8, 0x7FFFu);
    vol = (vol * PS1XaSeamGain()) / 0x7FFFu;
    PS1SpuSetCdVolume((uint16_t)vol, (uint16_t)vol);
}

void applyJingleVoice(int slot) {
    const JingleSlot &j = s_jingle[slot];
    const int voice = kJingleVoiceBase + slot;
    if (!j.active) {
        PS1SpuVoiceVolume(voice, 0, 0);
        return;
    }
    if (j.paused) {
        PS1SpuVoicePitch(voice, 0);
        PS1SpuVoiceVolume(voice, 0, 0);
    } else {
        const uint16_t v = volToSpu(j.vol.cur, 0x3FFFu);
        PS1SpuVoicePitch(voice, j.pitch);
        PS1SpuVoiceVolume(voice, v, v);
    }
}

const char *extractJingleName(const char *path) {
    if (!path) return nullptr;
    const char *sep = strstr(path, "__");
    if (sep) return sep + 2;
    const char *base = path;
    for (const char *p = path; *p; ++p) {
        if (*p == '/' || *p == '\\') base = p + 1;
    }
    return base;
}

}  // namespace

extern "C" {

void audio_init(void) {
    ps1AudioBootPreload();
    PS1XaInit();
    memset(s_jingle, 0, sizeof(s_jingle));
    memset(&s_stats, 0, sizeof(s_stats));
    fadeSet(s_layerVol[0], 127, 0);
    fadeSet(s_layerVol[1], 0, 0);
    s_musicActive = false;
    s_musicFadeStop = false;
    s_musicDual = false;
    s_activeLayer = 0;
    PS1SpuSetCdVolume(0, 0);
}

int audio_music_prefetch(const char *path) {
    (void)path;
    return 0;
}

int audio_music_play_layers(const char *path, uint32_t loop_start, uint32_t loop_end, int vol0, int vol1) {
    (void)loop_start;
    (void)loop_end;
    const int tr = PS1XaFindTrack(path);
    if (tr < 0) return -1;

    s_gen[0]++;
    s_musicActive = true;
    s_musicFadeStop = false;
    s_musicDual = (vol0 > 0 || vol1 > 0);
    fadeSet(s_layerVol[0], vol0, 0);
    fadeSet(s_layerVol[1], vol1, 0);

    PS1XaPlay(tr, true);
    /* the new track's own channel, not g_srXaChannel (still the old track's while its start is deferred, RV-62) */
    const int channel = PS1XaTrackChannel(tr);
    /* layer 1 heard, or both: a pair of layers. A pair is always on channels 0 and 1, and Blaze's music is the pair's
     * second one: its own channel is not the base (REG-139) */
    const bool pair = vol1 > vol0 || (vol1 > 0 && vol1 == vol0);
    s_baseChannel = pair ? 0u : (uint8_t)channel;
    s_activeLayer = vol1 > vol0 ? 1 : pair ? (channel & 1) : 0;
    if (pair && channel != s_activeLayer) PS1XaSetChannel((uint8_t)s_activeLayer);
    s_stats.starts++;
    applyCdVolume();
    return 0;
}

int audio_music_play(const char *path, uint32_t loop_start, uint32_t loop_end) {
    return audio_music_play_layers(path, loop_start, loop_end, 127, 0);
}

void audio_music_layer_volume(int layer, int vol, int frames) {
    if (layer < 0 || layer > 1) return;
    fadeSet(s_layerVol[layer], vol, frames);
    /* Zero-seek dual-layer channel switch (Water Palace underwater / Dead Line gravity flip):
     * when one layer targets non-zero and the other targets zero, flip CdlSetfilter Ch0 <-> Ch1! */
    const int t0 = s_layerVol[0].target, t1 = s_layerVol[1].target;
    const int newLayer = t1 == t0 ? s_activeLayer : t1 > t0 ? 1 : 0; /* equal: between the two calls of a change */
    if (s_musicActive && newLayer != s_activeLayer && (s_layerVol[0].target > 0 || s_layerVol[1].target > 0)) {
        s_activeLayer = newLayer;
        PS1XaSetChannel((uint8_t)(s_baseChannel + (uint8_t)s_activeLayer));
    }
    applyCdVolume();
}

void audio_music_fade_stop(int frames) {
    if (!s_musicActive) return;
    if (frames <= 0) {
        s_gen[0]++;
        s_musicActive = false;
        s_musicFadeStop = false;
        fadeSet(s_layerVol[0], 0, 0);
        fadeSet(s_layerVol[1], 0, 0);
        PS1XaStopAsync();
        PS1SpuSetCdVolume(0, 0);
    } else {
        fadeSet(s_layerVol[0], 0, frames);
        fadeSet(s_layerVol[1], 0, frames);
        s_musicFadeStop = true;
    }
}

int audio_music_active(void) { return s_musicActive ? 1 : 0; }

void audio_music_stop(void) {
    audio_music_fade_stop(0);
    audio_jingle_stop(AUDIO_JINGLE_0, 0);
    audio_jingle_stop(AUDIO_JINGLE_1, 0);
}

int audio_jingle_preload(const char *path) {
    (void)path;
    return 0; /* JINGLE.SRB is already resident in SPU RAM from boot */
}

void audio_jingle_flush(void) {
    audio_jingle_stop(AUDIO_JINGLE_0, 0);
    audio_jingle_stop(AUDIO_JINGLE_1, 0);
}

int audio_jingle_play(int slot, const char *path, uint32_t loop_start, uint32_t loop_end, int vol) {
    (void)loop_start;
    (void)loop_end;
    if (slot < 0 || slot >= AUDIO_JINGLES) return -1;
    const char *name = extractJingleName(path);
    const Ps1JingleInfo *info = ps1AudioFindJingle(name);
    if (!info) return -1;

    JingleSlot &j = s_jingle[slot];
    const int voice = kJingleVoiceBase + slot;
    /* no key-off first: the SPU reads both registers at once and can lose the note; a key-on restarts a voice */

    s_gen[1 + slot]++;
    j.active = true;
    j.paused = false;
    j.stopOnFade = false;
    j.pausedXa = false;
    j.spuAddr = info->spuAddr;
    j.loop = info->loop;
    j.pitch = (uint32_t)(((uint64_t)info->rate * 4096u + 22050u) / 44100u);
    if (j.pitch < 1u) j.pitch = 1u;
    j.framesLeft = info->loop ? 0u : ((info->samples * 60u) / (info->rate ? info->rate : 3500u) + 6u);
    fadeSet(j.vol, vol, 0);

    /* 1-UP (AUDIO_JINGLE_1): pause CD-XA + mute CD input, play from JINGLE.SRB, resume on end! */
    if (slot == AUDIO_JINGLE_1 && s_musicActive && PS1XaPlaying()) {
        PS1SpuSetCdVolume(0, 0);
        PS1XaPause();
        j.pausedXa = true;
    }

    const uint16_t v = volToSpu(j.vol.cur, 0x3FFFu);
    PS1SpuVoicePlay(voice, j.spuAddr, j.pitch, v, v);
    s_stats.jingle_starts++;
    return 0;
}

void audio_jingle_stop(int slot, int frames) {
    if (slot < 0 || slot >= AUDIO_JINGLES) return;
    JingleSlot &j = s_jingle[slot];
    if (!j.active) return;
    if (frames <= 0) {
        const int voice = kJingleVoiceBase + slot;
        PS1SpuVoiceVolume(voice, 0, 0);
        PS1SpuVoiceStop(1u << voice);
        const bool resumeXa = j.pausedXa;
        j.active = false;
        j.paused = false;
        j.stopOnFade = false;
        j.pausedXa = false;
        s_gen[1 + slot]++;
        if (resumeXa && s_musicActive) {
            PS1XaResume();
            applyCdVolume();
        }
    } else {
        fadeSet(j.vol, 0, frames);
        j.stopOnFade = true;
    }
}

void audio_jingle_pause(int slot, int on) {
    if (slot < 0 || slot >= AUDIO_JINGLES) return;
    JingleSlot &j = s_jingle[slot];
    if (!j.active) return;
    j.paused = (on != 0);
    applyJingleVoice(slot);
}

void audio_jingle_volume(int slot, int vol, int frames) {
    if (slot < 0 || slot >= AUDIO_JINGLES) return;
    JingleSlot &j = s_jingle[slot];
    if (!j.active) return;
    fadeSet(j.vol, vol, frames);
    applyJingleVoice(slot);
}

int audio_jingle_active(int slot) {
    if (slot < 0 || slot >= AUDIO_JINGLES) return 0;
    return s_jingle[slot].active ? 1 : 0;
}

uint32_t audio_slot_gen(int slot) {
    if (slot < 0 || slot > 2) return 0;
    return s_gen[slot];
}

void audio_load_begin(void) { PS1XaStop(); }
void audio_load_end(void) {}

void audio_update(void) {
    PS1XaService();

    if (s_musicActive) {
        fadeTick(s_layerVol[0]);
        fadeTick(s_layerVol[1]);
        if (s_musicFadeStop && s_layerVol[0].frames == 0 && s_layerVol[1].frames == 0) {
            audio_music_fade_stop(0);
        } else if (PS1XaEnded()) {
            s_musicActive = false;
            PS1SpuSetCdVolume(0, 0);
        } else {
            applyCdVolume();
        }
    }

    for (int slot = 0; slot < AUDIO_JINGLES; ++slot) {
        JingleSlot &j = s_jingle[slot];
        if (!j.active) continue;
        if (fadeTick(j.vol)) {
            applyJingleVoice(slot);
            if (j.stopOnFade && j.vol.frames == 0) {
                audio_jingle_stop(slot, 0);
                continue;
            }
        }
        if (!j.paused && !j.loop) {
            const int voice = kJingleVoiceBase + slot;
            if (j.framesLeft > 0) --j.framesLeft;
            /* Poll completion via SPU ENVX == 0 (never ENDX) or elapsed duration fallback. */
            if (PS1SpuVoiceEnvelope(voice) == 0 || j.framesLeft == 0) {
                audio_jingle_stop(slot, 0);
            }
        }
    }
}

int audio_sfx_load(const char *path) {
    (void)path;
    return -1;
}
void audio_sfx_play(int h, int vol, int pan) {
    (void)h;
    (void)vol;
    (void)pan;
}
uint32_t audio_stream_bytes(void) { return g_srXaStarts * 2336u; }
uint32_t audio_stream_loops(void) { return g_srXaLoops; }
uint32_t audio_stream_underruns(void) { return g_srXaUnderruns; }
const AudioStats *audio_stats(void) { return &s_stats; }

}  // extern "C"
