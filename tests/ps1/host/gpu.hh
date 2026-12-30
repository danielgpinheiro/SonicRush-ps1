/* A drawing list and a small GPU for the tests: chainPrim() records packets, gpuRun() draws them in the console's order
 * (high buckets first; in a bucket, the last one queued first) and keeps for every screen pixel which texel it shows. */
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <vector>
#include "gpu_chain.hh"

struct Packet { int z; std::vector<uint32_t> w; };
struct Pixel { bool drawn, textured, semi; uint16_t page, u, v, clut; uint32_t col; int abr; };
static std::vector<Packet *> g_list;
static Pixel g_px[256][320];
static uint16_t g_vram[512][1024];
static int g_hits[256][320];     /* how many packets drew the pixel */
static std::vector<Packet *> g_order;

#define CHECK(c, ...) do { if (!(c)) { printf(__VA_ARGS__); printf(" [%s]\n", #c); exit(1); } } while (0)

namespace sr {
int g_srViewH = 240, g_srViewRow = -24;
uint32_t *chainPrim(unsigned n, int z) {
    CHECK(z >= 0 && z < 1024, "bucket %d", z);
    g_list.push_back(new Packet{z, std::vector<uint32_t>(n, 0xdeadbeefu)});
    return g_list.back()->w.data();
}
/* a span as in ps1/gpu_chain.cpp: the header of its first packet, then the words, with a header at each cut() */
ChainSpan chainSpanBegin(unsigned n, int z) {
    ChainSpan s{};
    s.node = chainPrim(n + 1, z);
    s.data = s.node + 1;
    s.frag = g_list.back();
    s.max = n;
    return s;
}
/* the headers are taken out again: the GPU sees the commands of all the span's packets one after the other */
void chainSpanEnd(ChainSpan &s, unsigned used) {
    CHECK(used <= s.max, "span of %u words, %u used", s.max, used);
    *s.node = (uint32_t)(s.data + used - s.node - 1) << 24;
    std::vector<uint32_t> &w = ((Packet *)s.frag)->w, out;
    for (unsigned at = 0; at <= used;) {
        const unsigned n = w[at] >> 24;
        CHECK(n <= kNodeWords, "REG-179: a packet of %u words", n);
        CHECK(at + 1 + n <= used + 1, "a packet of %u words at %u of %u", n, at, used);
        out.insert(out.end(), &w[at] + 1, &w[at] + 1 + n);
        at += n + 1;
    }
    w = out;
}
void chainWait() {}
void gpuUploadVram(const uint16_t *d, psyqo::Rect r) {
    CHECK(r.pos.x >= 0 && r.pos.y >= 0 && r.pos.x + r.size.w <= 1024 && r.pos.y + r.size.h <= 512, "upload outside video memory");
    for (int y = 0; y < r.size.h; y++) memcpy(&g_vram[r.pos.y + y][r.pos.x], d + y * r.size.w, r.size.w * 2);
}
}  // namespace sr

static void gpuClear() {
    for (Packet *p : g_list) delete p;
    g_list.clear();
}
static int lo16(uint32_t v) { return (int16_t)v; }

