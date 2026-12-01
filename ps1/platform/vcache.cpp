/* P08 WP2: Spare-VRAM L2 Cache via GP0(A0h) upload and GP0(C0h) readback. */
#include "platform/vcache.hh"

#include <psyqo/gpu.hh>
#include <psyqo/hardware/gpu.hh>
#include "gpu_chain.hh"

extern psyqo::GPU *g_ps1GPU;

namespace sr {

namespace {
/* Spare VRAM band: x=896..1023 (128 halfwords = 256 B/row), y=256..511 (256 rows = 64 KiB).
 * Each 4 KiB slot is 64 halfwords wide x 32 rows tall (2 columns x 8 rows = 16 slots). */
inline void slotRect(unsigned slot, int16_t &x, int16_t &y) {
    x = (int16_t)(896u + (slot & 1u) * 64u);
    y = (int16_t)(256u + (slot >> 1) * 32u);
}

inline void waitGpuReady() {
    while ((psyqo::Hardware::GPU::Ctrl & (1u << 26)) == 0) {
    }
}
inline void waitGpuReadReady() {
    while ((psyqo::Hardware::GPU::Ctrl & (1u << 27)) == 0) {
    }
}
}  // namespace

bool vcachePut(unsigned slot, const void *src, uint32_t bytes) {
    if (slot >= kVcacheSlots || !src || bytes == 0 || bytes > kVcacheSlotBytes || (bytes & 3u) || !g_ps1GPU)
        return false;
    chainWait();
    int16_t x, y;
    slotRect(slot, x, y);
    const int16_t h = (int16_t)((bytes + 127u) / 128u);
    g_ps1GPU->uploadToVRAM(reinterpret_cast<const uint16_t *>(src),
                           {.pos = {{.x = x, .y = y}}, .size = {{.w = 64, .h = h}}});
    waitGpuReady();
    return true;
}

bool vcacheGet(unsigned slot, void *dst, uint32_t bytes) {
    if (slot >= kVcacheSlots || !dst || bytes == 0 || bytes > kVcacheSlotBytes || (bytes & 3u)) return false;
    chainWait();
    waitGpuReady();
    int16_t x, y;
    slotRect(slot, x, y);
    const uint16_t h = (uint16_t)((bytes + 127u) / 128u);
    /* GP1(04h) = 0 (DMA off) so GPUREAD is CPU-polled cleanly. */
    psyqo::Hardware::GPU::Ctrl = 0x04000000u;
    psyqo::Hardware::GPU::Data = 0xC0000000u;
    psyqo::Hardware::GPU::Data = ((uint32_t)(uint16_t)y << 16) | (uint32_t)(uint16_t)x;
    psyqo::Hardware::GPU::Data = ((uint32_t)h << 16) | 64u;
    waitGpuReadReady();
    uint32_t *out = reinterpret_cast<uint32_t *>(dst);
    const uint32_t totalWords = (uint32_t)h * 32u;
    const uint32_t wantWords = bytes >> 2;
    for (uint32_t i = 0; i < totalWords; i++) {
        uint32_t w = psyqo::Hardware::GPU::Data;
        if (i < wantWords) out[i] = w;
    }
    return true;
}

bool vcacheSelfTest() {
    uint32_t tx[256], rx[256];
    for (uint32_t i = 0; i < 256; i++) tx[i] = 0xA5000000u ^ (i * 2654435761u);
    if (!vcachePut(kVcacheSlots - 1, tx, sizeof(tx))) return false;
    for (uint32_t i = 0; i < 256; i++) rx[i] = 0;
    if (!vcacheGet(kVcacheSlots - 1, rx, sizeof(rx))) return false;
    for (uint32_t i = 0; i < 256; i++)
        if (rx[i] != tx[i]) return false;
    return true;
}

}  // namespace sr
