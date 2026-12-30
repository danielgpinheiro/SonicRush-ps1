/*
 * P03: the PlayStation program (docs/ports/sonic-rush/execution/p03-psyqo-skeleton-and-harness.md).
 *
 * Boot: stack, arenas, GPU detection, IRQ guard, CD-ROM reset + ISO parser, FILES.TBL read from the disc, TEST.OVL
 * read through the table (no directory walk after the table itself), I-cache flush, overlay call, canary check. The
 * demo scene (demo.cpp) then runs one frame per vertical blank at 60 fps.
 *
 * Everything the harness reads is a RAM word (g_sr*): printf from frame() is lost under psyqo, so only the boot
 * coroutine writes to the TTY.
 */
#include <stdint.h>

#include "srbuild.h"
#include "render/disc_error.hh"
#include "render/loading.hh"
#include "srush.hh"

#include <common/syscalls/syscalls.h>
#include <psyqo/application.hh>
#include <psyqo/cdrom-device.hh>
#include <psyqo/coroutine.hh>
#include <psyqo/font.hh>
#include <psyqo/gpu.hh>
#include <psyqo/kernel.hh>
#include <psyqo/xprintf.h>

#include "common/kernel/events.h"

#include "platform/arena.hh"
#include "platform/cdread.hh"
#include "debug_overlay.h"
#include "demo.hh"
#include "fiber.hh"
#include "gpu_detect.hh"
#include "pakprobe.hh"
#include "irq_guard.hh"
#include "platform/pad.hh"
#include "platform/perf.hh"
#include "platform/stack.hh"
#include "render/bench.hh"
#include "render/modelbench.hh"
#if SR_CORE
#include "game/core.hh"
#endif

/* the IRQ guard (platform/irq_guard.cpp) and platform/cdread.cpp read these */
psyqo::GPU *g_ps1GPU = nullptr;
PS1Pad *g_ps1Pad = nullptr; /* render/disc_error.cpp */
psyqo::CDRomDevice *g_ps1CDRom = nullptr;

volatile uint32_t g_srFrame = 0, g_srBootDone = 0, g_srPass = 0, g_srFail = 0, g_srPad = 0, g_srPad2 = 0;
volatile uint32_t g_srDirSeeks = 0, g_srOvlSeeks = 0, g_srLogicTicks = 0;
volatile uint32_t g_srFtbFiles = 0, g_srOvlBytes = 0, g_srOvlResult = 0;
const char g_srStamp[] = SR_STAMP; /* mkdisc.sh finds this string in the EXE */

