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

extern "C" void *__wrap_memcpy(void *dst, const void *src, size_t n) {
    auto *d = (uint8_t *)dst;
    const auto *s = (const uint8_t *)src;
    if ((((uintptr_t)d | (uintptr_t)s) & 3) == 0) {
        auto *dw = (uint32_t *)d;
        const auto *sw = (const uint32_t *)s;
        size_t words = n / 4;
        n &= 3;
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

extern "C" void *malloc(size_t n) { return libc_malloc(n); }
extern "C" void *calloc(size_t nm, size_t sz) {
    const size_t tot = nm * sz;
    void *p = libc_malloc(tot);
    if (p) __wrap_memset(p, 0, tot);
    return p;
}
extern "C" void *realloc(void *p, size_t n) {
    if (p && ps1_vfs_owns && ps1_vfs_owns(p)) return nullptr;
    return libc_realloc(p, n);
}
extern "C" void free(void *p) {
    if (!p) return;
    if (ps1_vfs_owns && ps1_vfs_owns(p)) return;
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
