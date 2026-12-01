/* P06: the one-model GTE bench (M06.PAK <= 320 KiB, one read before upload). */
#include "render/modelbench.hh"
#include "srbuild.h"
#include <stdint.h>
#include <psyqo/cdrom-device.hh>
#include <psyqo/gpu.hh>
#include "gpu_chain.hh"
#include "render/pm1.hh"
#include "platform/cdread.hh"
#include "platform/perf.hh"
#include "render/bench.hh"

namespace {
const uint8_t *s_ftb; uint32_t s_files; psyqo::CDRomDevice *s_cd;
#if SR_STAGE_BENCH
uint8_t s_pack[196u * 1024] __attribute__((aligned(64)));
#else
uint8_t s_pack[768u * 1024] __attribute__((aligned(64)));
#endif
bool s_ok; unsigned s_frame;
inline uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
uint32_t hash(const char *s) { uint32_t h = 2166136261u; for (; *s; s++) { char c = *s; if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A'); h = (h ^ (uint8_t)c) * 16777619u; } return h; }
bool readFile(const char *name, uint8_t *dst, uint32_t cap, uint32_t *got) {
    uint32_t lba = 0, size = 0, want = hash(name);
    for (uint32_t i = 0; i < s_files; i++) { const uint8_t *e = s_ftb + 16 + i * 12; if (le32(e) != want) continue; lba = le32(e + 4); size = le32(e + 8); break; }
    if (!lba || !size || size > cap) return false;
    if (!sr_cdReadBlocking(lba, (size + 2047) / 2048, dst)) return false;
    *got = size; return true;
}
}
namespace sr {
bool modelBenchLoad(const uint8_t *ftb, uint32_t files, psyqo::CDRomDevice *cd) {
    s_ftb = ftb; s_files = files; s_cd = cd; s_ok = false; s_frame = 0;
    uint32_t got = 0;
    if (!ftb || !cd || !readFile("M06.PAK", s_pack, sizeof(s_pack), &got) || !pm1Load(s_pack, got)) return false;
#if SR_STAGE_BENCH
    /* Share VRAM with P05 stage (x=320..895): place model pages at x=896..1023, CLUTs at y=505..508. */
    pm1SetVramBase(896, 0, 2, 505);
#endif
    return true;
}
void modelBenchUpload() {
    pm1Upload();
    s_ok = true;
#if !SR_STAGE_BENCH
    g_srBenchOk = 1;
    g_srBenchPoseCount = pm1Models() > 1 ? 1 : 61;
#endif
}
bool modelBenchStart(const uint8_t *ftb, uint32_t files, psyqo::CDRomDevice *cd) {
    if (!modelBenchLoad(ftb, files, cd)) return false;
    modelBenchUpload();
    return true;
}
bool modelBenchFrame() {
    if (!s_ok) return false;
    const uint16_t l0 = sr::lines();
    const unsigned n = pm1Models();
    for (unsigned m = 0; m < n; m++) {
        const int x = n == 1 ? 0 : (int)(m - (n - 1) / 2) * 24;
        pm1DrawModel(m, s_frame, x, 0, 10);
    }
    const uint32_t dt = (uint16_t)(sr::lines() - l0);
    unsigned bin = dt / 4; if (bin >= sr::kBenchHistBins) bin = sr::kBenchHistBins - 1;
    g_srBenchHist[0][bin] = g_srBenchHist[0][bin] + 1;
    if (dt > g_srBenchMax) g_srBenchMax = dt;
    g_srBenchPrims = sr::g_srChainPrims; g_srBenchWords = sr::g_srChainWords;
    g_srBenchPose = s_frame % (n > 1 ? 1 : 61); g_srBenchPoseFrame = s_frame;
    s_frame++;
    return true;
}
}
