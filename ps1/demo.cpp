/*
 * P03 WP5: what every later phase's frame is made of, in its smallest form.
 *
 *   - one frame per vertical blank: psyqo flips and waits (no frame skip, no 30 Hz pacing);
 *   - a GTE-projected octahedral "emerald" (RTPS/RTPT, NCLIP, AVSZ3) through the 1,024-bucket polled DMA2 chain;
 *   - a SPRT_16 checkerboard from one 16x16 4bpp texel page and one CLUT (no per-cell upload);
 *   - the boot-test cells (green pass, red fail, grey pending), the build stamp, the pad word and the PERF counters;
 *   - the cooperative fiber ticks once per frame (sr::fiberResume), so WP1 is exercised by every run.
 */
#include "demo.hh"

#include <psyqo/fixed-point.hh>
#include <psyqo/gpu.hh>
#include <psyqo/gte-kernels.hh>
#include <psyqo/gte-registers.hh>
#include <psyqo/hardware/gpu.hh>
#include <psyqo/soft-math.hh>

#include "debug_overlay.h"
#include "fiber.hh"
#include "gpu_chain.hh"
#include <psyqo/xprintf.h>
#include "platform/perf.hh"
#include "render/bench.hh"
#include "render/loading.hh"
#include "render/modelbench.hh"
#include "render/stage.hh"
#if SR_CORE
#include "game/core.hh"
#endif

using namespace psyqo::trig_literals;

