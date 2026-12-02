/*
 * Zero-VRAM GP0(60h) debug overlay (plan D19; exact RSDKv5 / Sonic R design).
 *
 * Top-right black box (right edge x=304, top y=30 — right below Sonic Rush's top-right Score HUD,
 * inside TV overscan, zero overlap with Rings/Timer/Score/Tension/Sonic). Four white 5x7 lines:
 *
 *   FPS 60/60
 *   RAM 1580/2048K
 *   VRAM 896/1024K
 *   SPU    0/508K
 *
 * - FPS turns yellow while below target (60 NTSC / 50 PAL).
 * - L2 + R2 toggles visibility on rising edge (shown from boot in DEBUG_OVERLAY=1 builds).
 * - Uses GP0(60h) opaque monochrome rectangles ONLY (0 VRAM, no texpage/CLUT/E1-E6 side effects).
 * - Double-buffered 12-word fragments in .bss, rebuilt once per second, chained after chainSubmit().
 * - Emits a 1 Hz [PERF] TTY line via chunked syscall_write(1, ...) even while hidden.
 */
#include "debug_overlay.h"

#if SR_DEBUG_OVERLAY

#include <stddef.h>
#include <stdint.h>

#include <common/hardware/dma.h>
#include <common/syscalls/syscalls.h>
#include <psyqo/gpu.hh>
#include <psyqo/hardware/gpu.hh>
#include <psyqo/kernel.hh>

#include "fiber.hh"
#include "memplan.h"
#include "platform/arena.hh"
#include "platform/perf.hh"
#include "srush.hh"

/* Linker symbols from nugget ps-exe.ld + ps1/overlay.ld + ps1/heapcap.ld */
extern "C" {
extern char __ftext_start, __text_end, __fdata_start, __data_end, __bss_start, __bss_end, __heap_start, __stack_start;

/* Live psyqo heap tracking via -Wl,--wrap=libc_malloc,--wrap=libc_free,--wrap=libc_realloc (DEBUG_OVERLAY=1 only).
 * nugget alloc.c stores allocated_block.size (header included) at ((const uint32_t *)ptr)[-1]. */
void *__real_libc_malloc(size_t size);
void __real_libc_free(void *ptr);
void *__real_libc_realloc(void *ptr, size_t size);

volatile uint32_t g_srDbgHeapLive = 0, g_srDbgHeapPeak = 0;
}

namespace {
inline uint32_t blockBytes(void *p) { return ((const uint32_t *)p)[-1]; }
inline void heapAdd(uint32_t bytes) {
    const uint32_t live = g_srDbgHeapLive + bytes;
    g_srDbgHeapLive = live;
    if (live > g_srDbgHeapPeak) g_srDbgHeapPeak = live;
}
}  // namespace

extern "C" {
void *__wrap_libc_malloc(size_t size) {
    void *p = __real_libc_malloc(size);
    if (p) heapAdd(blockBytes(p));
    return p;
}
void __wrap_libc_free(void *ptr) {
    if (ptr) {
        const uint32_t b = blockBytes(ptr);
        g_srDbgHeapLive = (g_srDbgHeapLive >= b) ? (g_srDbgHeapLive - b) : 0u;
    }
    __real_libc_free(ptr);
}
void *__wrap_libc_realloc(void *ptr, size_t size) {
    const uint32_t old = ptr ? blockBytes(ptr) : 0u;
    void *p = __real_libc_realloc(ptr, size);
    if (p) {
        g_srDbgHeapLive = (g_srDbgHeapLive >= old) ? (g_srDbgHeapLive - old) : 0u;
        heapAdd(blockBytes(p));
    } else if (ptr && !size) {
        g_srDbgHeapLive = (g_srDbgHeapLive >= old) ? (g_srDbgHeapLive - old) : 0u;
    }
    return p;
}

volatile uint32_t g_srDbgVisible = 1;  /* shown at boot; L2 + R2 toggles */
volatile uint32_t g_srDbgLog = 1;      /* 1 Hz [PERF] TTY line */
volatile uint32_t g_srDbgSeconds = 0, g_srDbgFps = 0, g_srDbgTarget = 60, g_srDbgLogic = 0;
volatile uint32_t g_srDbgRamUsed = 0, g_srDbgRamPeak = 0;
volatile uint32_t g_srDbgVram = 0, g_srDbgVramScene = 0;
volatile uint32_t g_srDbgSpu = 0, g_srDbgSpuBank = 0, g_srDbgReverb = 0;
volatile uint32_t g_srDbgPrims = 0, g_srDbgBadPrims = 0;
volatile uint32_t g_srDbgHbl = 0, g_srDbgHblMax = 0, g_srDbgHblMeasure = 0, g_srDbgHblRebuild = 0, g_srDbgHblLog = 0;
}

