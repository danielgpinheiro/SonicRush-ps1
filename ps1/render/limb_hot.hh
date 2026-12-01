/* P06 WP2: one limb's transformed vertices, shared by the C reference and the assembly path. */
#pragma once
#include <stdint.h>

struct SrLimbRec {
    int32_t sxy;
    int32_t sz;
};

extern "C" void srLimbTransform(SrLimbRec *out, const uint8_t *vertices, unsigned count);
extern "C" int srFaceClip(const SrLimbRec *records, const uint8_t *indices, unsigned count);
