/*
 * P10 WP1: Bare-metal 24-voice PS1 SPU driver.
 * Ported from SonicR-ps1/source/ps1/audio/spu.hh with exact 16-bit MMIO writes,
 * 8 pre-built 224-sample (7 x 32) DS PSG duty ADPCM loops, hardware noise control,
 * and SPU RAM residency layout (CORE + JINGLE + active ZONE <= 508 KiB).
 */
#pragma once

#include <stdint.h>

#define PS1_SPU_SAMPLE_START 0x01000u
#define PS1_SPU_CORE_BASE    0x01000u /* 192 KiB: CORE.SRB (sys_a05, 165 KiB) */
#define PS1_SPU_CORE_CAP     (192u * 1024u)
#define PS1_SPU_JINGLE_BASE  0x31000u /*  32 KiB: JINGLE.SRB (1-UP/Invinc/Drowning, 30 KiB) */
#define PS1_SPU_JINGLE_CAP   (32u * 1024u)
#define PS1_SPU_ZONE_BASE    0x39000u /* 264 KiB: active Z_*.SRB (<= 146 KiB) or SYS.SRB (<= 256 KiB) */
#define PS1_SPU_ICON_BYTES   18496u   /* LOADICON.BIN: the loading picture (render/loading.cpp), kept for good */
#define PS1_SPU_ICON_BASE    0x7AFC0u /* just under the PSG loops; the largest bank, SYS_A08, ends at 0x78DD0 */
#define PS1_SPU_ZONE_CAP     (PS1_SPU_ICON_BASE - PS1_SPU_ZONE_BASE)
#define PS1_SPU_ZONE2_BASE   0x5E000u /* Battle Play optional 2nd bank when zone1 <= 148 KiB */
#define PS1_SPU_PSG_BASE     0x7F800u /* 1 KiB: 8 x 128 B (224 samples = 7 periods of 32) */
#define PS1_SPU_PSG_OVER     4u       /* samples for each of the DS's 8 steps of a period: a finer pitch (REG-105) */
#define PS1_SPU_DUMMY_ADDR   0x7FFE0u /*  16 B: silent looping ADPCM block */
#define PS1_SPU_REVERB_ADDR  0x7FFF0u /*  16 B: reverb park (reverb disabled) */
#define PS1_SPU_SAMPLE_END   PS1_SPU_ICON_BASE
#define PS1_SPU_PITCH_UNIT   4096u    /* 0x1000 = 44100 Hz */

void PS1SpuInit();
/* Blocking SPU DMA4 transfer. `addr` multiple of 8, `data` 4-byte aligned, `len` multiple of 16. */
void PS1SpuWrite(uint32_t addr, const void *data, uint32_t len);
void PS1SpuRead(uint32_t addr, void *data, uint32_t len);

/* Start `voice` (0..23) at `addr` (bytes in SPU RAM), `pitch` (0x1000 = 44100 Hz, max 0x3FFF),
 * fixed stereo volumes `volL`/`volR` in 0..0x3FFF. */
void PS1SpuVoicePlay(int voice, uint32_t addr, uint32_t pitch, uint16_t volL, uint16_t volR);
void PS1SpuVoicePitch(int voice, uint32_t pitch);
void PS1SpuVoiceVolume(int voice, uint16_t volL, uint16_t volR);
void PS1SpuVoiceStop(uint32_t voiceMask);
void PS1SpuVoiceSetNoise(int voice, bool enable);
void PS1SpuSetNoiseClock(uint8_t stepShift);
/* Poll voice completion via ENVX == 0 (never ENDX). */
uint16_t PS1SpuVoiceEnvelope(int voice);
/* CD / XA stereo input volume (0..0x7FFF). */
void PS1SpuSetCdVolume(uint16_t left, uint16_t right);

/* Exact SPU RAM address of DS PSG duty cycle `duty` (0..7). */
inline uint32_t PS1SpuPsgAddr(int duty) { return PS1_SPU_PSG_BASE + (uint32_t)(duty & 7) * 128u; }

extern volatile uint32_t g_ps1SpuDmaBytes;
