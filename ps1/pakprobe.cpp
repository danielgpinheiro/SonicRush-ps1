// P04 WP4 console acceptance: RPAK -> VRAM -> readback, all rules the converter's `check` enforces on the host.
#include "pakprobe.hh"

#if SR_TEST_PAK

#include <stdint.h>

#include <psyqo/gpu.hh>
#include <psyqo/hardware/gpu.hh>

extern psyqo::GPU *g_ps1GPU;

volatile uint32_t g_srPakBytes = 0, g_srPakSections = 0, g_srPakCrc = 0, g_srPakVramCrc = 0;
volatile uint32_t g_srPakClutCrc = 0, g_srPakBgCrc = 0, g_srPakMismatch = 0;

namespace {

constexpr uint32_t kCrcPoly = 0xEDB88320u;

uint32_t crc32(const uint8_t *p, uint32_t n, uint32_t c = 0xFFFFFFFFu)
{
    for (uint32_t i = 0; i < n; ++i) {
        c ^= p[i];
        for (int k = 0; k < 8; ++k) c = (c >> 1) ^ ((c & 1) ? kCrcPoly : 0);
    }
    return ~c;
}

uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
bool same4(const uint8_t *p, const char *s) { return p[0] == (uint8_t)s[0] && p[1] == (uint8_t)s[1] && p[2] == (uint8_t)s[2] && p[3] == (uint8_t)s[3]; }

void fifo() { while (!(psyqo::Hardware::GPU::Ctrl & (1u << 26))) {} }
void readReady() { while (!(psyqo::Hardware::GPU::Ctrl & (1u << 27))) {} }

/* psyqo's DMA upload: bit 26 is not a data-word wait (it reads 0 inside a GP0(A0h) transfer on a spec-following GPU) */
void upload(const uint8_t *src, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    g_ps1GPU->uploadToVRAM(reinterpret_cast<const uint16_t *>(src),
                           psyqo::Rect{.pos = {{.x = (int16_t)x, .y = (int16_t)y}},
                                       .size = {{.w = (int16_t)w, .h = (int16_t)h}}});
}

void readback(uint8_t *dst, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    using namespace psyqo::Hardware;
    fifo();
    GPU::Data = 0xC0000000u;
    GPU::Data = (y << 16) | x;
    GPU::Data = (h << 16) | w;
    readReady();
    const uint32_t pixels = w * h;
    for (uint32_t i = 0; i < pixels / 2; ++i) {
        const uint32_t v = (uint32_t)GPU::Data;
        dst[i * 4 + 0] = (uint8_t)v;
        dst[i * 4 + 1] = (uint8_t)(v >> 8);
        dst[i * 4 + 2] = (uint8_t)(v >> 16);
        dst[i * 4 + 3] = (uint8_t)(v >> 24);
    }
}

struct Section {
    const uint8_t *data;
    uint32_t size, crc;
};

} // namespace

bool srPakProbe(const uint8_t *image, uint32_t size, uint8_t *scratch, uint32_t scratchBytes)
{
    g_srPakMismatch = 0;
    g_srPakBytes    = size;
    if (!image || !scratch || size < 48 || !same4(image, "RPAK")) return false;
    const uint32_t count = le16(image + 6);
    const uint32_t total = le32(image + 8);
    const uint32_t crc   = le32(image + 12);
    g_srPakSections      = count;
    g_srPakCrc           = crc;
    if (le16(image + 4) != 1 || count == 0 || count > 32 || total != size) return false;

    /* pack CRC: the whole image with the CRC field itself zeroed */
    uint8_t saved[4] = {image[12], image[13], image[14], image[15]};
    uint32_t *field  = (uint32_t *)(uintptr_t)(image + 12);
    *field           = 0;
    const uint32_t want = crc32(image, size);
    *field             = (uint32_t)saved[0] | ((uint32_t)saved[1] << 8) | ((uint32_t)saved[2] << 16) | ((uint32_t)saved[3] << 24);
    if (want != crc) return false;

    Section sections[32]{};
    for (uint32_t i = 0; i < count && i < 32; ++i) {
        const uint8_t *e = image + 32 + i * 16;
        const uint32_t off = le32(e + 4), len = le32(e + 8), scrc = le32(e + 12);
        if ((off & 2047) || off < 32 + count * 16 || off + len > size) return false;
        if (crc32(image + off, len) != scrc) return false;
        sections[i] = {image + off, len, scrc};
    }

    /* the VRAM table drives the test: one entry per upload section, its rect and depth */
    const uint8_t *vram = nullptr;
    uint32_t vramSize = 0;
    for (uint32_t i = 0; i < count && i < 32; ++i) {
        if (same4(image + 32 + i * 16, "VRAM")) {
            vram     = sections[i].data;
            vramSize = sections[i].size;
        }
    }
    if (!vram || vramSize == 0 || (vramSize % 16)) return false;

    bool sawChr = false, sawClut = false;
    for (uint32_t off = 0; off < vramSize; off += 16) {
        const uint8_t *e = vram + off;
        const uint32_t x = le16(e + 4), y = le16(e + 6), w = le16(e + 8), h = le16(e + 10);
        const uint8_t bpp = e[12], kind = e[13];
        if (w == 0 || h == 0 || x + w > 1024 || y + h > 512 || (w * h) % 2) return false;
        if ((bpp != 4 && bpp != 8) || (kind != 0 && kind != 1)) return false;
        const Section *src = nullptr;
        for (uint32_t i = 0; i < count && i < 32; ++i) {
            const uint8_t *tag = image + 32 + i * 16;
            if (same4(tag, (const char *)e))
                src = &sections[i];
        }
        if (!src || src->size != w * h * 2 || src->size > scratchBytes) return false;
        upload(src->data, x, y, w, h);
        readback(scratch, x, y, w, h);
        uint32_t bad = 0;
        for (uint32_t i = 0; i < src->size; ++i)
            if (scratch[i] != src->data[i]) ++bad;
        g_srPakMismatch += bad;
        if (same4(e, "CLUT")) {
            sawClut = true;
            g_srPakClutCrc = crc32(scratch, src->size);
            for (uint32_t i = 0; i < 256; ++i) {
                const uint16_t c = le16(scratch + i * 2);
                if ((i == 0 && c != 0) || (i != 0 && !(c & 0x8000))) ++g_srPakMismatch;
            }
        } else if (same4(e, "BGPL")) {
            for (uint32_t i = 0; i < 256; ++i) {
                const uint16_t c = le16(scratch + i * 2);
                if (i % 16 == 0) { if (c != 0) ++g_srPakMismatch; }
                else if (!(c & 0x8000)) ++g_srPakMismatch;
            }
        } else if (same4(e, "CHR0")) {
            sawChr = true;
            g_srPakVramCrc = crc32(scratch, src->size);
        } else if (same4(e, "BGCH")) {
            g_srPakBgCrc = crc32(scratch, src->size);
        }
    }
    return sawChr && sawClut && g_srPakMismatch == 0;
}

#endif
