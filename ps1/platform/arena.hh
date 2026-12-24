/* Arenas (P03 WP1): one fixed range of RAM per lifetime, bump allocated, with a high-water mark.
 *
 *   OverlaySlot 256 KiB  one evictable code overlay at the top of RAM (linker symbol __sru_overlay_slot;
 *                        ps1/overlay.ld places .testovl there and ps1/heapcap.ld stops the heap below it)
 *   low slot     36 KiB  under it, shared: lowSlotBoss() / lowSlotStage() below
 *   PackArena   544 KiB  converted scene data read from the disc
 *   PoolArena   208 KiB  short-lived boot/asset blocks
 *
 * The pack and pool pools are .bss arrays, so the heap (what is left above .bss) can never overlap them. alloc()
 * returns null and counts the failure; nothing is freed singly: the owner resets its arena.
 */
#pragma once

#include <stdint.h>

#include "memplan.h"

namespace sr {

enum ArenaKind : unsigned { kArOverlay, kArPack, kArPool, kArCount };
enum ArenaStat : unsigned { kAsBytes, kAsUsed, kAsMost, kAsFailed, kAsCount };

constexpr uint32_t kArenaBytes[kArCount] = {SR_ARENA_OVERLAY_BYTES, SR_ARENA_PACK_BYTES, SR_ARENA_POOL_BYTES};

class Arena {
  public:
    void setup(ArenaKind kind, uint8_t *base, uint32_t bytes);
    void extendTo(uint8_t *newEnd);
    void reset();
    uint8_t *alloc(uint32_t bytes, uint32_t align = 4);
    uint32_t room() const { return (uint32_t)(m_end - m_low); }
    uint8_t *mark() const { return m_low; }
    void release(uint8_t *at) { m_low = at; note(); }

  private:
    void note();
    uint8_t *m_base = nullptr, *m_end = nullptr, *m_low = nullptr;
    ArenaKind m_kind = kArPack;
};

extern Arena g_arena[kArCount];
void arenaInit();
void arenaSetMergedPackPool(bool merged);
/* `bytes` at the end of the pool that outlive every reset and merge, until arenaKeepTop(0): what an act leaves for its
 * return from a Special Stage. Both arenas start empty. */
void *arenaKeepTop(uint32_t bytes);
void arenaExtendPackIntoPool();
void arenaRestorePackPoolSplit();
/* `bytes` from the top end of an arena, keeping `keep` free below: safe beside a mark() / release() pair in progress.
 * overlayRestoreEnd() gives the overlay slot its full size back. */
uint8_t *arenaTakeTop(ArenaKind kind, uint32_t bytes, uint32_t keep);
void overlayRestoreEnd();
/* p lies in one of the arenas (a heap spill block, never freed singly) */
bool arenaOwns(const void *p);

/* The 36 KiB under the overlay slot have two users that never run together (overlay.ld): the 2D stage renderer's work
 * arrays and the 3D boss runtime's code (BOSSRT.OVL: boss acts, 3D cutscenes, Special Stages). lowSlotBoss() reads the
 * code from the disc unless it is there; lowSlotStage() gives the region, cleared, to the stage. */
bool lowSlotBoss();
void lowSlotStage();
bool lowSlotIsBoss();

}  // namespace sr

extern volatile uint32_t g_srArena[sr::kArCount][sr::kAsCount];
