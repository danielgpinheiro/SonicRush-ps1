/*
 * P03 WP1: the libc seam the build wraps (-Wl,--wrap=memcpy,--wrap=memset).
 *
 * nugget's psyqo links a BIOS-call memcpy (A(2Ah), 160 clk per byte); converted-data copies and clear loops must not
 * pay that. These are word copies with a byte tail, compiled with -fno-tree-loop-distribute-patterns so the loops
 * cannot be turned back into a memcpy call and recurse.
 */
#include <stdint.h>
#include <stddef.h>
#include "psyqo/alloc.h"
#include "platform/arena.hh"
#include "srbuild.h"
#include <common/syscalls/syscalls.h>

extern "C" void *__wrap_memcpy(void *dst, const void *src, size_t n) {
    auto *d = (uint8_t *)dst;
    const auto *s = (const uint8_t *)src;
    if ((((uintptr_t)d | (uintptr_t)s) & 3) == 0) {
        auto *dw = (uint32_t *)d;
        const auto *sw = (const uint32_t *)s;
        size_t words = n / 4;
        n &= 3;
        for (; words >= 8; words -= 8, dw += 8, sw += 8) {
            const uint32_t a = sw[0], b = sw[1], c = sw[2], e = sw[3];
            dw[0] = a; dw[1] = b; dw[2] = c; dw[3] = e;
            const uint32_t f = sw[4], g = sw[5], h = sw[6], i = sw[7];
            dw[4] = f; dw[5] = g; dw[6] = h; dw[7] = i;
        }
        while (words--) *dw++ = *sw++;
        d = (uint8_t *)dw;
        s = (const uint8_t *)sw;
    }
    while (n--) *d++ = *s++;
    return dst;
}

extern "C" void *__wrap_memset(void *dst, int c, size_t n) {
    auto *d = (uint8_t *)dst;
    const uint8_t b = (uint8_t)c;
    if (((uintptr_t)d & 3) == 0) {
        uint32_t w = (uint32_t)b * 0x01010101u;
        auto *dw = (uint32_t *)d;
        size_t words = n / 4;
        n &= 3;
        while (words--) *dw++ = w;
        d = (uint8_t *)dw;
    }
    while (n--) *d++ = b;
    return dst;
}

extern "C" int ps1_vfs_owns(const void *p) __attribute__((weak));

/* Stage heap spill (review RV-13): the libc heap is what is left between .bss and the overlay slot (~58 KiB), while
 * the Pack / Pool arenas keep stage-lifetime slack. While a stage runs (core.cpp sr_heapSpill(1)) a request the heap
 * cannot meet is placed in that slack (Pack first, then Pool, then what the stage's overlays leave of their slot) behind an 8-byte size word; such blocks are never freed
 * singly (free ignores them) and go with the arenas' reset at the next scene load. */
volatile uint32_t g_srHeapSpillBytes, g_srHeapSpillFails;
static bool s_spill;
/* room inside the overlay slot that a race's caller vouches for (code of zones it does not run): used first */
static struct { uint8_t *p, *end; } s_extra[2];
extern "C" void sr_heapSpillExtra(int i, void *base, void *end) {
    s_extra[i & 1].p = (uint8_t *)(((uintptr_t)base + 7u) & ~7u);
    s_extra[i & 1].end = (uint8_t *)end;
}
extern "C" uint32_t sr_heapSpillExtraRoom() {
    return (uint32_t)(s_extra[0].end - s_extra[0].p) + (uint32_t)(s_extra[1].end - s_extra[1].p);
}
extern "C" void sr_heapSpill(int on) {
    s_spill = on != 0;
    if (!on) s_extra[0] = s_extra[1] = {nullptr, nullptr};
    sr::overlayRestoreEnd();
}
/* the overlay slot is also the sound banks' and tables' CD scratch while a stage runs (snd_out_ps1.cpp): spilled
 * blocks come from its top end, outside any mark / release pair, and leave this much */
static constexpr uint32_t kOverlayKeep = 20u * 1024u;