namespace {

#include "debug_overlay_font.inc"

constexpr bool fontMatches() {
    for (int g = 0; g < kDbgGlyphCount; ++g) {
        uint8_t px[7] = {};
        for (int r = kDbgGlyphStart[g]; r < kDbgGlyphStart[g + 1]; ++r) {
            const uint16_t v = kDbgGlyphRects[r];
            const int x = v & 7, y = (v >> 3) & 7, w = ((v >> 6) & 7) + 1, h = ((v >> 9) & 7) + 1;
            if (x + w > 5 || y + h > 7) return false;
            for (int yy = y; yy < y + h; ++yy)
                for (int xx = x; xx < x + w; ++xx)
                    px[yy] = ((v >> 12) & 1) ? (uint8_t)(px[yy] & ~(0x10 >> xx)) : (uint8_t)(px[yy] | (0x10 >> xx));
        }
        for (int r = 0; r < 7; ++r)
            if (px[r] != kDbgGlyphBits[g][r]) return false;
    }
    return true;
}
static_assert(fontMatches(), "debug_overlay_font.inc mismatch");

constexpr int glyphOf(char c) {
    for (int g = 0; g < kDbgGlyphCount; ++g)
        if (kDbgGlyphChars[g] == c) return g;
    return kDbgGlyphCount - 1;
}
struct GlyphIndex {
    uint8_t of[96];
};
constexpr GlyphIndex makeGlyphIndex() {
    GlyphIndex t{};
    for (int c = 0; c < 96; ++c) t.of[c] = (uint8_t)glyphOf((char)(32 + c));
    return t;
}
constexpr GlyphIndex kGlyphIndex = makeGlyphIndex();

struct GlyphWords {
    uint32_t of[sizeof(kDbgGlyphRects) / sizeof(kDbgGlyphRects[0])];
};
constexpr GlyphWords makeGlyphWords() {
    GlyphWords t{};
    for (unsigned r = 0; r < sizeof(t.of) / sizeof(t.of[0]); ++r) {
        const uint32_t v = kDbgGlyphRects[r];
        t.of[r] = (v & 7u) | (((v >> 3) & 7u) << 16) | ((((v >> 6) & 7u) + 1u) << 3) |
                  ((((v >> 9) & 7u) + 1u) << 19) | (((v >> 12) & 1u) << 31);
    }
    return t;
}
constexpr GlyphWords kGlyphWords = makeGlyphWords();

constexpr int rectsOf(char c) { return kDbgGlyphStart[glyphOf(c) + 1] - kDbgGlyphStart[glyphOf(c)]; }
constexpr int rectsOf(const char *s) {
    int n = 0;
    while (*s) n += rectsOf(*s++);
    return n;
}
constexpr int digitsOf(uint32_t v) {
    int d = 1;
    while (v >= 10) v /= 10, ++d;
    return d;
}
constexpr int rectsOfNum(uint32_t v) {
    int n = 0;
    do n += rectsOf((char)('0' + v % 10));
    while (v /= 10);
    return n;
}
constexpr int maxDigitRects() {
    int m = 0;
    for (char c = '0'; c <= '9'; ++c) m = rectsOf(c) > m ? rectsOf(c) : m;
    return m;
}

/* Layout: exact Mania / Sonic R 5x7 glyphs in 6x8 cells, 2 px margin.
 * Placed at right=304, top=30 (just under Sonic Rush's top-right Score digits, inside overscan). */
constexpr int CELL = 6, PITCH = 8, MARGIN = 2, RIGHT = 304, TOP = 30;
constexpr uint32_t BOX_BGR = 0x000000u, TEXT_BGR = 0xF0F0F0u, SLOW_BGR = 0x00F0F0u;
constexpr int FPS_W = 2;
constexpr uint32_t RAM_KB = 2048;
constexpr int RAM_W = digitsOf(RAM_KB);
constexpr uint32_t VRAM_KB = 1024;
constexpr int VRAM_W = digitsOf(VRAM_KB);
constexpr uint32_t SPU_SAMPLE_START = 0x1000u, SPU_SAMPLE_END = 0x7FFE0u;
constexpr uint32_t SPU_AVAIL = SPU_SAMPLE_END - SPU_SAMPLE_START;
constexpr uint32_t SPU_RESERVED = 512u * 1024u - SPU_AVAIL; /* 4,128 B */
constexpr uint32_t SPU_KB = (SPU_AVAIL + 512u) / 1024u;     /* 508 */
constexpr int SPU_W = digitsOf(SPU_KB);

constexpr int LINES = 4;
constexpr int LINE_CHARS[LINES] = {
    4 + FPS_W + 1 + 2,                      /* "FPS 60/60" */
    4 + RAM_W + 1 + digitsOf(RAM_KB) + 1,   /* "RAM 1580/2048K" */
    5 + VRAM_W + 1 + digitsOf(VRAM_KB) + 1, /* "VRAM  896/1024K" */
    4 + SPU_W + 1 + digitsOf(SPU_KB) + 1,   /* "SPU    0/508K" */
};
constexpr int maxChars() {
    int m = 0;
    for (int l = 0; l < LINES; ++l) m = LINE_CHARS[l] > m ? LINE_CHARS[l] : m;
    return m;
}
constexpr int BOX_W = maxChars() * CELL - 1 + 2 * MARGIN;
constexpr int BOX_H = LINES * PITCH - 1 + 2 * MARGIN;
constexpr int BOX_X = RIGHT - BOX_W;
constexpr int BOX_Y = TOP;

constexpr int MAX_RECTS = 1 + rectsOf("FPS /") + FPS_W * maxDigitRects() +
                          (rectsOf("60") > rectsOf("50") ? rectsOf("60") : rectsOf("50")) + rectsOf("RAM /K") +
                          RAM_W * maxDigitRects() + rectsOfNum(RAM_KB) + rectsOf("VRAM /K") +
                          VRAM_W * maxDigitRects() + rectsOfNum(VRAM_KB) + rectsOf("SPU /K") +
                          SPU_W * maxDigitRects() + rectsOfNum(SPU_KB);
constexpr int PER_FRAG = 4; /* 12 words <= 14 (PCSX-Redux DMA order limit) */
constexpr int FRAGS = (MAX_RECTS + PER_FRAG - 1) / PER_FRAG;

struct Frag {
    uintptr_t head;
    uint32_t w[3 * PER_FRAG];
    uint32_t words;
    size_t getActualFragmentSize() const { return words; }
};
Frag s_list[2][FRAGS];

}  // namespace

