/* Arenas: see arena.hh. */
#include "arena.hh"

#include <common/syscalls/syscalls.h>
#include <string.h>

#include "cdread.hh"

volatile uint32_t g_srArena[sr::kArCount][sr::kAsCount];

namespace sr {

namespace {
struct alignas(8) ContigPools {
    uint8_t pack[kArenaBytes[kArPack]];
    uint8_t pool[kArenaBytes[kArPool]];
};
ContigPools s_pools;
uint32_t s_keep;   /* arenaKeepTop: bytes at the end of the pool that no reset or merge gives out */
}  // namespace

/* the top-of-RAM overlay slot, placed by ps1/overlay.ld */
extern "C" uint8_t __sru_overlay_slot[], __sru_low_slot[], __sru_stagework_end[];

Arena g_arena[kArCount];

void arenaInit() {
    g_arena[kArOverlay].setup(kArOverlay, __sru_overlay_slot, kArenaBytes[kArOverlay]);
    g_arena[kArPack].setup(kArPack, s_pools.pack, sizeof(s_pools.pack));
    g_arena[kArPool].setup(kArPool, s_pools.pool, sizeof(s_pools.pool));
}

void arenaSetMergedPackPool(bool merged) {
    if (merged) {
        g_arena[kArPack].setup(kArPack, s_pools.pack, sizeof(s_pools.pack) + sizeof(s_pools.pool) - s_keep);
        g_arena[kArPool].setup(kArPool, s_pools.pool + sizeof(s_pools.pool), 0);
    } else {
        g_arena[kArPack].setup(kArPack, s_pools.pack, sizeof(s_pools.pack));
        g_arena[kArPool].setup(kArPool, s_pools.pool, sizeof(s_pools.pool) - s_keep);
    }
}

void *arenaKeepTop(uint32_t bytes) {
    s_keep = (bytes + 15u) & ~15u;
    arenaSetMergedPackPool(false);
    return s_pools.pool + sizeof(s_pools.pool) - s_keep;
}

void arenaExtendPackIntoPool() {
    g_arena[kArPack].extendTo(s_pools.pool + sizeof(s_pools.pool) - s_keep);
    g_arena[kArPool].setup(kArPool, s_pools.pool + sizeof(s_pools.pool), 0);
}

void arenaRestorePackPoolSplit() {
    g_arena[kArPack].extendTo(s_pools.pack + sizeof(s_pools.pack));
    g_arena[kArPool].setup(kArPool, s_pools.pool, sizeof(s_pools.pool) - s_keep);
}

bool arenaOwns(const void *p) {
    const uint8_t *b = reinterpret_cast<const uint8_t *>(&s_pools);
    const uint8_t *q = static_cast<const uint8_t *>(p);
    if (q >= b && q < b + sizeof(s_pools)) return true;
    return q >= __sru_overlay_slot && q < __sru_overlay_slot + kArenaBytes[kArOverlay];
}

uint8_t *arenaTakeTop(ArenaKind kind, uint32_t bytes, uint32_t keep) {
    Arena &a = g_arena[kind];
    bytes = (bytes + 7u) & ~7u;
    if (a.room() < bytes + keep + 8u) return nullptr;
    uint8_t *at = reinterpret_cast<uint8_t *>((uintptr_t)(a.mark() + a.room() - bytes) & ~(uintptr_t)7u);
    a.extendTo(at);
    return at;
}

void overlayRestoreEnd() { g_arena[kArOverlay].extendTo(__sru_overlay_slot + kArenaBytes[kArOverlay]); }

static bool s_lowBoss;
bool lowSlotIsBoss() { return s_lowBoss; }

bool lowSlotBoss() {
    if (s_lowBoss) return true;
    uint32_t lba = 0, size = 0;
    if (!sr_ftbFind("BOSSRT.OVL", &lba, &size) || size == 0 || size > (uint32_t)(__sru_overlay_slot - __sru_low_slot)) return false;
    if (!sr_cdReadBlocking(lba, (size + 2047u) >> 11, __sru_low_slot)) return false;
    syscall_flushCache();
    s_lowBoss = true;
    return true;
}

void lowSlotStage() {
    s_lowBoss = false;
    memset(__sru_low_slot, 0, (size_t)(__sru_stagework_end - __sru_low_slot));
}

void Arena::setup(ArenaKind kind, uint8_t *base, uint32_t bytes) {
    m_kind = kind;
    m_base = m_low = base;
    m_end = base + bytes;
    for (unsigned k = 0; k < kAsCount; k++) g_srArena[kind][k] = 0;
    g_srArena[kind][kAsBytes] = bytes;
}

void Arena::extendTo(uint8_t *newEnd) {
    m_end = newEnd;
    g_srArena[m_kind][kAsBytes] = (uint32_t)(m_end - m_base);
    note();
}

void Arena::reset() {
    m_low = m_base;
    note();
}

void Arena::note() {
    const uint32_t used = (uint32_t)(m_low - m_base);
    g_srArena[m_kind][kAsUsed] = used;
    if (used > g_srArena[m_kind][kAsMost]) g_srArena[m_kind][kAsMost] = used;
}

uint8_t *Arena::alloc(uint32_t bytes, uint32_t align) {
    const uintptr_t at = ((uintptr_t)m_low + align - 1) & ~(uintptr_t)(align - 1);
    if (!m_base || at > (uintptr_t)m_end || bytes > (uintptr_t)m_end - at) {
        g_srArena[m_kind][kAsFailed] = g_srArena[m_kind][kAsFailed] + 1;
        return nullptr;
    }
    m_low = (uint8_t *)(at + bytes);
    note();
    return (uint8_t *)at;
}

}  // namespace sr
