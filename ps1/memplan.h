/* P03 memory plan (docs/ports/sonic-rush/execution/p03-psyqo-skeleton-and-harness.md WP1).
 *
 * Three fixed lifetimes, one fixed region each, in .bss (or, for the overlay slot, a fixed RAM range at the top:
 * ps1/overlay.ld). The heap (psyqo's allocator) starts at __bss_end and stops at the overlay slot (ps1/heapcap.ld),
 * so no heap block can ever overlap an arena, the stack or the fiber.
 *
 *   OverlaySlot 256 KiB  one evictable code overlay at the top of RAM (TEST.OVL in P03)
 *   PackArena   544 KiB  converted scene data read from the disc (P04+)
 *   PoolArena   208 KiB  short-lived boot/asset blocks; reset between loads
 */
#pragma once

#include "srbuild.h"

#define SR_STACK_BYTES (8u * 1024)        /* main() runs on this .bss array, not the BIOS stack */
#if SR_CORE
/* the game's fiber only runs demoFiberMain (a counter; P03 WP1 test): 1 KiB, not the bench's 12 KiB, is heap back */
#define SR_FIBER_STACK_BYTES (1u * 1024)
#else
#define SR_FIBER_STACK_BYTES (12u * 1024) /* the cooperative fiber's own stack, painted 0x5AFE57AC */
#endif

#define SR_ARENA_OVERLAY_BYTES (256u * 1024)
#if (SR_STAGE_BENCH || SR_MODEL_BENCH) && !SR_CORE
/* P05 bench: BENCH.PAK is read into one static 1.25 MiB buffer *before* any VRAM upload, so no CD read ever
 * follows a large GPU transfer in this diagnostic build. */
#define SR_ARENA_PACK_BYTES (16u * 1024)
#define SR_ARENA_POOL_BYTES (32u * 1024)
#elif SR_CORE && SR_MODEL_BENCH
/* P11 playable build: PackArena holds TRIG+PHYS+compacted Z*.PAK (worst case z61 = 387 KiB <= 400 KiB),
 * PoolArena holds streamed resident BLZ/SON.PAK (~466 KiB), and OverlaySlot (256 KiB) holds
 * ZONES.OVL (~110 KiB) + resident Z*SPR.PAK VFS0+STBL (66..82 KiB) + Z*GMK.PAK (0..25 KiB) + scratch,
 * leaving ~115 KiB free heap below OverlaySlot for objects + UI + audio. */
#define SR_ARENA_PACK_BYTES (388u * 1024)
#if SR_DEBUG_OVERLAY
#define SR_ARENA_POOL_BYTES (348u * 1024) /* the debug build's own code */
#else
#define SR_ARENA_POOL_BYTES (356u * 1024) /* 4 KiB to the heap: the menus and the demos need 23 KiB there (REG-109) */
#endif
#else
#define SR_ARENA_PACK_BYTES (544u * 1024)
#define SR_ARENA_POOL_BYTES (208u * 1024)
#endif
