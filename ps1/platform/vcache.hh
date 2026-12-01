/* P08 WP2: Spare-VRAM L2 Cache (x=896..1023, y=256..511 = 64 KiB, 16 x 4 KiB slots). */
#pragma once
#include <stdint.h>

namespace sr {

constexpr unsigned kVcacheSlots = 16;
constexpr uint32_t kVcacheSlotBytes = 4096;

/* Upload <= 4096 bytes (multiple of 4) into spare VRAM slot [0..15]. */
bool vcachePut(unsigned slot, const void *src, uint32_t bytes);

/* Read back <= 4096 bytes (multiple of 4) from spare VRAM slot [0..15] via GP0(C0h). */
bool vcacheGet(unsigned slot, void *dst, uint32_t bytes);

/* Boot self-test: round-trip a 4 KiB pattern through slot 15 and verify CRC-32. */
bool vcacheSelfTest();

}  // namespace sr
