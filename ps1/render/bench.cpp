/* P05: the stage benchmark scene (see bench.hh). */
#include "render/bench.hh"

#include <stdint.h>

#include <psyqo/cdrom-device.hh>
#include <psyqo/gpu.hh>

#include "gpu_chain.hh"
#include "platform/arena.hh"
#include "platform/perf.hh"
#include "render/stage.hh"

extern psyqo::GPU *g_ps1GPU;

namespace sr {
volatile uint32_t g_srBenchPose, g_srBenchDoneFlag, g_srBenchPoseCount, g_srBenchPoseFrame;
volatile uint32_t g_srBenchStage, g_srBenchCamX, g_srBenchCamY;
volatile uint32_t g_srBenchHist[kBenchPoses][kBenchHistBins];
volatile uint32_t g_srBenchChainCrc[kBenchPoses];
volatile uint32_t g_srBenchMax, g_srBenchPrims, g_srBenchWords, g_srBenchOverflows;
volatile uint32_t g_srBenchOk;
}

namespace {

constexpr uint32_t kPosesMagic = 0x50425253u; /* "SRBP" */
constexpr unsigned kPoseBytes = 12;
constexpr unsigned kStages = 3;
const char *const kStageFiles[kStages] = {"Z11.PAK", "Z21.PAK", "Z41.PAK"};

struct Pose {
    uint8_t stage;
    int32_t camX, camY;
};

uint8_t s_poses[8 + sr::kBenchPoses * kPoseBytes];
Pose s_parsed[sr::kBenchPoses];
unsigned s_poseCount;
unsigned s_pose, s_frame;
bool s_ok, s_loading;
unsigned s_loadedStage = 0xffffffffu;
sr::StagePack s_pack;
const uint8_t *s_ftb;
uint32_t s_files;
psyqo::CDRomDevice *s_cd;
uint8_t *s_packData;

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

bool readChunks(uint32_t lba, uint32_t sectors, uint8_t *dst) {
    for (uint32_t s = 0; s < sectors; s += 16) {
        const uint32_t n = sectors - s < 16 ? sectors - s : 16;
        if (!s_cd->readSectorsBlocking(lba + s, n, dst + s * 2048, *g_ps1GPU)) return false;
    }
    return true;
}

bool readFile(const char *name, uint8_t *dst, uint32_t cap, uint32_t *got) {
    uint32_t lba = 0, size = 0;
    if (!ftbFind(s_ftb, s_files, name, &lba, &size) || !lba || !size || size > cap) return false;
    if (!readChunks(lba, (size + 2047) / 2048, dst)) return false;
    *got = size;
    return true;
}

bool loadStage(unsigned index) {
    if (index >= kStages) return false;
    uint32_t lba = 0, size = 0;
    if (!ftbFind(s_ftb, s_files, kStageFiles[index], &lba, &size) || !lba || !size) return false;
    if (size > SR_ARENA_PACK_BYTES) return false;
    sr::g_arena[sr::kArPack].reset();
    uint8_t *dst = sr::g_arena[sr::kArPack].alloc(size, 64);
    if (!dst) return false;
    if (!readChunks(lba, (size + 2047) / 2048, dst)) return false;
    if (!sr::stageParse(s_pack, dst, size)) return false;
    s_packData = dst;
    if (!sr::stageUpload(s_pack)) return false;
    s_loadedStage = index;
    return true;
}

}  // namespace

namespace sr {

bool benchStart(const uint8_t *ftb, uint32_t files, psyqo::CDRomDevice *cd, psyqo::GPU *gpu) {
    s_ftb = ftb;
    s_files = files;
    s_cd = cd;
    (void)gpu;
    s_ok = false;
    s_pose = 0;
    s_frame = 0;
    s_poseCount = 0;
    g_srBenchDoneFlag = 0;
    g_srBenchOk = 0;
    if (!ftb || !cd) return false;
    uint32_t got = 0;
    if (!readFile("POSES.BIN", s_poses, sizeof(s_poses), &got) || got < 4) return false;
    if (le32(s_poses) != kPosesMagic || le16(s_poses + 4) != 1) return false;
    unsigned count = le16(s_poses + 6);
    if (count == 0 || count > kBenchPoses || got < 8 + count * kPoseBytes) return false;
    for (unsigned i = 0; i < count; i++) {
        const uint8_t *p = s_poses + 8 + i * kPoseBytes;
        s_parsed[i].stage = p[0];
        s_parsed[i].camX = (int32_t)le32(p + 4);
        s_parsed[i].camY = (int32_t)le32(p + 8);
        if (s_parsed[i].stage >= kStages) return false;
    }
    s_poseCount = count;
    g_srBenchPoseCount = count;
    for (unsigned i = 0; i < kBenchPoses; i++) {
        g_srBenchChainCrc[i] = 0;
        for (unsigned b = 0; b < kBenchHistBins; b++) g_srBenchHist[i][b] = 0;
    }
    if (!loadStage(s_parsed[0].stage)) return false;
    s_ok = true;
    g_srBenchOk = 1;
    g_srBenchPose = 0;
    g_srBenchPoseFrame = 0;
    return true;
}

bool benchActive() { return s_ok; }
unsigned benchPoseCount() { return s_poseCount; }
unsigned benchDone() { return g_srBenchDoneFlag != 0; }

bool benchBuildFrame() {
    if (!s_ok) return false;
    if (g_srBenchDoneFlag) {
        sr::stageDraw(s_pack, s_parsed[s_pose].camX >> 8, s_parsed[s_pose].camY >> 8, s_frame);
        return true;
    }
    const Pose &p = s_parsed[s_pose];
    const uint16_t l0 = sr::lines();
    sr::stageDraw(s_pack, p.camX >> 8, p.camY >> 8, s_frame);
    const uint32_t dt = (uint16_t)(sr::lines() - l0);
    unsigned bin = dt / 4;
    if (bin >= sr::kBenchHistBins) bin = sr::kBenchHistBins - 1;
    if (s_frame >= 2) g_srBenchHist[s_pose][bin] = g_srBenchHist[s_pose][bin] + 1;
    if (dt > g_srBenchMax) g_srBenchMax = dt;
    g_srBenchPrims = sr::g_srChainPrims;
    g_srBenchWords = sr::g_srChainWords;
    g_srBenchOverflows = sr::g_srChainOverflows;
    g_srBenchStage = p.stage;
    g_srBenchCamX = (uint32_t)p.camX;
    g_srBenchCamY = (uint32_t)p.camY;
    g_srBenchPose = s_pose;
    g_srBenchPoseFrame = s_frame;
    if (s_frame == 0) g_srBenchChainCrc[s_pose] = sr::chainCrc();
    s_frame++;
    if (s_frame >= sr::kBenchFrames) {
        s_frame = 0;
        s_pose++;
        if (s_pose >= s_poseCount) {
            s_pose = s_poseCount - 1;
            g_srBenchDoneFlag = 1;
        } else if (s_parsed[s_pose].stage != s_loadedStage) {
            if (!loadStage(s_parsed[s_pose].stage)) {
                s_ok = false;
                g_srBenchOk = 0;
                return false;
            }
        }
    }
    return true;
}

}  // namespace sr