namespace {

constexpr int kTexX = 640, kTexY = 0;  /* 4bpp 16x16 page */
constexpr int kClutX = 640, kClutY = 16;
constexpr uint32_t kClutId = (kClutY << 6) | (kClutX >> 4);

struct Face {
    uint8_t v[3];
    psyqo::Color color;
};

constexpr psyqo::Vec3 kOcta[6] = {
    {.x = 0.0, .y = 0.09, .z = 0.0},   {.x = 0.0, .y = -0.09, .z = 0.0},
    {.x = 0.09, .y = 0.0, .z = 0.0},   {.x = -0.09, .y = 0.0, .z = 0.0},
    {.x = 0.0, .y = 0.0, .z = 0.09},   {.x = 0.0, .y = 0.0, .z = -0.09},
};

/* outward winding, so NCLIP keeps the faces turned to the camera */
constexpr Face kFaces[8] = {
    {{0, 4, 2}, {80, 255, 120}}, {{0, 2, 5}, {40, 220, 90}}, {{0, 5, 3}, {60, 240, 110}}, {{0, 3, 4}, {30, 200, 80}},
    {{1, 2, 4}, {20, 180, 70}},  {{1, 5, 2}, {60, 230, 100}}, {{1, 4, 3}, {40, 210, 90}}, {{1, 3, 5}, {20, 170, 60}},
};

/* this frame's draw buffer y (0 / 256): CUTSCENE.OVL's held-frame copy (GP0 80h takes absolute coordinates) */
extern "C" int g_srFbY;
int g_srFbY = 0;

static inline void gteGap() { asm volatile("nop\nnop\nnop" ::: "memory"); }

inline uint32_t word(int x, int y) { return ((uint32_t)(y & 0xffff) << 16) | (uint32_t)(x & 0xffff); }

/* GP0 02h does NOT apply the drawing offset: the fill must name the back buffer's y itself (psyqo's getClear does
 * the same). Drawing into the buffer that the flip after this frame displays: parity 0 -> y 0, parity 1 -> y 256. */
void fill(int z, int y, uint8_t r, uint8_t g, uint8_t b) {
    if (uint32_t *w = sr::chainPrim(3, z)) {
        w[0] = 0x02000000u | ((uint32_t)r << 0) | ((uint32_t)g << 8) | ((uint32_t)b << 16);
        w[1] = (uint32_t)(y & 0xffff) << 16;
        w[2] = (240u << 16) | 320u;
    }
}

void rect(int z, int x, int y, int w, int h, uint8_t r, uint8_t g, uint8_t b) {
    if (uint32_t *p = sr::chainPrim(3, z)) {
        p[0] = 0x60000000u | ((uint32_t)b << 16) | ((uint32_t)g << 8) | r;
        p[1] = word(x, y);
        p[2] = ((uint32_t)(h & 0x1ff) << 16) | (uint32_t)(w & 0x3ff);
    }
}

void sprite16(int z, int x, int y, uint8_t r, uint8_t g, uint8_t b) {
    if (uint32_t *p = sr::chainPrim(3, z)) {
        p[0] = 0x7c000000u | ((uint32_t)b << 16) | ((uint32_t)g << 8) | r;
        p[1] = word(x, y);
        p[2] = (kClutId << 16); /* u = v = 0 */
    }
}

void emerald(psyqo::Trig<> &trig, psyqo::Angle rot) {
    psyqo::GTE::clear<psyqo::GTE::Register::TRX, psyqo::GTE::Unsafe>();
    psyqo::GTE::clear<psyqo::GTE::Register::TRY, psyqo::GTE::Unsafe>();
    psyqo::GTE::write<psyqo::GTE::Register::TRZ, psyqo::GTE::Unsafe>(512);
    auto mx = psyqo::SoftMath::generateRotationMatrix33(rot, psyqo::SoftMath::Axis::X, trig);
    auto my = psyqo::SoftMath::generateRotationMatrix33(rot, psyqo::SoftMath::Axis::Y, trig);
    psyqo::SoftMath::multiplyMatrix33(mx, my, &mx);
    psyqo::GTE::writeUnsafe<psyqo::GTE::PseudoRegister::Rotation>(mx);

    for (const Face &face : kFaces) {
        psyqo::GTE::writeUnsafe<psyqo::GTE::PseudoRegister::V0>(kOcta[face.v[0]]);
        psyqo::GTE::writeUnsafe<psyqo::GTE::PseudoRegister::V1>(kOcta[face.v[1]]);
        psyqo::GTE::writeUnsafe<psyqo::GTE::PseudoRegister::V2>(kOcta[face.v[2]]);
        gteGap();
        psyqo::GTE::Kernels::rtpt();
        gteGap();
        psyqo::GTE::Kernels::nclip();
        gteGap();
        int32_t mac0 = 0;
        psyqo::GTE::read<psyqo::GTE::Register::MAC0>(reinterpret_cast<uint32_t *>(&mac0));
        if (mac0 <= 0) continue;
        gteGap();
        psyqo::GTE::Kernels::avsz3();
        gteGap();
        int32_t otz = 0;
        psyqo::GTE::read<psyqo::GTE::Register::OTZ>(reinterpret_cast<uint32_t *>(&otz));
        if (otz < 0 || otz >= (int32_t)sr::kOtBuckets) continue;
        uint32_t sxy[3];
        psyqo::GTE::read<psyqo::GTE::Register::SXY0>(&sxy[0]);
        psyqo::GTE::read<psyqo::GTE::Register::SXY1>(&sxy[1]);
        psyqo::GTE::read<psyqo::GTE::Register::SXY2>(&sxy[2]);
        if (uint32_t *p = sr::chainPrim(4, otz)) {
            p[0] = 0x20000000u | ((uint32_t)face.color.b << 16) | ((uint32_t)face.color.g << 8) | face.color.r;
            p[1] = sxy[0];
            p[2] = sxy[1];
            p[3] = sxy[2];
        }
    }
}

}  // namespace

extern "C" volatile uint8_t g_srPoseLater;
volatile uint8_t g_srPoseLater; /* the first of a boss picture's two game steps: ps1/render/boss_ps1.cpp */
#if SR_CORE && SR_DEBUG_OVERLAY
/* one record a picture, for tools/ps1/perf_sweep.py: frame, vsyncs of the picture before, build, both ticks, draw, the five
 * parts of g_srDrawSplit, GPU tail, words, prims, 0, kind (0 another scene, 1 one tick a picture, 2 two), 0 */
extern "C" volatile uint16_t g_srFrameLog[64][16];
volatile uint16_t g_srFrameLog[64][16];
namespace sr { extern volatile uint32_t g_srDrawSplit[5]; }
#endif