/* one triangle by the GPU's rules: a pixel's top-left corner is sampled, right and bottom edges are left out */
/* GP0(E2h): the texture window, mask and place in steps of 8 */
static uint32_t g_window;
static unsigned windowed(unsigned c, unsigned mask, unsigned at) { return (c & ~(mask * 8)) | (at & mask) * 8; }
static void tri(const int *x, const int *y, const int *u, const int *v, Pixel base) {
    const long area = (long)(x[1] - x[0]) * (y[2] - y[0]) - (long)(x[2] - x[0]) * (y[1] - y[0]);
    if (!area) return;
    int o[3] = {0, 1, 2};
    if (area < 0) std::swap(o[1], o[2]);
    const long A = labs(area);
    for (int py = std::max(0, std::min({y[0], y[1], y[2]})); py < std::min(256, std::max({y[0], y[1], y[2]})); py++)
        for (int px = std::max(0, std::min({x[0], x[1], x[2]})); px < std::min(320, std::max({x[0], x[1], x[2]})); px++) {
            long w[3];
            bool in = true;
            for (int k = 0; k < 3 && in; k++) {
                const int a = o[(k + 1) % 3], b = o[(k + 2) % 3];
                const int dx = x[b] - x[a], dy = y[b] - y[a];
                w[k] = (long)dx * (py - y[a]) - (long)dy * (px - x[a]);
                const bool topLeft = dy < 0 || (dy == 0 && dx > 0);
                in = w[k] > 0 || (w[k] == 0 && topLeft);
            }
            if (!in) continue;
            long su = 0, sv = 0;
            for (int k = 0; k < 3; k++) { su += w[k] * u[o[k]]; sv += w[k] * v[o[k]]; }
            Pixel p = base;
            p.u = (uint16_t)windowed((su / A) & 255, g_window & 31, g_window >> 10 & 31);
            p.v = (uint16_t)windowed((sv / A) & 255, g_window >> 5 & 31, g_window >> 15 & 31);
            g_px[py][px] = p;
            g_hits[py][px]++;
        }
}
static void rect(int x, int y, int w, int h, int u, int v, Pixel base) {
    for (int py = std::max(0, y); py < std::min(256, y + h); py++)
        for (int px = std::max(0, x); px < std::min(320, x + w); px++) {
            Pixel p = base;
            p.u = (uint16_t)((u + px - x) & 255);
            p.v = (uint16_t)((v + py - y) & 255);
            g_px[py][px] = p;
            g_hits[py][px]++;
        }
}
static void gpuRun() {
    memset(g_px, 0, sizeof g_px);
    memset(g_hits, 0, sizeof g_hits);
    g_order.assign(g_list.rbegin(), g_list.rend());
    std::stable_sort(g_order.begin(), g_order.end(), [](Packet *a, Packet *b) { return a->z > b->z; });
    unsigned page = 0;
    g_window = 0;
    for (Packet *p : g_order) {
        const uint32_t *w = p->w.data(), *end = w + p->w.size();
        while (w < end) {
            const unsigned op = *w >> 24;
            Pixel b{};
            b.drawn = true;
            b.semi = op & 2;
            b.col = *w & 0xffffff;
            if (op == 0xE1) { page = *w++ & 0x1ff; continue; }
            if (op == 0xE2) { g_window = *w++ & 0xfffff; continue; }
            if (op == 0) { w++; continue; }
            if ((op & 0xE0) == 0x20) {
                CHECK(!(op & 0x10), "gouraud packet %02x is not in this GPU", op);
                const bool tex = op & 4;
                const int n = op & 8 ? 4 : 3;
                int x[4], y[4], u[4] = {}, v[4] = {};
                w++;
                for (int k = 0; k < n; k++) {
                    CHECK(w < end, "packet %02x cut short", op);
                    x[k] = lo16(*w); y[k] = lo16(*w++ >> 16);
                    if (!tex) continue;
                    u[k] = *w & 255; v[k] = *w >> 8 & 255;
                    if (k == 0) b.clut = *w >> 16;
                    if (k == 1) page = (page & ~0x1ffu) | (*w >> 16 & 0x1ff);
                    w++;
                }
                b.textured = tex; b.page = page; b.abr = page >> 5 & 3;
                tri(x, y, u, v, b);
                if (n == 4) { int o[3] = {1, 3, 2}, X[3], Y[3], U[3], V[3];
                    for (int k = 0; k < 3; k++) { X[k] = x[o[k]]; Y[k] = y[o[k]]; U[k] = u[o[k]]; V[k] = v[o[k]]; }
                    tri(X, Y, U, V, b); }
                continue;
            }
            CHECK((op & 0xE0) == 0x60, "unknown command %02x", op);
            const bool tex = op & 4;
            const int size = op >> 3 & 3, x = lo16(w[1]), y = lo16(w[1] >> 16);
            w += 2;
            int u = 0, v = 0;
            b.textured = tex; b.page = page; b.abr = page >> 5 & 3;
            if (tex) { u = *w & 255; v = *w >> 8 & 255; b.clut = *w++ >> 16; }
            int ww = size == 1 ? 1 : size == 2 ? 8 : 16, hh = ww;
            if (!size) { ww = *w & 0x3ff; hh = *w++ >> 16 & 0x1ff; }
            CHECK(w <= end, "packet %02x cut short", op);
            rect(x, y, ww, hh, u, v, b);
        }
    }
}
