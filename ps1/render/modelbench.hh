#pragma once
#include <stdint.h>
namespace psyqo { class CDRomDevice; class GPU; }
namespace sr {
bool modelBenchLoad(const uint8_t *ftb, uint32_t files, psyqo::CDRomDevice *cd);
void modelBenchUpload();
bool modelBenchStart(const uint8_t *ftb, uint32_t files, psyqo::CDRomDevice *cd);
bool modelBenchFrame();
}