static void *spillAlloc(size_t n) {
    if (!s_spill) return nullptr;
    for (auto &x : s_extra) {
        const uint32_t need = ((uint32_t)n + 15u) & ~7u;
        if ((uint32_t)(x.end - x.p) < need) continue;
        uint8_t *q = x.p;
        x.p += need;
        *reinterpret_cast<uint32_t *>(q) = (uint32_t)n;
        g_srHeapSpillBytes = g_srHeapSpillBytes + (uint32_t)n;
        return q + 8;
    }
    const sr::ArenaKind kinds[2] = {sr::kArPack, sr::kArPool};
    for (auto k : kinds) {
        uint8_t *q = sr::g_arena[k].alloc((uint32_t)n + 8u, 8);
        if (q) {
            *reinterpret_cast<uint32_t *>(q) = (uint32_t)n;
            g_srHeapSpillBytes = g_srHeapSpillBytes + (uint32_t)n;
            return q + 8;
        }
    }
    if (uint8_t *q = sr::arenaTakeTop(sr::kArOverlay, (uint32_t)n + 8u, kOverlayKeep)) {
        *reinterpret_cast<uint32_t *>(q) = (uint32_t)n;
        g_srHeapSpillBytes = g_srHeapSpillBytes + (uint32_t)n;
        return q + 8;
    }
    g_srHeapSpillFails = g_srHeapSpillFails + 1;
#if SR_DEBUG_OVERLAY || SR_TEST
    ramsyscall_printf("SRUSH heap: no room for %u B (Pack %u Pool %u Overlay %u free)\n", (unsigned)n,
                      (unsigned)sr::g_arena[sr::kArPack].room(), (unsigned)sr::g_arena[sr::kArPool].room(),
                      (unsigned)sr::g_arena[sr::kArOverlay].room());
#endif
    return nullptr;
}

extern "C" void *malloc(size_t n) {
    void *p = libc_malloc(n);
    return p ? p : spillAlloc(n);
}
extern "C" void *calloc(size_t nm, size_t sz) {
    if (sz && nm > (size_t)0x7fffffff / sz) return nullptr;
    const size_t tot = nm * sz;
    void *p = malloc(tot);
    if (p) __wrap_memset(p, 0, tot);
    return p;
}
extern "C" void free(void *p);
extern "C" void *realloc(void *p, size_t n) {
    if (p && ps1_vfs_owns && ps1_vfs_owns(p)) return nullptr;
    if (p && sr::arenaOwns(p)) {
        const uint32_t old = reinterpret_cast<const uint32_t *>(p)[-2];
        void *q = malloc(n);
        if (q) __wrap_memcpy(q, p, old < n ? old : n);
        return q;
    }
    void *r = libc_realloc(p, n);
    if (r || !n || !p) return r;
    /* the heap cannot grow the block: move it to the spill (the old size is unknown, so n bytes are copied; the
     * tail past the old size is unspecified, as realloc allows) */
    void *q = spillAlloc(n);
    if (q) {
        __wrap_memcpy(q, p, n);
        libc_free(p);
    }
    return q;
}
extern "C" void free(void *p) {
    if (!p) return;
    if (ps1_vfs_owns && ps1_vfs_owns(p)) return;
    if (sr::arenaOwns(p)) return;
    libc_free(p);
}
extern "C" int abs(int x) { return x < 0 ? -x : x; }

/* Small insertion sort (used by ui_draw.c sort_quads on <= 256 pointers) */
extern "C" void qsort(void *base, size_t nmemb, size_t size, int (*compar)(const void *, const void *)) {
    uint8_t *b = (uint8_t *)base;
    uint8_t tmp[64];
    if (size > sizeof(tmp)) return;
    for (size_t i = 1; i < nmemb; i++) {
        __wrap_memcpy(tmp, b + i * size, size);
        size_t j = i;
        while (j > 0 && compar(b + (j - 1) * size, tmp) > 0) {
            __wrap_memcpy(b + j * size, b + (j - 1) * size, size);
            j--;
        }
        __wrap_memcpy(b + j * size, tmp, size);
    }
}