extern "C" const uint16_t g_srDbgBox[4] = {BOX_X, BOX_Y, BOX_W, BOX_H};

namespace {

int s_lastFrag[2] = {-1, -1};
bool s_dirty[2] = {true, true};
char s_text[LINES][maxChars() + 1];
bool s_started = false;

constexpr int LOG_CHUNK = 96;
char s_log[384];
int s_logLen = 0, s_logPos = 0, s_logStep = 0;
uint32_t s_lastVbl = 0, s_winVbl = 0xFFFFFFFFu, s_winFrames = 0, s_winTicks = 0;

/* VRAM occupancy bitmap: 32-halfword x 1-row cells (64 B each), 32 bits per row x 512 rows = 2 KiB.
 * Resident cells: two 320x240 15bpp framebuffers at (0,0) and (0,256) -> cells 0..9 (0x3FF). */
constexpr int VRAM_ROWS = 512, CELL_HW = 32, CELL_BYTES = CELL_HW * 2;
uint32_t s_vramScene[VRAM_ROWS];
bool s_vramDirty = true;

constexpr uint32_t residentRow(int y) { return (y < 240 || (y >= 256 && y < 496)) ? 0x3FFu : 0u; }
constexpr uint32_t VRAM_FB = 2u * 320u * 240u * 2u;

inline uint32_t bits(uint32_t v) {
    v = v - ((v >> 1) & 0x55555555u);
    v = (v & 0x33333333u) + ((v >> 2) & 0x33333333u);
    v = (v + (v >> 4)) & 0x0F0F0F0Fu;
    return (v * 0x01010101u) >> 24;
}

constexpr uint32_t kb(uint32_t bytes) { return (bytes + 512u) >> 10; }
constexpr uint32_t pct(uint32_t part, uint32_t whole) { return whole ? (part / 64u) * 100u / (whole / 64u) : 0u; }

char *putStr(char *p, const char *s) {
    while (*s) *p++ = *s++;
    return p;
}

char *putNum(char *p, uint32_t v, int width) {
    uint32_t lim = 1;
    for (int i = 0; i < width; ++i) lim *= 10;
    if (v >= lim) v = lim - 1;
    char d[10];
    int n = 0;
    do d[n++] = (char)('0' + v % 10);
    while ((v /= 10) && n < 10);
    for (int i = n; i < width; ++i) *p++ = ' ';
    while (n) *p++ = d[--n];
    return p;
}

/* Exact main RAM in use: 2048 KiB minus (free heap + unused PackArena + unused PoolArena + unused OverlaySlot). */
uint32_t ramUsed() {
    const uint32_t start = ((uint32_t)(uintptr_t)&__heap_start + 7u) & ~7u;
    const uint32_t end = (uint32_t)(uintptr_t)&__stack_start;
    const uint32_t heapSpan = (end > start + 8u) ? ((end - start - 8u + 7u) & ~7u) : 0u;
    const uint32_t live = g_srDbgHeapLive;
    const uint32_t heapFree = heapSpan > live ? heapSpan - live : 0u;

    const uint32_t packUsed = g_srArena[sr::kArPack][sr::kAsUsed];
    const uint32_t poolUsed = g_srArena[sr::kArPool][sr::kAsUsed];
    const uint32_t ovlUsed = g_srArena[sr::kArOverlay][sr::kAsUsed];
    const uint32_t packFree = SR_ARENA_PACK_BYTES > packUsed ? SR_ARENA_PACK_BYTES - packUsed : 0u;
    const uint32_t poolFree = SR_ARENA_POOL_BYTES > poolUsed ? SR_ARENA_POOL_BYTES - poolUsed : 0u;
    const uint32_t ovlFree = SR_ARENA_OVERLAY_BYTES > ovlUsed ? SR_ARENA_OVERLAY_BYTES - ovlUsed : 0u;

    const uint32_t totalFree = heapFree + packFree + poolFree + ovlFree;
    const uint32_t totalRam = RAM_KB * 1024u;
    return totalRam > totalFree ? totalRam - totalFree : 0u;
}

uint32_t vramUsed() {
    if (s_vramDirty) {
        s_vramDirty = false;
        uint32_t scene = 0;
        for (int y = 0; y < VRAM_ROWS; ++y) {
            scene += bits(s_vramScene[y] & ~residentRow(y));
        }
        g_srDbgVramScene = scene * CELL_BYTES;
    }
    return VRAM_FB + g_srDbgVramScene;
}

uint32_t spuUsed() {
    const uint16_t cnt = *(volatile uint16_t *)0xBF801DAAu;
    const uint16_t base = *(volatile uint16_t *)0xBF801DA2u;
    const uint32_t work = (cnt & 0x80u) ? (0x80000u - (uint32_t)base * 8u) : 0u;
    g_srDbgReverb = work;
    const uint32_t extra = work > (512u * 1024u - SPU_SAMPLE_END) ? (work - (512u * 1024u - SPU_SAMPLE_END)) : 0u;
    return g_srDbgSpuBank + extra;
}

void format() {
    char *p = putStr(s_text[0], "FPS ");
    p = putNum(p, g_srDbgFps, FPS_W);
    *p++ = '/';
    p = putNum(p, g_srDbgTarget, digitsOf(g_srDbgTarget));
    *p = 0;

    p = putStr(s_text[1], "RAM ");
    p = putNum(p, kb(g_srDbgRamUsed), RAM_W);
    *p++ = '/';
    p = putNum(p, RAM_KB, digitsOf(RAM_KB));
    p = putStr(p, "K");
    *p = 0;

    p = putStr(s_text[2], "VRAM ");
    p = putNum(p, kb(g_srDbgVram), VRAM_W);
    *p++ = '/';
    p = putNum(p, VRAM_KB, digitsOf(VRAM_KB));
    p = putStr(p, "K");
    *p = 0;

    p = putStr(s_text[3], "SPU ");
    p = putNum(p, kb(g_srDbgSpu), SPU_W);
    *p++ = '/';
    p = putNum(p, SPU_KB, digitsOf(SPU_KB));
    p = putStr(p, "K");
    *p = 0;
}

__attribute__((optimize("O2"))) void rebuild(unsigned parity) {
    Frag *f = s_list[parity];
    int k = PER_FRAG, fi = -1, n = 0;
    auto put = [&](uint32_t cmd, uint32_t xy, uint32_t wh) {
        if (k == PER_FRAG) {
            if (fi >= 0) f[fi].head = ((uint32_t)(3 * PER_FRAG) << 24) | ((uintptr_t)&f[fi + 1].head & 0xFFFFFFu);
            ++fi;
            k = 0;
        }
        uint32_t *w = &f[fi].w[3 * k];
        w[0] = cmd;
        w[1] = xy;
        w[2] = wh;
        ++k;
        ++n;
    };
    const uint32_t box = 0x60000000u | BOX_BGR;
    put(box, ((uint32_t)BOX_Y << 16) | (uint32_t)BOX_X, ((uint32_t)BOX_H << 16) | (uint32_t)BOX_W);
    for (int l = 0; l < LINES; ++l) {
        const uint32_t text = 0x60000000u | (l == 0 && g_srDbgFps < g_srDbgTarget ? SLOW_BGR : TEXT_BGR);
        uint32_t xy = ((uint32_t)(BOX_Y + MARGIN + l * PITCH) << 16) | (uint32_t)(BOX_X + MARGIN);
        for (const char *c = s_text[l]; *c; ++c, xy += CELL) {
            const unsigned i = (unsigned)(uint8_t)*c - 32u;
            const int g = i < 96u ? kGlyphIndex.of[i] : kDbgGlyphCount - 1;
            for (int r = kDbgGlyphStart[g]; r < kDbgGlyphStart[g + 1]; ++r) {
                const uint32_t v = kGlyphWords.of[r];
                put((v >> 31) ? box : text, xy + (v & 0x70007u), (v >> 3) & 0x70007u);
            }
        }
    }
    for (int j = 0; j < fi; ++j) f[j].words = 3 * PER_FRAG;
    f[fi].words = (uint32_t)(3 * k);
    f[fi].head = ((uint32_t)(3 * k) << 24) | 0xFFFFFFu;
    s_lastFrag[parity] = fi;
    g_srDbgPrims = (uint32_t)n;
    uint32_t bad = 0;
    for (int j = 0; j <= fi; ++j)
        for (uint32_t r = 0; r < f[j].words / 3u; ++r) bad += (f[j].w[3 * r] >> 24) != 0x60u;
    g_srDbgBadPrims = bad;
}

char *logPut(char *p, const char *f, const uint32_t *v) {
    char *end = s_log + sizeof(s_log) - 1;
    while (*f && p < end) {
        if (f[0] != '%' || (f[1] != 'u' && f[1] != 'k')) {
            *p++ = *f++;
            continue;
        }
        uint32_t x = f[1] == 'k' ? kb(*v++) : *v++;
        char d[10];
        int n = 0;
        do d[n++] = (char)('0' + x % 10);
        while ((x /= 10) && n < 10);
        while (n && p < end) *p++ = d[--n];
        f += 2;
    }
    return p;
}

void logStart() {
    const uint32_t ram = g_srDbgRamUsed;
    const uint32_t v[] = {
        g_srDbgSeconds,
        g_srDbgFps,
        g_srDbgTarget,
        g_srDbgLogic,
        ram,
        RAM_KB,
        pct(ram, RAM_KB * 1024u),
        g_srDbgRamPeak,
        (uint32_t)(uintptr_t)&__ftext_start - 0x80000000u,
        (uint32_t)(&__text_end - &__ftext_start),
        (uint32_t)(&__data_end - &__fdata_start),
        (uint32_t)(&__bss_end - &__bss_start),
        g_srDbgHeapLive,
        g_srDbgHeapPeak,
        g_srArena[sr::kArPack][sr::kAsUsed],
        g_srArena[sr::kArPool][sr::kAsUsed],
        g_srArena[sr::kArOverlay][sr::kAsUsed],
        g_srPerf[sr::kPfStackFree],
    };
    s_logLen = (int)(logPut(s_log,
                            "[PERF] t=%u fps=%u/%u logic=%u ram=%k/%uK %u% peak=%k kern=%k text=%k data=%k bss=%k "
                            "heap=%k hpeak=%k pack=%k pool=%k ovl=%k stackfree=%uB",
                            v) -
                     s_log);
}

void logRest() {
    const uint32_t v[] = {
        g_srDbgVram,
        VRAM_KB,
        pct(g_srDbgVram, VRAM_KB * 1024u),
        VRAM_FB,
        g_srDbgVramScene,
        g_srDbgSpu,
        SPU_KB,
        pct(g_srDbgSpu, SPU_AVAIL),
        SPU_RESERVED,
        g_srDbgReverb,
        g_srDbgPrims,
        MAX_RECTS,
        (uint32_t)sizeof(s_list),
        g_srDbgHblMeasure,
        g_srDbgHblRebuild,
        g_srDbgHblLog,
        g_srDbgHblMax,
    };
    s_logLen = (int)(logPut(s_log + s_logLen,
                            " vram=%k/%uK %u% fb=%k scene=%k spu=%k/%uK %u% spures=%uB reverb=%u "
                            "overlay_vram=0 overlay_prims=%u/%u overlay_buf=%uB overlay_lines=%u/%u/%u/%u\n",
                            v) -
                     s_log);
    s_logPos = 0;
}

}  // namespace

