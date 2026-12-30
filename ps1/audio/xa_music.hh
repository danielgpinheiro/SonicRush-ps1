/*
 * P10 WP3: Hardened 8x-interleaved CD-XA music streamer.
 * Ported from RSDKv5-ps1/ps1/xa_music.hh + 40-cd-lost-answer-recovery.md,
 * extended for Sonic Rush's MUSIC.TBL v2 (12 files, 121 tracks) and
 * zero-seek CdlSetfilter Ch0 <-> Ch1 dual-layer switching (Water Palace / Dead Line).
 */
#pragma once

#include <stdint.h>

bool PS1XaInit();
/* Look up a track by slug ("z1s__SEQ_1sonic", "z2s__SEQ_2sonic", etc.); returns index or -1. */
/* FNV-1a over the first 24 characters; "#<8 hex digits>" stands for a name of that hash (bgm.c keeps no names) */
uint32_t PS1SlugHash(const char *s);
int PS1XaFindTrack(const char *slug);
void PS1XaPlay(int track, bool loop);
/* the XA channel a track starts on (its MUSIC.TBL record) */
int PS1XaTrackChannel(int track);
/* Zero-seek channel switch within the currently playing XA file (e.g. Ch0 <-> Ch1 for Water Palace / Dead Line). */
bool PS1XaSetChannel(uint8_t newChannel);
void PS1XaStop();
void PS1XaStopAsync();
void PS1XaPause();
void PS1XaResume();
/* Call once per 60 Hz frame: handles pending starts, exact loop sector jumps, and end-of-track stop. */
void PS1XaService();
bool PS1XaIdle();
bool PS1XaPlaying();
bool PS1XaPaused();
bool PS1XaEnded();
/* Returns current seam-fade gain (0..0x7FFF) to multiply with SPU CD-volume. */
uint32_t PS1XaSeamGain();
/* Safety hook registered with cdread.cpp: pauses XA before any CD data read. */
void PS1XaStopForFileRead();

/* Telemetry counters (verified by ds_boot / audt / GDB). */
extern volatile uint32_t g_srXaReady;
extern volatile uint32_t g_srXaStarts;
extern volatile uint32_t g_srXaLoops;
extern volatile uint32_t g_srXaEnds;
extern volatile uint32_t g_srXaLayerSwitches;
extern volatile uint32_t g_srXaPauses;
extern volatile uint32_t g_srXaResumes;
extern volatile uint32_t g_srXaForcedStops;
extern volatile uint32_t g_srXaAborts;
extern volatile uint32_t g_srXaGiveUps;
extern volatile uint32_t g_srXaLost;     /* plays the drive ended by itself, started again */
extern volatile uint32_t g_srXaLostTest; /* debug/test */
extern volatile uint32_t g_srXaUnderruns;
extern volatile int32_t g_srXaTrack;
extern volatile int32_t g_srXaChannel;
