/*
 * P04 console acceptance: an RPAK pack in RAM, uploaded to VRAM and read back.
 *
 * The probe is the pack's own contract, not a copy of it: it reads the section directory and the VRAM table from the
 * image, verifies the pack CRC and every directory CRC, uploads each table entry with GP0(A0h), reads the rectangle
 * back with GP0(C0h), compares the bytes and keeps the CRC of the character page. Compiled only with PAK=1.
 */
#pragma once

#include <stdint.h>

#include "srbuild.h"

#if SR_TEST_PAK

extern volatile uint32_t g_srPakBytes, g_srPakSections, g_srPakCrc, g_srPakVramCrc, g_srPakClutCrc;
extern volatile uint32_t g_srPakMismatch;

/* `image` must hold the whole pack; `scratch` is at least the largest VRAM rectangle (64 KiB). */
bool srPakProbe(const uint8_t *image, uint32_t size, uint8_t *scratch, uint32_t scratchBytes);

#endif
