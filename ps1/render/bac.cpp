/* P05: BAC.PAK metadata, the 8-page VRAM cache and the 64-sprite bench stream (see bac.hh). */
#include "render/bac.hh"

#include <stddef.h>
#include <stdint.h>

#include <psyqo/cdrom-device.hh>
#include <psyqo/gpu.hh>

#include <psyqo/xprintf.h>
#include <psyqo/kernel.hh>

#include "gpu_chain.hh"
#include "platform/cdread.hh"

extern psyqo::GPU *g_ps1GPU;

namespace sr {
volatile uint32_t g_srBacPrims, g_srBacWords, g_srBacPages, g_srBacImages, g_srBacErr;
}

namespace {

constexpr unsigned kMaxNames = 8;
constexpr unsigned kMaxLogicalPages = 8;
constexpr unsigned kMaxImages = 64;
constexpr unsigned kMaxPalettes = 8;
constexpr unsigned kPageBytes = 32768;
constexpr unsigned kPageSectors = kPageBytes / 2048;

const char *const kNames[kMaxNames] = {
    "act__ac_itm_ring",      "act__ac_gmk_spring",  "act__ac_gmk_dash_p", "act__ac_itm_box",
    "act__ac_gmk_goalring",  "act__ac_gmk_marker",  "act__ac_gmk_needle", "act__ac_gmk_special",
};

uint8_t s_bcmh[10240];
uint8_t s_bcim[81920];
uint8_t s_bcpl[10240];
uint8_t s_page[kPageBytes] __attribute__((aligned(64)));
uint8_t s_dir[2048] __attribute__((aligned(64)));

struct Image {
    uint8_t page, palSlot;
    uint16_t pal;
    uint16_t x, y, w, h;
    int16_t ox, oy;
};
struct Page {
    uint16_t src;
    uint16_t vx; /* VRAM x, texpage X base = vx/64 */
    uint16_t vy; /* VRAM y (0 or 256), texpage Y base bit */
    uint8_t loaded;
    uint8_t pad;
};

Image s_img[kMaxImages];
Page s_pages[kMaxLogicalPages];
uint16_t s_palSrc[kMaxPalettes];
unsigned s_palSlot[512];
unsigned s_nImg, s_nPages, s_nPal;
uint32_t s_bacLba, s_bacSize, s_bcpgOff, s_bcpgSize;
const uint8_t *s_ftb;
uint32_t s_files;
psyqo::CDRomDevice *s_cd;
bool s_ready;

inline uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
inline uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
uint32_t pathHash(const char *path) {
    uint32_t h = 2166136261u;
    for (const char *p = path; *p; p++) {
        char c = *p;
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        h = (h ^ (uint8_t)c) * 16777619u;
    }
    return h;
}
uint32_t fnvName(const char *s) {
    uint32_t h = 2166136261u;
    for (const char *p = s; *p; p++) {
        char c = *p;
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        h = (h ^ (uint8_t)c) * 16777619u;
    }
    return h;
}
bool ftbFind(const char *name, uint32_t *lba, uint32_t *size) {
    const uint32_t want = pathHash(name);
    for (uint32_t i = 0; i < s_files; i++) {
        const uint8_t *e = s_ftb + 16 + i * 12;
        if (le32(e) != want) continue;
        *lba = le32(e + 4);
        *size = le32(e + 8);
        return true;
    }
    return false;
}
bool readAt(uint32_t off, uint32_t bytes, uint8_t *dst) {
    if (off + bytes > s_bacSize) return false;
    const uint32_t s0 = off / 2048u, skip = off % 2048u;
    const uint32_t sectors = (skip + bytes + 2047u) / 2048u;
    uint8_t *tmp = dst;
    if (skip) {
        if (sectors > kPageSectors) return false;
        if (!sr_cdReadBlocking(s_bacLba + s0, sectors, s_page)) return false;
        for (uint32_t i = 0; i < bytes; i++) tmp[i] = s_page[skip + i];
        return true;
    }
    for (uint32_t s = 0; s < sectors; s += 16) {
        const uint32_t n = sectors - s < 16 ? sectors - s : 16;
        if (!sr_cdReadBlocking(s_bacLba + s0 + s, n, tmp + s * 2048)) return false;
    }
    return true;
}
bool section(const char *tag, uint32_t *off, uint32_t *len) {
    const unsigned count = le16(s_dir + 6);
    for (unsigned i = 0; i < count; i++) {
        const uint8_t *e = s_dir + 32 + i * 16;
        if (e[0] != (uint8_t)tag[0] || e[1] != (uint8_t)tag[1] || e[2] != (uint8_t)tag[2] ||
            e[3] != (uint8_t)tag[3])
            continue;
        *off = le32(e + 4);
        *len = le32(e + 8);
        return true;
    }
    return false;
}
bool loadSection(const char *tag, uint8_t *dst, uint32_t cap) {
    uint32_t off = 0, len = 0;
    if (!section(tag, &off, &len) || len > cap) return false;
    return readAt(off, len, dst);
}

uint32_t paletteAddr(unsigned slot) { return (504u << 6) | ((576u + slot * 16u) >> 4); }
uint32_t texpage(unsigned pageIndex) {
    const Page &p = s_pages[pageIndex];
    return 0xE1000000u | (p.vx / 64u) | (p.vy ? (1u << 4) : 0u);
}
uint32_t xy(int x, int y) { return ((uint32_t)(y & 0xffff) << 16) | (uint32_t)(x & 0xffff); }

unsigned findBac(uint32_t hash) {
    const unsigned n = le16(s_bcmh);
    for (unsigned i = 0; i < n; i++) {
        const uint8_t *e = s_bcmh + 2 + i * 20;
        if (le32(e) == hash) return i;
    }
    return 0xffffffffu;
}

}  // namespace

