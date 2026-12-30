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
extern volatile uint32_t g_srCdDropMore; /* debug/test: and of this many commands after it */
extern volatile uint32_t g_srCdStallTest; /* debug/test: every Nth sector is served late, so the drive skips some */
extern volatile uint32_t g_srCdBadTest; /* debug/test: every Nth sector arrives with a wrong word */
extern volatile uint32_t g_srCdBadMade; /* debug/test: how many it made */
extern volatile uint32_t g_srCdSum; /* debug/test: the sum of the CRCs of the sectors given to the game */
extern volatile uint32_t g_srCdBad; /* sectors whose CRC was wrong, each read again */
extern volatile uint32_t g_srCdRetryTest; /* debug/test: the disc error screen goes on after N vertical blanks */
extern volatile uint32_t g_srCdReads, g_srCdSectors, g_srCdVblanks, g_srCdRetries, g_srCdAborts, g_srCdGiveUps, g_srCdSkips;

/* One 2 KiB sector scratch for short one-shot blocking reads (never held across a frame). */
extern uint8_t g_srSector2k[2048];

/* Register FILES.TBL copy in persistent .bss (called once at boot after FILES.TBL is verified). */
void sr_ftbBind(const uint8_t *ftb, uint32_t files);
/* Look up an uppercase filename in FILES.TBL with zero CD directory seeks. */
bool sr_ftbFind(const char *name, uint32_t *lba, uint32_t *size);
/* The same for a file the game cannot do without: on a full disc (with the menus) its absence stops at the disc error
 * screen. The bench discs, which leave files out, get false. */
bool sr_ftbNeed(const char *name, uint32_t *lba, uint32_t *size);
void sr_ftbFullDisc(bool full);
uint32_t sr_ftbCount();

/* Register a pre-read callback (XA streamer registers PS1XaStopForFileRead so data reads never collide). */
void sr_cdSetPreReadHook(void (*fn)());
/* Called once a frame while a blocking read waits (the sound sequencer, REG-155). It must not use the CD. */
void sr_cdSetWaitHook(void (*fn)());

/* The blocking reads below never give a failed read back: after three attempts that bring nothing the player sees the disc error screen
 * and START tries again (render/disc_error.hh). They return false only for a call that makes no sense. */
/* The census of the reads starts here: after the program's own first files, which it has never counted. */
void sr_cdCensusBegin();

/* Poll until the action completes; uses the port's stray-tolerant action. */
bool sr_cdReadBlocking(uint32_t lba, uint32_t count, void *dst);

/* `size` bytes at byte `off` of the file at `lba`, one CD command whatever the alignment. */
bool sr_cdReadBytes(uint32_t lba, uint32_t off, uint32_t size, void *dst);

/* A long run through a small buffer with one CD command: the drive fills one half of buf (bufSectors, even) while the
 * sink uses the other. sink(user, data, index of its first sector, sectors): halves in order, the last one may be
 * shorter; false stops the transfer. The data may be changed in place until the sink returns. */
using SrCdSink = bool (*)(void *user, uint8_t *data, uint32_t first, uint32_t sectors);
bool sr_cdStream(uint32_t lba, uint32_t count, void *buf, uint32_t bufSectors, SrCdSink sink, void *user);
