/*
 * P16 WP3.5 + P10: the port's own sector read (stray Complete tolerated),
 * plus global FILES.TBL lookup (zero ISO directory seeks after boot) and
 * XA-stream coordination (one CD action at a time).
 */
#pragma once

#include <stdint.h>

#include <EASTL/functional.h>

/* completes dropped before a read's own Pause: only the stock PCSX-Redux app sends them */
extern volatile uint32_t g_ps1CdReadStray;
/* blocking-read census: reads, sectors, vertical blanks spent waiting (load-time evidence) */
extern volatile uint32_t g_srCdDropTest; /* debug/test: drop the READN of the Nth read from now */
extern volatile uint32_t g_srCdReads, g_srCdSectors, g_srCdVblanks, g_srCdRetries, g_srCdAborts, g_srCdGiveUps;

/* One 2 KiB sector scratch for short one-shot blocking reads (never held across a frame). */
extern uint8_t g_srSector2k[2048];

/* Register FILES.TBL copy in persistent .bss (called once at boot after FILES.TBL is verified). */
void sr_ftbBind(const uint8_t *ftb, uint32_t files);
/* Look up an uppercase filename in FILES.TBL with zero CD directory seeks. */
bool sr_ftbFind(const char *name, uint32_t *lba, uint32_t *size);
uint32_t sr_ftbCount();

/* Register a pre-read callback (XA streamer registers PS1XaStopForFileRead so data reads never collide). */
void sr_cdSetPreReadHook(void (*fn)());

/* One sector run, asynchronous like psyqo's readSectors: the callback comes from the frame loop's callbacks. */
void sr_cdReadSectors(uint32_t lba, uint32_t count, void *dst, eastl::function<void(bool)> &&callback);

/* Poll until the action completes; uses the port's stray-tolerant action. */
bool sr_cdReadBlocking(uint32_t lba, uint32_t count, void *dst);