namespace sr {

int demoFiberMain(int, char **) {
    for (;;) {
        g_srLogicTicks = g_srLogicTicks + 1;
        sr_fiberYield();
    }
}

void DemoScene::uploadTexture() {
    static uint16_t texels[16 * 4];
    static uint16_t clut[16];
    for (auto &t : texels) t = 0xffff; /* every texel index 15 */
    for (auto &c : clut) c = 0x0000;
    clut[15] = 0x7fff; /* white; the sprite's colour modulates it */
    gpu().uploadToVRAM(texels, {.pos = {{.x = kTexX, .y = kTexY}}, .size = {{.w = 4, .h = 16}}});
    gpu().uploadToVRAM(clut, {.pos = {{.x = kClutX, .y = kClutY}}, .size = {{.w = 16, .h = 1}}});
    SR_DBG(sr_dbgVramMark(kTexX, kTexY, 4, 16));
    SR_DBG(sr_dbgVramMark(kClutX, kClutY, 16, 1));
}

void DemoScene::start(StartReason) {
    if (m_started) return;
    m_started = true;
    uploadTexture();
    psyqo::GTE::clear<psyqo::GTE::Register::TRX, psyqo::GTE::Unsafe>();
    psyqo::GTE::clear<psyqo::GTE::Register::TRY, psyqo::GTE::Unsafe>();
    psyqo::GTE::write<psyqo::GTE::Register::OFX, psyqo::GTE::Unsafe>(psyqo::FixedPoint<16>(160.0).raw());
    psyqo::GTE::write<psyqo::GTE::Register::OFY, psyqo::GTE::Unsafe>(psyqo::FixedPoint<16>(120.0).raw());
    psyqo::GTE::write<psyqo::GTE::Register::H, psyqo::GTE::Unsafe>(120);
    psyqo::GTE::write<psyqo::GTE::Register::ZSF3, psyqo::GTE::Unsafe>(kOtBuckets / 3);
    psyqo::GTE::write<psyqo::GTE::Register::ZSF4, psyqo::GTE::Unsafe>(kOtBuckets / 4);
    m_lastFrame = gpu().getFrameCount();
}

void DemoScene::frame() {
    const uint32_t frame0 = gpu().getFrameCount();
    g_srPerf[kPfVsyncs] = frame0 - m_lastFrame;
    if (g_srPerf[kPfVsyncs] > 1) g_srPerf[kPfSlow] = g_srPerf[kPfSlow] + 1;
    m_lastFrame = frame0;

    /* the GPU tail of the previous frame: how long it still had to draw before this one could queue */
    {
        const uint16_t l0 = lines();
#if SR_CORE && SR_MODEL_BENCH
        /* P11 double-buffered GPU overlap: kick Frame N-1's OT onto DMA2 immediately after flip()
         * so the PS1 GPU rasterizes FB_cur IN PARALLEL while the CPU runs Frame N's sim + draw! */
        chainKickPending();
#else
        chainWait();
#endif
        g_srPerf[kPfGpuTail] = (uint16_t)(lines() - l0);
        if (g_srPerf[kPfGpuTail] > g_srPerf[kPfGpuTailMost]) g_srPerf[kPfGpuTailMost] = g_srPerf[kPfGpuTail];
    }

    const uint16_t lStart = lines();
    fiberResume();
    if (g_srFiber[0] > 0 && !fiberGuardBroken()) g_srPass = g_srPass | (1u << kTestFiber);
    g_srPerf[kPfCpuSim] = (uint16_t)(lines() - lStart);
    g_srPerf[kPfFiberResumes] = g_srFiber[0];

    /* pad 1 / pad 2 words, and the debug overlay's L2 + R2 edge */
    uint32_t padWord = 0, pad2Word = 0;
    if (m_pad) {
        for (unsigned b = 0; b < 16; b++) {
            if (m_pad->isButtonPressed(PS1Pad::Pad::Pad1a, (PS1Pad::Button)b)) padWord |= 1u << b;
            if (m_pad->isButtonPressed(PS1Pad::Pad::Pad2a, (PS1Pad::Button)b)) pad2Word |= 1u << b;
        }
#if SR_CORE
        sr::g_srPadDirect = padWord;
        sr::g_srStickX = m_pad->stickX();
#endif
        padWord |= m_pad->stickButtons();
        g_srPad = padWord | (m_pad->isPadConnected(PS1Pad::Pad::Pad1a) ? 0x80000000u : 0u);
        g_srPad2 = pad2Word | (m_pad->isPadConnected(PS1Pad::Pad::Pad2a) ? 0x80000000u : 0u);
#if SR_DEBUG_OVERLAY
        /* L2 + R2 toggles on the press edge, not every frame it is held */
        static bool l2r2;
        const uint32_t both = (1u << (unsigned)PS1Pad::Button::L2) | (1u << (unsigned)PS1Pad::Button::R2);
        const bool now = (padWord & both) == both;
        if (now && !l2r2) debugOverlayToggle();
        l2r2 = now;
#endif
    }

#if SR_CORE
    const bool drawsFirst = sr::coreDrawsFirst();
    if (drawsFirst) chainWait();
#else
    const bool drawsFirst = false;
#endif
    chainBegin();
    const uint16_t l2d = lines();
    {
        const uint32_t bd = sr::stageBackdropBgr();
#if SR_CORE && SR_MODEL_BENCH
        /* Deferred submission executes on the NEXT frame when parity flips: target (!parity)'s back buffer;
         * single-buffered external OT submits immediately onto current parity's back buffer! */
        const int fbY = chainIsSingleBuf() ? (gpu().getParity() ? 256 : 0) : (gpu().getParity() ? 0 : 256);
        g_srFbY = fbY;
        fill(1023, fbY, (uint8_t)(bd & 0xffu), (uint8_t)((bd >> 8) & 0xffu), (uint8_t)((bd >> 16) & 0xffu));
#else
        fill(1023, gpu().getParity() ? 256 : 0, (uint8_t)(bd & 0xffu), (uint8_t)((bd >> 8) & 0xffu),
             (uint8_t)((bd >> 16) & 0xffu));
#endif
    }

    bool bench = false;
    bool boss30 = false;
#if SR_CORE
    boss30 = sr::coreIsBoss30Hz();
    if (drawsFirst) {
        /* P17: the picture of the ticks before, then this frame's ticks while the GPU draws it */
        bench = sr::coreDraw();
        chainKickNow();
    }
    const uint16_t lTick = lines();
    g_srPoseLater = boss30 ? (uint8_t)(g_srLogicTicks | 1u) : 0;
    sr::coreTick(padWord, pad2Word);
    g_srPoseLater = 0;
    if (boss30) {
        /* Gate G2: locked 30 fps draw / 60 Hz logic pacing on heavy 3D bosses (and in the split-screen battles, P17). */
        sr::coreTick(padWord, pad2Word);
        g_srLogicTicks = g_srLogicTicks + 1;
    }
    const uint16_t tickLines = (uint16_t)(lines() - lTick);
    (void)tickLines;
    if (!drawsFirst) {
        if (sr::coreDrawsFirst()) { /* a battle was loaded in this tick: its list arena is another, and drawn at once */
            const uint32_t bd = sr::stageBackdropBgr();
            chainBegin();
            g_srFbY = gpu().getParity() ? 256 : 0;
            fill(1023, g_srFbY, (uint8_t)(bd & 0xffu), (uint8_t)((bd >> 8) & 0xffu), (uint8_t)((bd >> 16) & 0xffu));
        }
        bench = sr::coreDraw();
    }
#elif SR_STAGE_BENCH && SR_MODEL_BENCH
    bench = sr::benchBuildFrame();
    if (bench) sr::modelBenchFrame();
#elif SR_MODEL_BENCH
    bench = sr::modelBenchFrame();
#elif SR_STAGE_BENCH
    bench = sr::benchBuildFrame();
#endif
#if SR_CORE
    /* The game draws nothing of the P03 bench: while a scene loads (coreDraw false) the screen stays the backdrop
     * colour, as the Dreamcast/DS build shows a blank screen between scenes. */
    const bool p03Bench = false;
#else
    const bool p03Bench = !bench;
#endif
    if (p03Bench) {
        /* the SPRT_16 checkerboard: one texpage command, then 8 x 6 cells */
        if (uint32_t *p = chainPrim(1, 1018)) *p = 0xE1000400u | (uint32_t)(kTexX / 64);

        for (int y = 0; y < 6; y++)
            for (int x = 0; x < 8; x++) {
                const bool alt = ((x + y) & 1) != 0;
                sprite16(1000, 24 + x * 16, 56 + y * 16, alt ? 0xE0 : 0x30, alt ? 0x40 : 0x50, alt ? 0x20 : 0xD0);
            }
    }
    g_srPerf[kPfCpu2d] = (uint16_t)(lines() - l2d);

    const uint16_t l3d = lines();
    if (p03Bench) {
        emerald(m_trig, m_rot);
        m_rot += 0.02_pi;
    }
    g_srPerf[kPfCpu3d] = (uint16_t)(lines() - l3d);

#if !(SR_CORE && SR_MODEL_BENCH)
    /* the boot-test cells: green pass, red fail, grey pending */
    for (unsigned t = 0; t < (unsigned)kTestCount; t++) {
        const bool pass = (g_srPass >> t) & 1u, fail = (g_srFail >> t) & 1u;
        rect(1021, 8 + (int)t * 16, 216, 12, 12, fail ? 0xE0 : pass ? 0x30 : 0x60, fail ? 0x30 : pass ? 0xD0 : 0x60,
             fail ? 0x30 : pass ? 0x40 : 0x60);
    }
#endif
#if SR_CORE && SR_DEBUG_OVERLAY
    sr::coreDebugCrc();
#endif
    loadingEnd(); /* a load inside this frame: the screen as it was, before this frame's list or the next flip */
#if SR_CORE && SR_MODEL_BENCH
    if (drawsFirst) chainWait();
    else if (chainIsSingleBuf()) chainSubmit();
    else chainDefer();
#else
    chainSubmit();
#endif
    g_srPerf[kPfBuildLines] = (uint16_t)(lines() - lStart);
    if (g_srPerf[kPfBuildLines] > g_srPerf[kPfBuildMost]) g_srPerf[kPfBuildMost] = g_srPerf[kPfBuildLines];
    g_srPerf[kPfPrims] = g_srChainPrims;
    g_srPerf[kPfChainWords] = g_srChainWords;
#if SR_CORE && SR_DEBUG_OVERLAY
    {
        volatile uint16_t *f = g_srFrameLog[g_srFrame & 63u];
        f[0] = (uint16_t)g_srFrame;
        f[2] = (uint16_t)g_srPerf[kPfBuildLines];
        f[3] = tickLines;
        f[4] = (uint16_t)(g_srPerf[kPfCpu2d] - tickLines);
        for (unsigned i = 0; i < 5; i++) f[5 + i] = (uint16_t)g_srDrawSplit[i];
        f[10] = (uint16_t)g_srPerf[kPfGpuTail];
        f[11] = (uint16_t)g_srChainWords;
        f[12] = (uint16_t)g_srChainPrims;
        f[13] = (uint16_t)g_srPerf[kPfVsyncs];
        f[14] = coreSceneKind();
        f[15] = 0;
    }
#endif

    /* the immediate HUD (after the chain: the GPU has taken it). One print per frame: psyqo's immediate print
     * reuses one glyph fragment (getGlyphFragment(false)), so a second call would overwrite the first before the
     * GPU read it. The pass/fail cells below carry the per-test detail. */
    if (m_font) {
        const psyqo::Color white = {{.r = 0xd0, .g = 0xd0, .b = 0xd0}};
        char line[64];
#if SR_CORE && SR_MODEL_BENCH
        (void)line; (void)white;
        /* P09 1:1: Real Sonic Rush BAC HUD/TitleCard/Pause/Results are emitted in coreDraw() via ps1UiDraw(). */
#elif SR_DEBUG_OVERLAY
        (void)line; (void)white; /* the debug overlay draws the frame's single string */
#elif SR_PERF
        snprintf(line, sizeof(line), "b %u t %u c %u", (unsigned)g_srPerf[kPfBuildLines],
                 (unsigned)g_srPerf[kPfGpuTail], (unsigned)g_srChainWords);
        m_font->printf(gpu(), {{.x = 8, .y = 8}}, white, "%s", line);
#else
        snprintf(line, sizeof(line), "%s p %u f %u", g_srStamp, (unsigned)g_srPass, (unsigned)g_srFail);
        m_font->printf(gpu(), {{.x = 8, .y = 8}}, white, "%s", line);
#endif
        (void)white;
    }
#if SR_DEBUG_OVERLAY
    debugOverlayFrame(gpu(), (unsigned)gpu().getParity());
#endif
    /* Gate G2: lock 3D boss frames cleanly to EXACTLY 2 VBlanks (30/60 fps draw, 60/60 Hz logic, zero judder!)
     * by polling psyqoFrameCounter (the live VBlank ISR counter) until 2 VBlanks have elapsed since frame0. */
    if (boss30) {
        const volatile uint32_t *vc = &psyqoFrameCounter;
        while ((uint32_t)(*vc - frame0) < 2u) {
            psyqo::Kernel::Internal::pumpCallbacks();
        }
    }
    static uint32_t perfCalls;
    if ((perfCalls++ & 31) == 0) perfMemory();
    g_srFrame = g_srFrame + 1;
    g_srPerf[kPfFrames] = g_srFrame;
}

}  // namespace sr
