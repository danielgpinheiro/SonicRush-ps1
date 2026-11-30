/*
 * P03 WP1: the libc seam the build wraps (-Wl,--wrap=memcpy,--wrap=memset).
 *
 * nugget's psyqo links a BIOS-call memcpy (A(2Ah), 160 clk per byte); converted-data copies and clear loops must not
 * pay that. These are word copies with a byte tail, compiled with -fno-tree-loop-distribute-patterns so the loops
 * cannot be turned back into a memcpy call and recurse.
 */
#include <stdint.h>
#include <stddef.h>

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
