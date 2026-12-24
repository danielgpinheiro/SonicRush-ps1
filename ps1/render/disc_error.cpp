/* REG-094: see disc_error.hh. */
#include "render/disc_error.hh"

#include <stdint.h>

#include <psyqo/gpu.hh>
#include <psyqo/hardware/gpu.hh>
#include <psyqo/xprintf.h>

#include "srbuild.h"

#include "gpu_chain.hh"
#include "platform/cdread.hh"
#include "platform/pad.hh"
#include "render/loading.hh"

extern psyqo::GPU *g_ps1GPU;
extern PS1Pad *g_ps1Pad;

extern "C" {
volatile uint32_t g_srDiscErrors, g_srDiscErrorShown;
}

namespace sr {
namespace {

/* 5 x 7, bit 4 the left column: A-Z, 0-9 */
constexpr uint8_t kFont[36][7] = {
    {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}, /* A */
    {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E}, /* B */
    {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}, /* C */
    {0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E}, /* D */
    {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}, /* E */
    {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10}, /* F */
    {0x0E, 0x11, 0x10, 0x17, 0x13, 0x11, 0x0F}, /* G */
    {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}, /* H */
    {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}, /* I */
    {0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C}, /* J */
    {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}, /* K */
    {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F}, /* L */
    {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}, /* M */
    {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11}, /* N */
    {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}, /* O */
    {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10}, /* P */
    {0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D}, /* Q */
    {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11}, /* R */
    {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}, /* S */
    {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}, /* T */
    {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}, /* U */
    {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04}, /* V */
    {0x11, 0x11, 0x11, 0x15, 0x15, 0x15, 0x0A}, /* W */
    {0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11}, /* X */
    {0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04}, /* Y */
    {0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F}, /* Z */
    {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}, /* 0 */
    {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E}, /* 1 */
    {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}, /* 2 */
    {0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E}, /* 3 */
    {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}, /* 4 */
    {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E}, /* 5 */
    {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}, /* 6 */
    {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08}, /* 7 */
    {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}, /* 8 */
    {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C}, /* 9 */
};
constexpr uint8_t kDot[7] = {0, 0, 0, 0, 0, 0x0c, 0x0c};
constexpr uint8_t kSpace[7] = {};
constexpr uint16_t kBack = 0x2400, kWhite = 0x7fff, kYellow = 0x1f7f; /* 5:5:5, red lowest */

inline uint32_t now() { return *const_cast<const volatile uint32_t *>(&psyqoFrameCounter); }
inline uint32_t stat() { return psyqo::Hardware::GPU::Ctrl; }
inline void gp0(uint32_t w) {
    while (!(stat() & 0x10000000u)) {
    }
    psyqo::Hardware::GPU::Data = w;
}

const uint8_t *glyph(char c) {
    if (c >= 'a' && c <= 'z') c = (char)(c - 32);
    if (c >= 'A' && c <= 'Z') return kFont[c - 'A'];
    if (c >= '0' && c <= '9') return kFont[26 + c - '0'];
    return c == '.' ? kDot : kSpace;
}

/* both framebuffers: which one is shown does not matter */
void clear(uint32_t bgr) {
    for (unsigned y = 0; y <= 256; y += 256) {
        gp0(0x02000000u | bgr);
        gp0(y << 16);
        gp0(240u << 16 | 320u);
    }
}

void line(unsigned y, const char *s, uint16_t ink) {
    unsigned n = 0;
    while (s[n]) n++;
    for (unsigned i = 0; i < n; i++) {
        const uint8_t *g = glyph(s[i]);
        for (unsigned fb = 0; fb <= 256; fb += 256) {
            gp0(0xa0000000u);
            gp0((fb + y) << 16 | (160 - n * 4 + i * 8));
            gp0(7u << 16 | 8u);
            for (unsigned r = 0; r < 7; r++)
                for (unsigned x = 0; x < 8; x += 2) {
                    const uint32_t a = x < 5 && (g[r] & (0x10u >> x)) ? ink : kBack;
                    const uint32_t b = x < 4 && (g[r] & (0x08u >> x)) ? ink : kBack;
                    gp0(b << 16 | a);
                }
        }
    }
}

void show(const char *what, const char *file, const char *help, const char *help2) {
    chainWait();
    loadingForget();
    clear(0x480000);
    line(84, "DISC ERROR", kYellow);
    line(108, what, kWhite);
    if (file) line(120, file, kWhite);
    line(144, help, kWhite);
    if (help2) line(156, help2, kWhite);
    g_srDiscErrors = g_srDiscErrors + 1;
    g_srDiscErrorShown = 1;
}

[[noreturn]] void stop() {
    for (;;) now();
}

}  // namespace

void discReadError(bool canRetry) {
    printf("SRUSH disc error: a read failed, %s\n", canRetry ? "waiting for START" : "the drive does not answer");
    show("THE DISC CANNOT BE READ.", nullptr, canRetry ? "CHECK THE DISC AND CLOSE THE LID." : "TURN THE CONSOLE OFF AND ON.",
         canRetry ? "THEN PRESS START." : nullptr);
    if (!canRetry) stop();
    const uint32_t from = now();
    /* looked at once a vertical blank, and only what lasts counts: the poll writes the pad's words piece by piece */
    uint32_t last = from;
    for (unsigned up = 0, down = 0; up < 4 || down < 4;) {
        const uint32_t t = now();
        if (t == last) continue;
        last = t;
        __asm__ volatile("" ::: "memory"); /* the poll runs in an interrupt */
        const bool on = g_ps1Pad && g_ps1Pad->isPadConnected(PS1Pad::Pad::Pad1a) &&
                        g_ps1Pad->isButtonPressed(PS1Pad::Pad::Pad1a, PS1Pad::Button::Start);
        if (up < 4) up = on ? 0 : up + 1; /* first let go: START may be held from before */
        else down = on ? down + 1 : 0;
#if SR_DEBUG_OVERLAY || SR_TEST
        if (g_srCdRetryTest && now() - from > g_srCdRetryTest) break;
#endif
    }
    clear(0);
    g_srDiscErrorShown = 0;
}

void discFileMissing(const char *file) {
    printf("SRUSH disc error: %s is not on the disc\n", file);
    show("A FILE IS MISSING ON THIS DISC.", file, "THE DISC WAS NOT MADE CORRECTLY.", nullptr);
    stop();
}

}  // namespace sr
