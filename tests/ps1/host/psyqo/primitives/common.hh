/* host stand-in for psyqo's Rect and GPU: just what the renderer files under test use */
#pragma once
#include <stdint.h>
namespace psyqo {
union Vertex { struct { int16_t x, y; }; uint32_t packed; };
union Size { struct { int16_t w, h; }; uint32_t packed; };
struct Rect { Vertex pos; Size size; };
struct GPU { int getParity() { return 0; } };
}
