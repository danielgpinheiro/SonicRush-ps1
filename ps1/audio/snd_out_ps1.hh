/*
 * P10 WP1/WP2: PS1 SPU backend for dreamcast/game/sound/ (snd_out_*),
 * SPU bank residency (CORE.SRB + JINGLE.SRB + active Z_*.SRB), and telemetry.
 */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct Ps1JingleInfo {
    uint32_t spuAddr;
    uint32_t spuBytes;
    uint32_t samples;
    uint16_t rate;
    uint8_t loop;
    char name[16];
};

struct Ps1SndEvent {
    uint32_t frame;
    uint8_t kind;   /* 1=start, 2=stop */
    uint8_t ch;
    uint16_t wave;
    uint32_t freq;
    uint16_t vol;
    uint8_t pan;
    uint8_t pad;
};

/* Boot-time preload of CORE.SRB (0x01000..0x30FFF) and JINGLE.SRB (0x31000..0x38FFF) into SPU RAM. */
int ps1AudioBootPreload(void);
bool ps1AudioLoadIcon(void);
/* Look up a resident jingle in JINGLE.SRB by slug ("SEQ_1up", "SEQ_muteki", "SEQ_brethless"). */
const struct Ps1JingleInfo *ps1AudioFindJingle(const char *name);
/* Count currently active hardware SPU voices (0..23) via ENVX != 0. */
uint32_t ps1AudioActiveVoices(void);
/* Resolve a Dreamcast audio path ("/cd/sound/z1s.srb", "/cd/music/streams.txt") to FILES.TBL entry. */
int ps1AudioResolvePath(const char *path, uint32_t *lba, uint32_t *size);
/* Temporary zero-heap CD read into OverlaySlot scratch (must be paired with ps1AudioReleaseTemp). */
void *ps1AudioReadTemp(const char *path, uint32_t *outSize, void **outMark);
void ps1AudioReleaseTemp(void *mark);

/* Telemetry globals (inspected by ds_boot / GDB / sndcheck.py). */
extern volatile uint32_t g_srSndStarts;
extern volatile uint32_t g_srSndStops;
extern volatile uint32_t g_srSndVoicePeak;
extern volatile uint32_t g_srSndSpuBytes;
extern volatile uint32_t g_srSndCoreLoaded;
extern volatile uint32_t g_srSndJingleLoaded;
extern volatile uint32_t g_srSndZoneLoaded;
extern volatile uint32_t g_srSndLogCount;
extern struct Ps1SndEvent g_srSndLog[128];

#ifdef __cplusplus
}
#endif
