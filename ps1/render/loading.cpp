/* P16b: see loading.hh. */
#include "render/loading.hh"

#include <stdint.h>

#include <common/hardware/dma.h>
#include <psyqo/gpu.hh>
#include <psyqo/hardware/gpu.hh>

#include "srbuild.h"

#include "audio/spu.hh"
#include "gpu_chain.hh"

#if SR_AUDIO
extern psyqo::GPU *g_ps1GPU;

namespace sr {

namespace {

constexpr unsigned kW = 64, kH = 48, kX = 320 - 8 - kW, kY = 240 - 8 - kH;
constexpr unsigned kFrames = 12, kFrameBytes = kW / 2 * kH, kFrameVblanks = 7; /* the GIF's 1.43 s in 84 vblanks */
constexpr unsigned kRowsAtOnce = 16, kChunk = kW / 2 * kRowsAtOnce;            /* 512 B on the stack */
static_assert(kFrames * kFrameBytes + 64 == PS1_SPU_ICON_BYTES);
/* in the hidden buffer: frame k at (16 k, 0), the two palettes at (0, 48) and (16, 48), the clean corner at (192, 0) */
constexpr unsigned kCleanX = kFrames * 16;

bool s_on, s_timing, s_shown;
uint8_t s_frame, s_showAt = kLoadingShowAt;
uint32_t s_since;
uint32_t s_cover;        /* loadingCover: 0 = none, else GP0 02h and the colour */
bool s_coverNew, s_covered;

inline uint32_t stat() { return psyqo::Hardware::GPU::Ctrl; }
inline void gp0(uint32_t w) { psyqo::Hardware::GPU::Data = w; }
/* idle, and ready for a command: every packet below fits the 16-word FIFO */
inline void ready() {
    while ((stat() & 0x14000000u) != 0x14000000u) {
    }
}
inline uint32_t at(unsigned x, unsigned y) { return y << 16 | x; }

/* psyqo's flip: parity 1 shows y 0 and draws at 256, parity 0 the other way round */
inline unsigned hiddenY() { return g_ps1GPU->getParity() ? 256 : 0; }

void copy(uint32_t from, uint32_t to, unsigned w, unsigned h) {
    ready();
    gp0(0x80000000u);
    gp0(from);
    gp0(to);
    gp0(at(w, h));
}

void upload(const uint32_t *src, uint32_t to, unsigned w, unsigned h) {
    ready();
    gp0(0xa0000000u);
    gp0(to);
    gp0(at(w, h));
    for (unsigned n = w * h / 2; n; n--) {
        while (!(stat() & 0x10000000u)) {
        }
        gp0(*src++);
    }
}

void bring(unsigned hy) {
    alignas(4) uint32_t buf[kChunk / 4];
    for (unsigned k = 0; k < kFrames; k++)
        for (unsigned part = 0; part < kH / kRowsAtOnce; part++) {
            PS1SpuRead(PS1_SPU_ICON_BASE + k * kFrameBytes + part * kChunk, buf, kChunk);
            upload(buf, at(k * 16, hy + part * kRowsAtOnce), 16, kRowsAtOnce);
        }
    PS1SpuRead(PS1_SPU_ICON_BASE + kFrames * kFrameBytes, buf, 64);
    upload(buf, at(0, hy + kH), 32, 1);
    copy(at(kX, (hy ^ 256) + kY), at(kCleanX, hy), kW, kH);
}

}  // namespace

void loadingEnable(bool on) { s_on = on; }

void loadingScene() { s_showAt = kLoadingSceneAt; }

void loadingTick() {
    if (!s_on) return;
    const uint32_t now = *const_cast<const volatile uint32_t *>(&psyqoFrameCounter);
    if (!s_timing) {
        s_timing = true;
        s_since = now;
        return;
    }
    const uint32_t waited = now - s_since;
    if (s_cover && !s_covered && waited >= 2 && !chainBusy()) {
        ready();
        gp0(s_cover);
        gp0(at(0, hiddenY() ^ 256));
        gp0(at(320, 240));
        s_covered = true;
    }
    if (waited < s_showAt) return;
    const uint8_t k = (uint8_t)((waited - s_showAt) / kFrameVblanks % kFrames);
    if (s_shown && k == s_frame) return;
    if (chainBusy() || (DMA_CTRL[DMA_SPU].CHCR & 0x01000000u)) return; /* the last frame is still being drawn */
    const unsigned hy = hiddenY();
    if (!s_shown) {
        bring(hy);
        s_shown = true;
    }
    s_frame = k;
    /* the picture has transparent parts: over the clean corner each time */
    copy(at(kCleanX, hy), at(kX, hy + kY), kW, kH);
    /* the drawing area and offset are the hidden buffer's already; the draw mode is put back as it was, and the
     * texture window is the game's own "none" (nothing here sets one) */
    ready();
    const uint32_t mode = stat() & 0x7ffu;
    gp0(0x01000000u); /* the texture cache: these texels are new */
    gp0(0xe1000400u | (hy ? 0x10u : 0u) | (k / 4u));
    for (unsigned half = 0; half < 2; half++) {
        gp0(0x65808080u); /* textured rectangle, texture colours as they are */
        gp0(at(kX + half * 32, kY));
        gp0(((hy + kH) << 6 | half) << 16 | ((k & 3u) * 64 + half * 32));
        gp0(at(32, kH));
    }
    copy(at(kX, hy + kY), at(kX, (hy ^ 256) + kY), kW, kH);
    ready();
    gp0(0xe1000000u | mode);
}

void loadingCover(uint32_t bgr) {
    s_cover = 0x02000000u | bgr;
    s_coverNew = true;
}

void loadingForget() {
    s_timing = s_shown = s_covered = false;
}

void loadingEnd() {
    s_timing = false;
    s_showAt = kLoadingShowAt;
    if (!s_coverNew) s_cover = 0;
    s_coverNew = false;
    if (!s_shown && !s_covered) return;
    chainWait();
    const unsigned hy = hiddenY();
    if (s_shown) copy(at(kCleanX, hy), at(kX, (hy ^ 256) + kY), kW, kH);
    /* the next flip shows the hidden buffer once before this frame's own list replaces it */
    copy(at(0, hy ^ 256), at(0, hy), 320, 240);
    ready();
    s_shown = s_covered = false;
}

}  // namespace sr

#else /* the early bench kinds have no SPU code: no picture */
namespace sr {
void loadingEnable(bool) {}
void loadingScene() {}
void loadingCover(uint32_t) {}
void loadingTick() {}
void loadingEnd() {}
void loadingForget() {}
}  // namespace sr
#endif