extern "C" void sr_dbgVramMark(int x, int y, int w, int h) {
    if (w <= 0 || h <= 0 || x < 0 || y < 0 || x >= 1024 || y >= VRAM_ROWS) return;
    if (x + w > 1024) w = 1024 - x;
    if (y + h > VRAM_ROWS) h = VRAM_ROWS - y;
    const int c0 = x / CELL_HW, c1 = (x + w - 1) / CELL_HW;
    const uint32_t cells = (c1 == 31 ? 0xFFFFFFFFu : ((2u << c1) - 1u)) & ~((1u << c0) - 1u);
    for (int r = y; r < y + h; ++r) s_vramScene[r] |= cells;
    s_vramDirty = true;
}

extern "C" void sr_dbgVramReset(void) {
    __builtin_memset(s_vramScene, 0, sizeof(s_vramScene));
    s_vramDirty = true;
}

extern "C" void sr_dbgSpuSet(uint32_t bytes) { g_srDbgSpuBank = bytes; }

namespace sr {

void debugOverlayToggle() { g_srDbgVisible = g_srDbgVisible ? 0u : 1u; }

void debugOverlayFrame(psyqo::GPU &gpu, unsigned parity) {
    const uint16_t t0 = lines();
    const uint32_t vbl = gpu.getFrameCount();
    const uint32_t rate = gpu.getRefreshRate();
    bool measured = false, rebuilt = false;

    if (!s_started) {
        s_started = true;
        g_srDbgTarget = rate;
        g_srDbgFps = rate;
        g_srDbgRamUsed = ramUsed();
        g_srDbgVram = vramUsed();
        g_srDbgSpu = spuUsed();
        format();
    }

    const uint32_t ram = ramUsed();
    if (ram > g_srDbgRamPeak) g_srDbgRamPeak = ram;

    const bool stall = (vbl - s_lastVbl) > rate;
    s_lastVbl = vbl;
    if (s_winVbl == 0xFFFFFFFFu || stall) {
        s_winVbl = vbl;
        s_winFrames = 0;
        s_winTicks = g_srLogicTicks;
    } else {
        ++s_winFrames;
    }

    if (vbl - s_winVbl >= rate) {
        const uint32_t dt = vbl - s_winVbl;
        g_srDbgFps = (s_winFrames * rate + dt / 2u) / dt;
        g_srDbgLogic = ((g_srLogicTicks - s_winTicks) * rate + dt / 2u) / dt;
        g_srDbgTarget = rate;
        g_srDbgRamUsed = ram;
        g_srDbgVram = vramUsed();
        g_srDbgSpu = spuUsed();
        g_srDbgSeconds = g_srDbgSeconds + 1u;
        format();
        s_dirty[0] = s_dirty[1] = true;
        measured = true;
        s_logStep = g_srDbgLog ? 1 : 0;
        s_winVbl = vbl;
        s_winFrames = 0;
        s_winTicks = g_srLogicTicks;
    }

    if (g_srDbgVisible) {
        if (s_dirty[parity] && (!measured || s_lastFrag[parity] < 0)) {
            rebuild(parity);
            s_dirty[parity] = false;
            rebuilt = true;
        }
        if (s_lastFrag[parity] >= 0) {
            while ((DMA_CTRL[DMA_GPU].CHCR & 0x01000000u) != 0) {}
            while ((psyqo::Hardware::GPU::Ctrl & 0x10000000u) == 0) {}
            psyqo::Hardware::GPU::Ctrl = 0x04000002;
            DMA_CTRL[DMA_GPU].MADR = (uintptr_t)&s_list[parity][0].head & 0xFFFFFFu;
            psyqo::Kernel::dmaReleaseBarrier();
            DMA_CTRL[DMA_GPU].CHCR = 0x01000401;
            while ((DMA_CTRL[DMA_GPU].CHCR & 0x01000000u) != 0) {}
            while ((psyqo::Hardware::GPU::Ctrl & (1u << 26)) == 0) {}
        }
    }

    bool logged = false;
    if (!measured && !rebuilt && s_logStep) {
        if (s_logStep == 1) {
            logStart();
            s_logStep = 2;
        } else if (s_logStep == 2) {
            logRest();
            s_logStep = 3;
        } else {
            const int n = (s_logLen - s_logPos < LOG_CHUNK) ? (s_logLen - s_logPos) : LOG_CHUNK;
            syscall_write(1, s_log + s_logPos, n);
            s_logPos += n;
            if (s_logPos >= s_logLen) s_logStep = 0;
        }
        logged = true;
    }

    const uint32_t hbl = (uint16_t)(lines() - t0);
    g_srDbgHbl = hbl;
    if (hbl > g_srDbgHblMax) g_srDbgHblMax = hbl;
    if (measured) g_srDbgHblMeasure = hbl;
    if (rebuilt) g_srDbgHblRebuild = hbl;
    if (logged && hbl > g_srDbgHblLog) g_srDbgHblLog = hbl;
}

}  // namespace sr

#endif
