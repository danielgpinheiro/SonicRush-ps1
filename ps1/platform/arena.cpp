/* Arenas: see arena.hh. */
#include "arena.hh"

volatile uint32_t g_srArena[sr::kArCount][sr::kAsCount];

namespace sr {

namespace {
alignas(8) uint8_t s_poolPack[kArenaBytes[kArPack]];
alignas(8) uint8_t s_poolPool[kArenaBytes[kArPool]];
}  // namespace

/* the top-of-RAM overlay slot, placed by ps1/overlay.ld */
extern "C" uint8_t __sru_overlay_slot[];

Arena g_arena[kArCount];

void arenaInit() {
    g_arena[kArOverlay].setup(kArOverlay, __sru_overlay_slot, kArenaBytes[kArOverlay]);
    g_arena[kArPack].setup(kArPack, s_poolPack, sizeof(s_poolPack));
    g_arena[kArPool].setup(kArPool, s_poolPool, sizeof(s_poolPool));
}

void Arena::setup(ArenaKind kind, uint8_t *base, uint32_t bytes) {
    m_kind = kind;
    m_base = m_low = base;
    m_end = base + bytes;
    for (unsigned k = 0; k < kAsCount; k++) g_srArena[kind][k] = 0;
    g_srArena[kind][kAsBytes] = bytes;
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