namespace {

constexpr uint32_t kFtbSize = 16384; /* tools/ps1/filetable.py's fixed FILES.TBL size */
constexpr uint32_t kFtbMagic = 0x54465253; /* "SRFT" little-endian */
constexpr uint32_t kOvlArg = 0x12345678u;
constexpr uint32_t kOvlWant = kOvlArg ^ 0x5AFE57ACu;

void test(sr::Test t, bool ok) {
    if (ok) g_srPass = g_srPass | (1u << t);
    else g_srFail = g_srFail | (1u << t);
    printf("SRUSH test %u %s pass %08x fail %08x\n", (unsigned)t, ok ? "ok" : "FAIL", (unsigned)g_srPass,
           (unsigned)g_srFail);
}

inline uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

uint32_t crc32(const uint8_t *p, uint32_t n) {
    uint32_t crc = 0xffffffffu;
    while (n--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return ~crc;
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

/* one {hash, lba, size} in FILES.TBL; false when the name is not listed */
bool ftbFind(const uint8_t *table, uint32_t files, const char *name, uint32_t *lba, uint32_t *size) {
    const uint32_t want = pathHash(name);
    for (uint32_t i = 0; i < files; i++) {
        const uint8_t *e = table + 16 + i * 12;
        if (le32(e) != want) continue;
        if (lba) *lba = le32(e + 4);
        if (size) *size = le32(e + 8);
        return true;
    }
    return false;
}

/* Fault-injection-free stack probe: 1 KiB of locals, so PS1StackLowWater() must move. */
uint32_t stackDip() {
    volatile uint8_t buf[1024];
    uint32_t sum = 0;
    for (unsigned i = 0; i < sizeof(buf); i++) buf[i] = (uint8_t)i;
    for (unsigned i = 0; i < sizeof(buf); i += 64) sum += buf[i];
    return sum;
}

/* FILES.TBL in the disc's root directory: where, and its size (0: not there). Through the port's own reader, which tries
 * a bad sector again (REG-180); the SDK's parser did not. */
SR_COLD uint32_t findFileTable(uint32_t *lba) {
    static const char kName[] = "FILES.TBL;1";
    const uint8_t *s = g_srSector2k;
    sr_cdReadBlocking(16, 1, g_srSector2k);
    if (__builtin_memcmp(s + 1, "CD001", 5) != 0) return 0;
    const uint32_t at = le32(s + 158), sectors = le32(s + 166) >> 11;
    for (uint32_t i = 0; i < sectors && i < 16; i++) {
        sr_cdReadBlocking(at + i, 1, g_srSector2k);
        for (uint32_t o = 0; o + 33 < 2048u && s[o]; o += s[o]) {
            if (s[o + 32] != sizeof(kName) - 1 || __builtin_memcmp(s + o + 33, kName, sizeof(kName) - 1) != 0) continue;
            *lba = le32(s + o + 2);
            return le32(s + o + 10);
        }
    }
    return 0;
}

class SrApp final : public psyqo::Application {
    void prepare() override;
    void createScene() override;

  public:
    psyqo::CDRomDevice m_cdrom;
    psyqo::Font<8> m_font;
    PS1Pad m_pad;
    psyqo::Coroutine<> m_boot;
    psyqo::Coroutine<> boot();
};

SrApp g_app;
sr::DemoScene g_scene;

#if SR_DEBUG_OVERLAY || SR_TEST
/* debug and test builds: a CPU exception other than an interrupt or a syscall prints its registers on the TTY and
 * stops (the retail BIOS only loops; the headless DuckStation runs read the TTY). Vector 0x80 jumps to srExcStub,
 * which hands interrupts and syscalls to the BIOS handler the vector named before. */
extern "C" {
uint32_t g_srBiosExc;
uint32_t g_srCrashRegs[8];
uint32_t g_srCrashStack[256];
void srExcStub();
/* the same words on the picture, for a player without the TTY: a blue box, one hexadecimal word a line, over whatever
 * was last shown (a crash used to look like a frozen or blank screen; RV-88). Both buffers, polled GP0 rectangles. */
static void crashBox(const uint32_t *w, int n) {
    static const uint16_t kHex[16] = {0x7b6f, 0x2c97, 0x73e7, 0x73cf, 0x5bc9, 0x79cf, 0x79ef, 0x7249,
                                      0x7bef, 0x7bcf, 0x7bed, 0x6bae, 0x7927, 0x6b6e, 0x79e7, 0x79e4};
    volatile uint32_t &gp0 = *reinterpret_cast<volatile uint32_t *>(0xbf801810u);
    volatile uint32_t &gp1 = *reinterpret_cast<volatile uint32_t *>(0xbf801814u);
    *reinterpret_cast<volatile uint32_t *>(0xbf8010a8u) = 0; /* stop the GPU's DMA */
    gp1 = 0x01000000u;
    gp1 = 0x04000000u;
    const auto put = [&](uint32_t v) {
        for (int i = 0; i < 100000 && !(gp1 & (1u << 28)); i++) {
        }
        gp0 = v;
    };
    const auto rect = [&](uint32_t c, int x, int y, int rw, int rh) {
        put(0x60000000u | c);
        put((uint32_t)y << 16 | (uint32_t)x);
        put((uint32_t)rh << 16 | (uint32_t)rw);
    };
    put(0xe3000000u);
    put(0xe4000000u | 511u << 10 | 1023u);
    put(0xe5000000u);
    for (int fb = 0; fb < 512; fb += 256) {
        rect(0xa00000u, 16, fb + 16, 84, 8 + n * 14);
        for (int l = 0; l < n; l++)
            for (int d = 0; d < 8; d++)
                for (int b = 0; b < 15; b++)
                    if (kHex[w[l] >> (28 - d * 4) & 15] >> (14 - b) & 1)
                        rect(0xffffffu, 22 + d * 9 + b % 3 * 2, fb + 21 + l * 14 + b / 3 * 2, 2, 2);
    }
    gp1 = 0x03000000u; /* display on */
}
/* no frame finished for 45 s (no load is that long): the same box with where the program is, once; it goes on */
static void hangWatch() {
    static uint32_t frame, since;
    if (g_srFrame != frame || g_srDiscErrorShown) {
        frame = g_srFrame;
        since = 0;
    }
    if (++since != 45u * 60u) return;
    const uint32_t tcb = **reinterpret_cast<uint32_t *volatile *>(0x80000108u);
    const uint32_t *r = reinterpret_cast<const uint32_t *>(tcb + 8);
    const uint32_t shown[] = {0xffffffffu, r[32], 0, r[31], r[29], r[2], frame};
    printf("SRUSH HANG epc %08x ra %08x sp %08x frame %u\n", (unsigned)r[32], (unsigned)r[31], (unsigned)r[29], (unsigned)frame);
    crashBox(shown, 7);
}
[[noreturn]] void srCrashTty() {
    uint32_t epc, bad, cause;
    asm volatile("mfc0 %0, $14; nop" : "=r"(epc));
    asm volatile("mfc0 %0, $8; nop" : "=r"(bad));
    asm volatile("mfc0 %0, $13; nop" : "=r"(cause));
    const uint32_t *r = g_srCrashRegs;
    printf("SRUSH CRASH cause %08x epc %08x badv %08x ra %08x sp %08x\n", (unsigned)cause, (unsigned)epc,
           (unsigned)bad, (unsigned)r[0], (unsigned)r[1]);
    printf("SRUSH CRASH a0 %08x a1 %08x v0 %08x v1 %08x s0 %08x s1 %08x\n", (unsigned)r[2], (unsigned)r[3],
           (unsigned)r[4], (unsigned)r[5], (unsigned)r[6], (unsigned)r[7]);
    const uint32_t shown[] = {cause, epc, bad, r[0], r[1], r[4], g_srFrame};
    crashBox(shown, 7);
    for (;;) {
    }
}
}
asm(R"(
    .section .text.srExcStub, "ax", @progbits
    .set push
    .set noreorder
    .set noat
    .global srExcStub
srExcStub:
    mfc0  $k0, $13
    nop
    andi  $k0, $k0, 0x3c
    beqz  $k0, 1f
    addiu $k1, $k0, -0x20
    beqz  $k1, 1f
    nop
    lui   $k0, %hi(g_srCrashRegs)
    addiu $k0, $k0, %lo(g_srCrashRegs)
    sw    $ra, 0($k0)
    sw    $sp, 4($k0)
    sw    $a0, 8($k0)
    sw    $a1, 12($k0)
    sw    $v0, 16($k0)
    sw    $v1, 20($k0)
    sw    $s0, 24($k0)
    sw    $s1, 28($k0)
    lui   $sp, %hi(g_srCrashStack + 1000)
    addiu $sp, $sp, %lo(g_srCrashStack + 1000)
    lui   $k0, %hi(srCrashTty)
    addiu $k0, $k0, %lo(srCrashTty)
    jr    $k0
    nop
1:
    lui   $k0, %hi(g_srBiosExc)
    addiu $k0, $k0, %lo(g_srBiosExc)
    lw    $k0, 0($k0)
    nop
    jr    $k0
    nop
    .set pop
)");
static void srInstallCrashTty() {
    volatile uint32_t *v = reinterpret_cast<volatile uint32_t *>(0x80000080u);
    /* the BIOS vector: lui k0, hi; addiu/ori k0, k0, lo; jr k0; nop */
    if ((v[0] & 0xffff0000u) != 0x3c1a0000u || ((v[1] & 0xffff0000u) != 0x275a0000u && (v[1] & 0xffff0000u) != 0x375a0000u) ||
        v[2] != 0x03400008u) {
        printf("SRUSH crash TTY: vector not the BIOS's (%08x %08x %08x)\n", (unsigned)v[0], (unsigned)v[1], (unsigned)v[2]);
        return;
    }
    const uint32_t hi = v[0] & 0xffffu;
    const uint32_t lo = v[1] & 0xffffu;
    g_srBiosExc = (v[1] & 0xffff0000u) == 0x275a0000u ? (hi << 16) + (uint32_t)(int32_t)(int16_t)lo : (hi << 16) | lo;
    const uintptr_t a = reinterpret_cast<uintptr_t>(srExcStub);
    v[0] = 0x3c1a0000u | (uint32_t)(a >> 16);      /* lui k0, hi */
    v[1] = 0x375a0000u | (uint32_t)(a & 0xffffu);  /* ori k0, k0, lo */
    syscall_flushCache();
    /* the vertical blank's BIOS event, as psyqo's own frame counter (the kernel is not taken over) */
    syscall_enableEvent(psyqo::Kernel::openEvent(0xf2000003, 2, EVENT_MODE_CALLBACK, []() { hangWatch(); }));
}
#endif

void SrApp::prepare() {
    psyqo::GPU::Configuration config;
    config.set(psyqo::GPU::Resolution::W320)
        .set(psyqo::GPU::VideoMode::NTSC)
        .set(psyqo::GPU::ColorMode::C15BITS)
        .set(psyqo::GPU::Interlace::PROGRESSIVE);
    gpu().initialize(config);
    m_cdrom.prepare();
    g_ps1GPU = &gpu();
    g_ps1CDRom = &m_cdrom;
    PS1IrqGuardInstall();
#if SR_DEBUG_OVERLAY || SR_TEST
    srInstallCrashTty();
#endif
    PS1DetectGpu();
    sr::arenaInit();
}

void SrApp::createScene() {
    m_font.uploadSystemFont(gpu(), {{.x = 704, .y = 0}}); /* 64-word slot between CHR0 and the block textures */
    m_pad.initialize();
    g_ps1Pad = &m_pad;
    /* port 2: read every frame once a pad is there, probed every 32nd frame while empty (pad.cpp); Battle Play's
     * lobby forces it (setPollPort2(true)). P03 forced it every frame: ~105 us of ACK timeout a frame (RV-10). */
    m_pad.setPollPort2(false);
    g_scene.m_font = &m_font;
    g_scene.m_pad = &m_pad;
    pushScene(&g_scene);
    sr::fiberStart(sr::demoFiberMain, 0, nullptr);
    m_boot = boot();
    m_boot.resume();
}

psyqo::Coroutine<> SrApp::boot() {
    using namespace psyqo::timer_literals;
    printf("SRUSH %s\n", SR_STAMP);

    /* WP1: the three arenas allocate inside their pool, refuse an oversized block and reset */
    {
        sr::Arena &a = sr::g_arena[sr::kArPack];
        uint8_t *p = a.alloc(4096, 16);
        const bool placed = p && (((uintptr_t)p & 15) == 0) && g_srArena[sr::kArPack][sr::kAsUsed] >= 4096;
        const bool refused = a.alloc(sr::kArenaBytes[sr::kArPack] + 1) == nullptr &&
                             g_srArena[sr::kArPack][sr::kAsFailed] == 1;
        a.reset();
        test(sr::kTestArena, placed && refused && g_srArena[sr::kArPack][sr::kAsUsed] == 0);
    }
    /* WP2: the GPU type and, on a new GPU, the (1016,511) 2x1 flip-rect readback */
    test(sr::kTestGpu, g_ps1GpuType == 0 ? true : (g_ps1FlipTest == 0x12345678u) == g_ps1FlipRectsGpu);

    int tries = 0;
    while (!co_await m_cdrom.reset() && ++tries < 10) co_await gpu().delay(1_s);
    const bool cd = tries < 10;
    test(sr::kTestCd, cd);

    /* WP3: FILES.TBL (the only directory lookup of the boot), then TEST.OVL through the table */
    uint32_t lba = 0, size = 0;
    g_srDirSeeks = 1;
    bool ftbOk = cd && findFileTable(&lba) == kFtbSize;
    uint8_t *ftb = sr::g_arena[sr::kArPool].alloc(kFtbSize, 64);
    ftbOk = ftbOk && ftb && sr_cdReadBlocking(lba, kFtbSize / 2048, ftb);
    uint32_t files = 0;
    if (ftbOk) {
        files = le32(ftb + 4);
        g_srFtbFiles = files;
        printf("SRUSH ftb: magic %08x files %u crc %08x want %08x exe %d ovl %d\n", (unsigned)le32(ftb),
               (unsigned)files, (unsigned)crc32(ftb + 16, files * 12), (unsigned)le32(ftb + 12),
               (int)ftbFind(ftb, files, "SRUSH.EXE", nullptr, nullptr),
               (int)ftbFind(ftb, files, "TEST.OVL", nullptr, nullptr));
        ftbOk = le32(ftb) == kFtbMagic && files > 0 && files * 12 + 16 <= kFtbSize &&
                le32(ftb + 12) == crc32(ftb + 16, files * 12) && ftbFind(ftb, files, "SRUSH.EXE", nullptr, nullptr) &&
                ftbFind(ftb, files, "TEST.OVL", &lba, &size);
    }
    test(sr::kTestFtb, ftbOk);
#if SR_CORE
    if (!ftbOk) sr::discReadError(false); /* no file can be found: only a restart reads the directory again */
#endif
    if (ftbOk) sr_ftbBind(ftb, files);
    {
        const uint32_t before = g_srDirSeeks;
        bool ok = ftbOk && lba != 0 && size > 0 && size <= SR_ARENA_OVERLAY_BYTES;
        uint8_t *dst = ok ? sr::g_arena[sr::kArOverlay].alloc(size, 64) : nullptr;
        ok = ok && dst && sr_cdReadBlocking(lba, (size + 2047) / 2048, dst);
        syscall_flushCache();
        uint32_t r = 0;
        if (ok) {
            auto fn = reinterpret_cast<uint32_t (*)(uint32_t)>(dst);
            r = fn(kOvlArg);
        }
        g_srOvlBytes = size;
        g_srOvlResult = r;
        g_srOvlSeeks = g_srDirSeeks - before;
        test(sr::kTestOvl, ok && r == kOvlWant && g_srOvlSeeks == 0);
        printf("SRUSH ovl: %u bytes at LBA %u, entry %08x %s, seeks %u\n", (unsigned)size, (unsigned)lba,
               (unsigned)r, r == kOvlWant ? "OK" : "BAD", (unsigned)g_srOvlSeeks);
    }
#if SR_TEST_PAK
    /* P04 WP4: the stage pack through the table, its own CRCs, VRAM upload and readback */
    {
        uint32_t plba = 0, psize = 0;
        bool ok = ftbOk && ftbFind(ftb, files, "Z11.PAK", &plba, &psize) && psize > 0;
        const uint32_t padded = (psize + 2047) & ~2047u;
        uint8_t *img = (ok && padded <= SR_ARENA_PACK_BYTES) ? sr::g_arena[sr::kArPack].alloc(padded, 64) : nullptr;
        uint8_t *scratch = ok ? sr::g_arena[sr::kArPool].alloc(64 * 1024, 64) : nullptr;
        ok = ok && img && scratch && plba != 0;
        for (uint32_t s = 0; ok && s < padded / 2048; s += 16) {
            const uint32_t left = padded / 2048 - s;
            const uint32_t n = left < 16 ? left : 16;
            ok = sr_cdReadBlocking(plba + s, n, img + s * 2048);
        }
        const bool probe = ok && srPakProbe(img, psize, scratch, 64 * 1024);
        test(sr::kTestPak, probe);
        printf("SRUSH pak: %u B at LBA %u, sections %u, crc %08x, vram %08x, clut %08x, bg %08x, mism %u\n",
               (unsigned)psize, (unsigned)plba, (unsigned)g_srPakSections, (unsigned)g_srPakCrc,
               (unsigned)g_srPakVramCrc, (unsigned)g_srPakClutCrc, (unsigned)g_srPakBgCrc, (unsigned)g_srPakMismatch);
        sr::g_arena[sr::kArPack].reset();
    }
#endif
    sr_cdCensusBegin();
    /* WP1: the stack's guard words survived and the 1 KiB probe moved the low-water mark */
    {
        const uint32_t before = PS1StackFree();
        volatile uint32_t sink = stackDip();
        (void)sink;
        const uint32_t after = PS1StackFree();
        test(sr::kTestStack, !PS1StackGuardBroken() && after < SR_STACK_BYTES && after <= before);
        printf("SRUSH stack: free %u -> %u of %u, guard %s\n", (unsigned)before, (unsigned)after,
               (unsigned)SR_STACK_BYTES, PS1StackGuardBroken() ? "BROKEN" : "OK");
    }

#if SR_CORE
    if (ftbOk) sr::coreStart(ftb, files, &m_cdrom);
    sr::loadingEnd(); /* the boot load runs outside a frame: before the next flip */
#elif SR_STAGE_BENCH && SR_MODEL_BENCH
    if (ftbOk) {
        bool mOk = sr::modelBenchLoad(ftb, files, &m_cdrom);
        sr::benchStart(ftb, files, &m_cdrom, &gpu());
        if (mOk) sr::modelBenchUpload();
    }
#elif SR_MODEL_BENCH
    if (ftbOk) sr::modelBenchStart(ftb, files, &m_cdrom);
#elif SR_STAGE_BENCH
    if (ftbOk) sr::benchStart(ftb, files, &m_cdrom, &gpu());
#endif
    g_srBootDone = 1;
    printf("SRUSH boot: pass %08x fail %08x files %u ovl %u gpu %u flip %08x/%u vblank %u\n", (unsigned)g_srPass,
           (unsigned)g_srFail, (unsigned)files, (unsigned)g_srOvlBytes, (unsigned)g_ps1GpuType,
           (unsigned)g_ps1FlipTest, (unsigned)g_ps1FlipRectsGpu, (unsigned)gpu().getFrameCount());
    co_return;
}

int runApp() { return g_app.run(); }

}  // namespace

int main() {
    PS1StackPaint();
    return PS1RunOnStack(runApp, g_ps1Stack + SR_STACK_BYTES / 4);
}
