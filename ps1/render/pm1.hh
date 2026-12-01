/* P06: one GTE .pm1 model and its baked walk matrices (tools/ps1/model_bench.py). */
#pragma once
#include <stdint.h>
namespace psyqo { class CDRomDevice; class GPU; }
namespace sr {
bool pm1Load(const uint8_t *image, uint32_t size);
void pm1SetVramBase(uint16_t pageX0, uint16_t pageY0, uint16_t pageCols, uint16_t clutY0);
void pm1Upload();
unsigned pm1Models();
void pm1Select(unsigned model);
void pm1DrawModel(unsigned model, unsigned frame, int screenX, int screenY, int z);
void pm1Draw(unsigned frame, int screenX, int screenY, int z);
}
