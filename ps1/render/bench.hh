/*
 * P05: the stage renderer benchmark.  A small POSES.BIN on the test disc carries 3 stages x 20 P01 camera poses;
 * each pose is held for a few frames, the 2D build time is histogrammed, and the chain CRC of the first frame is
 * kept for the STAGE_ASM=1 / STAGE_ASM=0 comparison.  The harness reads the block through the linker map.
 */
#pragma once

#include <stdint.h>

namespace psyqo {
class CDRomDevice;
class GPU;
}  // namespace psyqo

namespace sr {

constexpr unsigned kBenchPoses = 60;
constexpr unsigned kBenchFrames = 45;
constexpr unsigned kBenchHistBins = 256;

bool benchStart(const uint8_t *ftb, uint32_t files, psyqo::CDRomDevice *cd, psyqo::GPU *gpu);
bool benchBuildFrame();
bool benchActive();
unsigned benchPoseCount();
unsigned benchDone();

extern volatile uint32_t g_srBenchPose, g_srBenchDoneFlag, g_srBenchPoseCount, g_srBenchPoseFrame;
extern volatile uint32_t g_srBenchStage, g_srBenchCamX, g_srBenchCamY;
extern volatile uint32_t g_srBenchHist[kBenchPoses][kBenchHistBins];
extern volatile uint32_t g_srBenchChainCrc[kBenchPoses];
extern volatile uint32_t g_srBenchMax, g_srBenchPrims, g_srBenchWords, g_srBenchOverflows;
extern volatile uint32_t g_srBenchOk;


}  // namespace sr