namespace sr {

bool bacReady() { return s_ready; }

/* P05 bench: the same metadata and pages, already in RAM in BENCH.PAK (one CD read at boot). */
bool bacStartMem(const uint8_t *bcmh, uint32_t bcmhLen, const uint8_t *bcim, uint32_t bcimLen,
                 const uint8_t *bcpl, uint32_t bcplLen, const uint8_t *pgid, uint32_t pgidLen,
                 const uint8_t *bcpg, uint32_t bcpgLen) {
    s_ready = false;
    g_srBacErr = 0;
    g_srBacPages = 0;
    g_srBacImages = 0;
    s_nImg = s_nPages = s_nPal = 0;
    if (!bcmh || !bcim || !bcpl || !pgid || !bcpg || bcmhLen > sizeof(s_bcmh) || bcimLen > sizeof(s_bcim) ||
        bcplLen > sizeof(s_bcpl) || pgidLen < 2)
        { g_srBacErr = 20; return false; }
    for (uint32_t i = 0; i < bcmhLen; i++) s_bcmh[i] = bcmh[i];
    for (uint32_t i = 0; i < bcimLen; i++) s_bcim[i] = bcim[i];
    for (uint32_t i = 0; i < bcplLen; i++) s_bcpl[i] = bcpl[i];
    const unsigned imgCount = le16(s_bcim), palCount = le16(s_bcpl);
    if (!le16(s_bcmh) || !imgCount || !palCount) { g_srBacErr = 21; return false; }
    for (unsigned n = 0; n < kMaxNames && s_nImg < kMaxImages; n++) {
        const unsigned bac = findBac(fnvName(kNames[n]));
        if (bac == 0xffffffffu) continue;
        const uint8_t *e = s_bcmh + 2 + bac * 20;
        const unsigned first = le16(e + 4), count = le16(e + 6);
        for (unsigned k = 0; k < count && s_nImg < kMaxImages; k++) {
            const unsigned ii = first + k;
            if (ii >= imgCount) break;
            const uint8_t *im = s_bcim + 2 + ii * 20;
            Image &d = s_img[s_nImg];
            d.page = im[0]; d.pal = le16(im + 2); d.x = le16(im + 4); d.y = le16(im + 6);
            d.w = le16(im + 8); d.h = le16(im + 10); d.ox = (int16_t)le16(im + 12); d.oy = (int16_t)le16(im + 14);
            if (!d.w || !d.h || d.w > 64 || d.h > 64) continue;
            unsigned pi = 0xffffffffu;
            for (unsigned q = 0; q < s_nPages; q++) if (s_pages[q].src == d.page) { pi = q; break; }
            if (pi == 0xffffffffu) {
                if (s_nPages >= kMaxLogicalPages) continue;
                /* Disjoint from stage CHR0 (320..447,y=0), BGCH (448..511,y=0), block cache (768..895), and 3D (896..1023). */
                static constexpr uint16_t kBacVx[kMaxLogicalPages] = {512, 576, 640, 704, 320, 384, 448, 512};
                static constexpr uint16_t kBacVy[kMaxLogicalPages] = {0,   0,   0,   0,   256, 256, 256, 256};
                pi = s_nPages++; s_pages[pi].src = d.page; s_pages[pi].vx = kBacVx[pi];
                s_pages[pi].vy = kBacVy[pi]; s_pages[pi].loaded = 0;
            }
            unsigned ps = 0xffffffffu;
            for (unsigned q = 0; q < s_nPal; q++) if (s_palSrc[q] == d.pal) { ps = q; break; }
            if (ps == 0xffffffffu) { if (s_nPal >= kMaxPalettes) continue; ps = s_nPal++; s_palSrc[ps] = d.pal; }
            d.palSlot = (uint8_t)ps;
            s_nImg++;
        }
    }
    if (!s_nImg || !s_nPages) { g_srBacErr = 22; return false; }
    uint16_t pal[16];
    for (unsigned p = 0; p < s_nPal; p++) {
        if (s_palSrc[p] >= palCount) { g_srBacErr = 23; return false; }
        const uint8_t *src = s_bcpl + 2 + (uint32_t)s_palSrc[p] * 32;
        for (unsigned i = 0; i < 16; i++) pal[i] = le16(src + i * 2);
        g_ps1GPU->uploadToVRAM(pal, {.pos = {{.x = (int16_t)(576 + p * 16), .y = 504}}, .size = {{.w = 16, .h = 1}}});
    }
    const unsigned pageCount = le16(pgid);
    for (unsigned p = 0; p < s_nPages; p++) {
        unsigned slot = 0xffffffffu;
        for (unsigned q = 0; q < pageCount; q++) if (le16(pgid + 2 + q * 2) == s_pages[p].src) { slot = q; break; }
        if (slot == 0xffffffffu || (slot + 1) * kPageBytes > bcpgLen) { g_srBacErr = 24; return false; }
        g_ps1GPU->uploadToVRAM(reinterpret_cast<const uint16_t *>(bcpg + slot * kPageBytes),
                               {.pos = {{.x = (int16_t)s_pages[p].vx, .y = (int16_t)s_pages[p].vy}},
                                .size = {{.w = 64, .h = 256}}});
        s_pages[p].loaded = 1;
    }
    g_srBacPages = s_nPages;
    g_srBacImages = s_nImg;
    s_ready = true;
    return true;
}

bool bacStart(const uint8_t *ftb, uint32_t files, psyqo::CDRomDevice *cd) {
    s_ready = false;
    g_srBacErr = 0;
    s_ftb = ftb;
    s_files = files;
    s_cd = cd;
    s_nImg = s_nPages = s_nPal = 0;
    if (!ftb || !cd) { g_srBacErr = 1; return false; }
    if (!ftbFind("BAC.PAK", &s_bacLba, &s_bacSize) || !s_bacLba || s_bacSize < 2048) { g_srBacErr = 2; return false; }
    if (!sr_cdReadBlocking(s_bacLba, 1, s_dir)) { g_srBacErr = 3; return false; }
    if (s_dir[0] != 'R' || s_dir[1] != 'P' || s_dir[2] != 'A' || s_dir[3] != 'K') { g_srBacErr = 4; return false; }
    uint32_t off = 0, len = 0;
    if (!loadSection("BCMH", s_bcmh, sizeof(s_bcmh)) || !loadSection("BCIM", s_bcim, sizeof(s_bcim)) ||
        !loadSection("BCPL", s_bcpl, sizeof(s_bcpl))) { g_srBacErr = 5; return false; }
    if (!section("BCPG", &off, &len)) { g_srBacErr = 6; return false; }
    s_bcpgOff = off;
    s_bcpgSize = len;
    const unsigned imgCount = le16(s_bcim);
    const unsigned palCount = le16(s_bcpl);
    if (!le16(s_bcmh) || !imgCount || !palCount) { g_srBacErr = 7; return false; }

    /* Collect the first 64 images of the eight common BACs in name order. */
    for (unsigned n = 0; n < kMaxNames && s_nImg < kMaxImages; n++) {
        const unsigned bac = findBac(fnvName(kNames[n]));
        if (bac == 0xffffffffu) continue;
        const uint8_t *e = s_bcmh + 2 + bac * 20;
        const unsigned first = le16(e + 4), count = le16(e + 6);
        for (unsigned k = 0; k < count && s_nImg < kMaxImages; k++) {
            const unsigned ii = first + k;
            if (ii >= imgCount) break;
            const uint8_t *im = s_bcim + 2 + ii * 20;
            Image &d = s_img[s_nImg];
            d.page = im[0];
            d.pal = le16(im + 2);
            d.x = le16(im + 4);
            d.y = le16(im + 6);
            d.w = le16(im + 8);
            d.h = le16(im + 10);
            d.ox = (int16_t)le16(im + 12);
            d.oy = (int16_t)le16(im + 14);
            if (d.w == 0 || d.h == 0 || d.w > 128 || d.h > 128) continue;
            /* page, then palette slot */
            unsigned pi = 0xffffffffu;
            for (unsigned q = 0; q < s_nPages; q++)
                if (s_pages[q].src == d.page) { pi = q; break; }
            if (pi == 0xffffffffu) {
                if (s_nPages >= kMaxLogicalPages) continue;
                static constexpr uint16_t kBacVx2[kMaxLogicalPages] = {512, 576, 640, 704, 320, 384, 448, 512};
                static constexpr uint16_t kBacVy2[kMaxLogicalPages] = {0,   0,   0,   0,   256, 256, 256, 256};
                pi = s_nPages++;
                s_pages[pi].src = d.page;
                s_pages[pi].vx = kBacVx2[pi];
                s_pages[pi].vy = kBacVy2[pi];
                s_pages[pi].loaded = 0;
            }
            unsigned ps = 0xffffffffu;
            for (unsigned q = 0; q < s_nPal; q++)
                if (s_palSrc[q] == d.pal) { ps = q; break; }
            if (ps == 0xffffffffu) {
                if (s_nPal >= kMaxPalettes) continue;
                ps = s_nPal++;
                s_palSrc[ps] = d.pal;
            }
            d.palSlot = (uint8_t)ps;
            s_nImg++;
        }
    }
    if (!s_nImg || !s_nPages) { g_srBacErr = 8; return false; }

    /* Upload the 16-word palettes to (576 + slot*16, 504). */
    uint16_t pal[16];
    for (unsigned p = 0; p < s_nPal; p++) {
        if (s_palSrc[p] >= palCount) { g_srBacErr = 9; return false; }
        const uint8_t *src = s_bcpl + 2 + (uint32_t)s_palSrc[p] * 32;
        for (unsigned i = 0; i < 16; i++) pal[i] = le16(src + i * 2);
        g_ps1GPU->uploadToVRAM(pal, {.pos = {{.x = (int16_t)(576 + p * 16), .y = 504}},
                                     .size = {{.w = 16, .h = 1}}});
    }
    /* Read and upload the pages the chosen images use, at (page*64, 256). */
    for (unsigned p = 0; p < s_nPages; p++) {
        const uint32_t pageOff = s_bcpgOff + (uint32_t)s_pages[p].src * kPageBytes;
        if (pageOff + kPageBytes > s_bcpgOff + s_bcpgSize || pageOff + kPageBytes > s_bacSize) { g_srBacErr = 10; return false; }
        if (!sr_cdReadBlocking(s_bacLba + pageOff / 2048u, kPageSectors, s_page)) { g_srBacErr = 11; return false; }
        g_ps1GPU->uploadToVRAM(reinterpret_cast<const uint16_t *>(s_page),
                               {.pos = {{.x = (int16_t)s_pages[p].vx, .y = (int16_t)s_pages[p].vy}},
                                .size = {{.w = 64, .h = 256}}});
        s_pages[p].loaded = 1;
    }
    g_srBacPages = s_nPages;
    g_srBacImages = s_nImg;
    s_ready = true;
    return true;
}

void bacDraw(unsigned frame) {
    if (!s_ready || !s_nImg) return;
    g_srBacPrims = 0;
    g_srBacWords = 0;
    for (unsigned i = 0; i < s_nImg; i++) {
        const Image &im = s_img[i];
        unsigned pi = 0;
        for (; pi < s_nPages; pi++)
            if (s_pages[pi].src == im.page) break;
        if (pi >= s_nPages) continue;
        const int px = (int)((i % 8) * 38 + 4) - im.ox;
        const int py = (int)((i / 8) * 28 + 6) - im.oy + (int)(frame & 0);
        if (px + im.w <= 0 || py + im.h <= 0 || px >= 320 || py >= 240) continue;
        /* The OT is LIFO: an E1h in its own fragment would be sent after the sprite.  Put the page command in
         * front of the sprite's own 64h words, exactly like the stage block fragments do. */
        uint32_t *p = chainPrim(5, 32);
        if (!p) continue;
        p[0] = texpage(pi);
        p[1] = 0x64808080u;
        p[2] = xy(px, py);
        p[3] = (paletteAddr(im.palSlot) << 16) | ((uint32_t)im.x & 0xff) | (((uint32_t)im.y & 0xff) << 8);
        p[4] = ((uint32_t)im.h << 16) | im.w;
        g_srBacPrims = g_srBacPrims + 1;
        g_srBacWords = g_srBacWords + 5;
    }
}

}  // namespace sr
