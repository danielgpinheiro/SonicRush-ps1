/* P12: Extra Boss (Egg Salamander, stage 26) PS1 GTE renderer + sprite/trail/camera runtime.
 * Compiled into .bossexovl alongside boss_extra*.c (zero .bss in SRUSH.EXE, zero soft-float). */
#pragma GCC optimize("O2")
#include <stdint.h>
#include <string.h>
#include "gpu_chain.hh"
#include "render/boss_ps1.hh"
#include "render/ps1_spr.hh"
#include "platform/cdread.hh"

extern "C" {
#include "boss/boss_extra_int.h"
}

namespace {

using namespace sr;

constexpr int kExMaxItems = 64;
constexpr int kExMaxSpr = 160;
constexpr int kExMaxTrail = 24;

struct Ps1ExDrawItem {
    const BossModel *m;
    dcm_mtx_t mtx;
    int offaxis;
    fx32 fr[4];
    int slot;
    u8 vis[DCM_MAX_JOINTS];
    int has_vis;
};

struct Ps1ExSprItem {
    const ExSprRes *res;
    s16 image;
    int32_t x, y;
    int32_t sx, sy; /* Q12 */
    u32 flags;
};

struct Ps1ExTrailQuad {
    fx32 v[4][3]; /* Q12 DS px */
    u32 bgr;
};

static Ps1ExDrawItem s_items[kExMaxItems];
static int s_nitems = 0;
static Ps1ExSprItem s_spr[kExMaxSpr];
static int s_nspr = 0;
static Ps1ExTrailQuad s_trail[kExMaxTrail];
static int s_ntrail = 0, s_trailSlot = 0;
static struct { const BossModel *m; void (*fn)(BossModel *); } s_cb[8];
static uint8_t *s_zexBuf = nullptr;
static uint32_t s_zexSz = 0;

static void applyExCamera(int slot, int offaxis, const fx32 *fr) {
    if (!data_ov001_0231f080) return;
    int effSlot = (slot == 1 || slot == 2) ? 3 : slot;
    int32_t eye[3], at[3], up[3];
    int32_t fovy, nearFx;
    if (effSlot == 3) {
        const ExCamSlot *a = &data_ov001_0231f080[1], *b = &data_ov001_0231f080[2];
        for (int i = 0; i < 3; i++) {
            eye[i] = (a->unk14[i] + a->unk38[i] + b->unk14[i] + b->unk38[i]) >> 1;
            at[i]  = (a->unk20[i] + a->unk38[i] + b->unk20[i] + b->unk38[i]) >> 1;
            up[i]  = a->unk2C[i];
        }
        fovy = 0x2400;
        nearFx = a->unk4;
        offaxis = 0;
    } else {
        const ExCamSlot *p = &data_ov001_0231f080[effSlot];
        for (int i = 0; i < 3; i++) {
            eye[i] = p->unk14[i] + p->unk38[i];
            at[i]  = p->unk20[i] + p->unk38[i];
            up[i]  = p->unk2C[i];
        }
        fovy = p->unk0;
        nearFx = p->unk4;
    }
    bossCamSetExplicit(eye, at, up, fovy, offaxis, fr, nearFx);
}

static u16 exLerpRgb555(u16 a, u16 b, s32 n, s32 i) {
    s32 r0 = a & 31, g0 = (a >> 5) & 31, b0 = (a >> 10) & 31;
    s32 r1 = b & 31, g1 = (b >> 5) & 31, b1 = (b >> 10) & 31;
    if (n <= 0) return a;
    return (u16)((r0 + (r1 - r0) * i / n) |
                 ((g0 + (g1 - g0) * i / n) << 5) |
                 ((b0 + (b1 - b0) * i / n) << 10));
}

static const char *sprIdForRes(const ExSprRes *r) {
    if (!r) return nullptr;
    if (r == &data_ov001_0231f320) return "ex_fix_moji";
    if (r == &gExtraBossRingSprite) return "itm_ring";
    if (r == &g_ex_vs_sprites) return "ex_vs";
    return nullptr;
}

static inline uint32_t xy(int x, int y);

/* ---- the sky (zex.bbg) and the VS panel: tools/ps1/pack_boss.py extra_sky / extra_vs, both at the size they are shown.
 * VRAM: the sky's rows 0..255 (320 texels, 8 bits) from (704,256), its rows 256..319 from (864,256) in two halves of
 * 160 texels, one above the other; under them (864,384) the VS sheet of the character who plays; the two palettes in
 * rows 496 and 497, the stage's own in an act. */
constexpr int kSkyW = 320, kSkyH = 320;
constexpr uint32_t kSkyClut = (496u << 6) << 16, kVsClut = (497u << 6) << 16;
constexpr uint32_t kPage704 = 0xE1000000u | 11u | 16u | 128u, kPage832 = 0xE1000000u | 13u | 16u | 128u; /* 8 bits */
constexpr int kVsU = 64, kVsV = 128, kVsX = 80, kVsY = 42, kVsW = 160, kVsH = 70;

struct VsSpr { uint8_t u, v, w, h; int8_t x, y; uint8_t pad[2]; };
struct VsSheet {          /* VSSH, one a character */
    VsSpr spr[3];         /* "VS", the player's name, the enemy's */
    uint8_t pad[8];
    uint16_t clut[256];
    uint8_t px[160 * 128];
};
static_assert(sizeof(VsSheet) == 32 + 512 + 20480, "tools/ps1/pack_boss.py extra_vs");
static VsSheet *s_vs = nullptr;
static int s_vsShown = -1;   /* whose sheet is in VRAM */

static bool skyLoad() {
    uint32_t lba, sz;
    uint8_t *buf = sr::chainBorrow(40960);
    if (!buf || !sr::bossPakTailAt("ZEXT", &lba, &sz) || sz != 102400) return false;
    for (int i = 0; i < 3; i++) {
        if (!sr_cdReadBlocking(lba + (uint32_t)i * 20u, i < 2 ? 20 : 10, buf)) return false;
        sr::gpuUploadVram(reinterpret_cast<const uint16_t *>(buf),
                          {.pos = {{.x = (int16_t)(i < 2 ? 704 : 864), .y = (int16_t)(i == 1 ? 384 : 256)}},
                           .size = {{.w = (int16_t)(i < 2 ? 160 : 80), .h = 128}}});
    }
    return true;
}

/* 1:1 pieces of one texture page, three to a packet (kNodeWords) */
struct Run {
    uint32_t w[13];
    unsigned n;
    uint32_t page;
    int z;
    void flush() {
        uint32_t *p = n > 1 ? sr::chainPrim(n, z) : nullptr;
        if (p) memcpy(p, w, n * 4);
        n = 1;
    }
    void add(int x, int y, int u, int v, int cx, int cy, uint32_t clut) {
        if (n + 4 > sizeof(w) / 4) flush();
        w[0] = page;
        w[n] = 0x65000000u;
        w[n + 1] = xy(x, y);
        w[n + 2] = clut | (uint32_t)v << 8 | (uint32_t)u;
        w[n + 3] = xy(cx, cy);
        n += 4;
    }
    /* `len` texels from u, their first at screen x of a picture that comes again after 320 */
    void wrapped(int x, int y, int u, int v, int len, int h) {
        for (; x < 320; x += kSkyW) {
            const int a = x < 0 ? -x : 0, b = x + len > 320 ? 320 - x : len;
            if (b > a) add(x + a, y, u + a, v, b - a, h, kSkyClut);
        }
    }
};
static Run s_run[2];

/* BG1: every line moves by itself (the DS's HDMA wave), the whole by vofs; behind everything */
__attribute__((noinline)) static void drawSky(int z) {
    ExBgWork *b = data_ov001_0231f54c;
    /* shown from ExtraBoss_StartBattle on (DISPCNT 0x1300): the title card has its own */
    if (!gExtraBossWork || !b || !s_zexBuf || gExtraBossWork->unk8->fn == ExtraBoss_Main) return;
    if (b->pal_dirty) {     /* 12 times a second, in the list: the picture before keeps its colours */
        b->pal_dirty = 0;
        for (unsigned at = 0; at < 192; at += 24) {     /* 24 colours a packet (kNodeWords) */
            uint32_t *p = sr::chainPrim(3 + 12, z + 1);
            if (!p) {
                b->pal_dirty = 1;
                break;
            }
            p[0] = 0xA0000000u;
            p[1] = 496u << 16 | at;
            p[2] = 1u << 16 | 24u;
            uint16_t *c = reinterpret_cast<uint16_t *>(p + 3);
            for (unsigned i = at; i < at + 24; i++) {
                const uint16_t v = b->pal[i & 15 ? i : 0];
                *c++ = v ? v : 0x8000u;     /* 0 is clear on the PS1 */
            }
        }
    }
    const s16 *hofs = b->unk5AC[b->unkB2C];
    s_run[0].page = kPage704; s_run[1].page = kPage832;
    s_run[0].n = s_run[1].n = 1;
    s_run[0].z = s_run[1].z = z;
    const int top = ((b->vofs & 255) * 5) >> 2;
    int y0 = 0, o0 = 0, r0 = 0;
    for (int y = 0; y <= 240; y++) {
        int o = -1, r = 0;
        if (y < 240) {
            const int l = y * 4 / 5, f = y * 4 % 5;
            o = (hofs[l] * (5 - f) + hofs[l < 191 ? l + 1 : l] * f) >> 2;     /* x 5/4 */
            o %= kSkyW;
            if (o < 0) o += kSkyW;
            r = y + top;
            if (r >= kSkyH) r -= kSkyH;
            if (y && o == o0 && r && r != 256) continue;
        }
        if (y) {
            const int h = y - y0;
            if (r0 < 256) {
                s_run[0].wrapped(-o0, y0, 0, r0, 256, h);
                s_run[1].wrapped(256 - o0, y0, 0, r0, 64, h);
            } else {
                s_run[1].wrapped(-o0, y0, 64, r0 - 256, 160, h);
                s_run[1].wrapped(160 - o0, y0, 64, r0 - 192, 160, h);
            }
        }
        y0 = y; o0 = o; r0 = r;
    }
    s_run[0].flush();
    s_run[1].flush();
}

/* The VS panel, the DS's sub screen of the round's start (boss_extra_draw.c ex_dc_cutin): it opens, the portraits slide
 * in, the names and "VS" come, 60 frames later it fades in 16. */
constexpr int vsRow(int dsRow) { return ((dsRow - 40) * 5 + 4) >> 3; }     /* DS rows 40..152 -> 0..70 */

__attribute__((noinline)) static void drawVs(int z) {
    const ExSubWork *s = data_ov001_0231f5a8;
    if (!s || !s->drawn || !s_vs || !g_ex_vs_sprites.loaded) return;
    const int alpha = s->cutin_t < 60 ? 255 : 255 - (s->cutin_t - 60) * 16;
    if (alpha <= 0) return;
    /* the nearest the GPU has: whole, half (B/2 + F/2), a quarter (B + F/4) */
    const uint32_t semi = alpha >= 0xd8 ? 0u : 0x02000000u, abr = alpha < 0x60 ? 3u << 5 : 0u;
    const VsSheet &sh = s_vs[s->bg & 1];
    if (s_vsShown != (s->bg & 1)) {
        s_vsShown = s->bg & 1;
        sr::gpuUploadVram(reinterpret_cast<const uint16_t *>(sh.px),
                          {.pos = {{.x = 864, .y = 384}}, .size = {{.w = 80, .h = 128}}});
        sr::gpuUploadVram(sh.clut, {.pos = {{.x = 0, .y = 497}}, .size = {{.w = 256, .h = 1}}});
    }
    int y0 = 0, y1 = kVsH;
    if (s->win[12] & 1) {      /* window 0: the band that opens */
        if (vsRow(s->win[5]) > y0) y0 = vsRow(s->win[5]);
        if (vsRow(s->win[4]) < y1) y1 = vsRow(s->win[4]);
    }
    if (y1 > y0) {
        /* colour 0 of the portraits: half black */
        if (!abr) sr::ps1SprTileFlat(z, kVsX, kVsY + y0, kVsW, y1 - y0, 0, true, 0);
        Run &r = s_run[0];
        r.page = kPage832 | abr;
        r.z = z - 1;
        r.n = 1;
        const auto band = [&](int top, int rows, int x, int u, int v, int w) {
            const int a = top < y0 ? y0 - top : 0, b = top + rows > y1 ? y1 - top : rows;
            if (b > a && w > 0) {
                r.add(kVsX + x, kVsY + top + a, kVsU + u, kVsV + v + a, w, b - a, kVsClut);
                r.w[r.n - 4] |= semi;
            }
        };
        const auto slide = [](int d) { return d < 0 ? 0 : d > 128 ? 80 : (d * 5) >> 3; };
        const s16 *h = s->unk2D8[s->unk5DE & 1];
        const int up = slide((h[0x3a] & 0x1ff) - 0x80), down = slide(h[0x5c] & 0x1ff);
        band(0, 11, 0, 0, 0, kVsW);
        band(11, 20, 0, up, 30, kVsW - up);
        band(11, 20, kVsW - up, 0, 70, up);
        band(31, 1, 0, 0, 11, kVsW);
        band(32, 20, 0, down, 50, kVsW - down);
        band(32, 20, kVsW - down, 80, 70, down);
        band(52, 18, 0, 0, 12, kVsW);
        r.flush();
    }
    for (int i = 0; i < 3; i++) {
        const uint32_t flag = i ? 1u : 2u;
        if (!(s->unk0 & flag) && !s->unk4[i ? 2 : 4]) continue;
        const ExSprite &o = s->unk98[i == 0 ? 4 : (s->bg & 1) + (i == 2 ? 2 : 0)];
        const VsSpr &q = sh.spr[i];
        const int sx = i ? 0x1000 : s->text_scale, sy = i ? ((s->unk0 & 1) ? 0x1000 : s->name_scale) : s->text_scale;
        const int x = kVsX + ((o.x * 5 + 4) >> 3) + ((q.x * sx) >> 12), y = kVsY + vsRow(o.y) + ((q.y * sy) >> 12);
        const int w = (q.w * sx) >> 12, h = (q.h * sy) >> 12;
        uint32_t *p = w > 0 && h > 0 ? sr::chainPrim(9, z - 2) : nullptr;
        if (!p) continue;
        const uint32_t u0 = kVsU + q.u, v0 = kVsV + q.v, u1 = u0 + q.w, v1 = v0 + q.h;
        p[0] = 0x2D000000u | semi;
        p[1] = xy(x, y);         p[2] = kVsClut | v0 << 8 | u0;
        p[3] = xy(x + w, y);     p[4] = ((kPage832 & 0x9Fu) | abr) << 16 | v0 << 8 | u1;
        p[5] = xy(x, y + h);     p[6] = v1 << 8 | u0;
        p[7] = xy(x + w, y + h); p[8] = v1 << 8 | u1;
    }
}

static inline uint32_t xy(int x, int y) {
    return ((uint32_t)(uint16_t)(int16_t)y << 16) | (uint32_t)(uint16_t)(int16_t)x;
}

}  // namespace

extern "C" {

/* Dedicated 64 KiB free-list allocator for Extra Boss (in merged Pack+Pool arena, 220 KiB spare). */
struct ExHeapHdr { uint32_t size; uint8_t used; uint8_t pad[3]; ExHeapHdr *next; };
static ExHeapHdr *s_exHeapHead = nullptr;

static void exHeapInit() {
    if (s_exHeapHead) return;
    constexpr uint32_t kExHeapSz = 64u * 1024u;
    uint8_t *mem = static_cast<uint8_t *>(sr::bossPs1ArenaAlloc(kExHeapSz));
    if (!mem) return;
    s_exHeapHead = reinterpret_cast<ExHeapHdr *>(mem);
    s_exHeapHead->size = kExHeapSz - (uint32_t)sizeof(ExHeapHdr);
    s_exHeapHead->used = 0;
    s_exHeapHead->next = nullptr;
}

void *ex_ps1_calloc(u32 n, u32 sz) {
    exHeapInit();
    uint32_t want = (n * sz + 7u) & ~7u;
    if (want == 0) want = 8;
    for (ExHeapHdr *b = s_exHeapHead; b; b = b->next) {
        if (!b->used && b->size >= want) {
            if (b->size >= want + sizeof(ExHeapHdr) + 16u) {
                auto *nb = reinterpret_cast<ExHeapHdr *>(reinterpret_cast<uint8_t *>(b + 1) + want);
                nb->size = b->size - want - (uint32_t)sizeof(ExHeapHdr);
                nb->used = 0;
                nb->next = b->next;
                b->size = want;
                b->next = nb;
            }
            b->used = 1;
            void *ret = b + 1;
            memset(ret, 0, want);
            return ret;
        }
    }
    return nullptr;
}

void ex_ps1_free(void *p) {
    if (!p || !s_exHeapHead) return;
    ExHeapHdr *b = reinterpret_cast<ExHeapHdr *>(p) - 1;
    b->used = 0;
    /* Coalesce adjacent free blocks */
    for (ExHeapHdr *c = s_exHeapHead; c && c->next; ) {
        if (!c->used && !c->next->used) {
            c->size += (uint32_t)sizeof(ExHeapHdr) + c->next->size;
            c->next = c->next->next;
        } else {
            c = c->next;
        }
    }
}

const void *ex_ps1_file_lookup(const char *rel, u32 *n) {
    if (!rel || !n) return nullptr;
    *n = 0;
    if (strcmp(rel, "bossex.bin") == 0) {
        return sr::bossPakFindResidentSec("BDAT", n);
    }
    if (strcmp(rel, "zex.bin") == 0) {
        if (!s_zexBuf) {
            /* the header and the palettes; the picture goes to VRAM (skyLoad) */
            uint8_t *buf = static_cast<uint8_t *>(sr::bossPs1ArenaAlloc(10u * 1024u));
            if (buf && sr::bossPakReadTailSec("ZEXD", buf, 10u * 1024u, &s_zexSz) && skyLoad()) {
                s_zexBuf = buf;
            }
        }
        if (s_zexBuf) { *n = s_zexSz; return s_zexBuf; }
        return nullptr;
    }
    /* Sprite frames.bin live in BSPR.PAK VFS0! */
    uint8_t *p = nullptr;
    uint32_t sz = 0;
    if (ps1_vfs_load(rel, &p, &sz) == 0 && p) {
        *n = sz;
        return p;
    }
    return nullptr;
}

int ex_sprres_load(ExSprRes *r, const char *id) {
    memset(r, 0, sizeof(*r));
    char rel[96];
    /* Build "sprites/<id>/frames.bin" without snprintf bloat */
    strcpy(rel, "sprites/");
    strcat(rel, id);
    strcat(rel, "/frames.bin");
    u32 n = 0;
    const u8 *f = static_cast<const u8 *>(ex_ps1_file_lookup(rel, &n));
    if (!f || n < 20 || memcmp(f, "DSPR", 4) != 0) return -1;
    u16 hdr[6];
    memcpy(hdr, f + 4, 12);
    r->frames = const_cast<u8 *>(f);
    r->n_images = hdr[2];
    r->n_anims = hdr[3];
    r->n_frames = hdr[4];
    memcpy(&r->page_w, f + 16, 2);
    memcpy(&r->page_h, f + 18, 2);
    r->images = reinterpret_cast<const ExSprImage *>(f + 16 + 4 * hdr[1]);
    r->anims = reinterpret_cast<const ExSprAnim *>(reinterpret_cast<const u8 *>(r->images) + 16 * r->n_images);
    r->frametab = reinterpret_cast<const u16 *>(reinterpret_cast<const u8 *>(r->anims) + 12 * r->n_anims);
    r->loaded = 1;
    return 0;
}

void ex_sprres_free(ExSprRes *r) { memset(r, 0, sizeof(*r)); }

void ex_sprite_init(ExSprite *s, const ExSprRes *res, u16 anim, u32 flags) {
    memset(s, 0, sizeof(*s));
    s->res = res;
    s->speed = 0x10;
    s->flags = flags & ~0x4000u;
    s->frame = -1;
    s->anim = anim;
    s->cur_image = -1;
    s->sx = s->sy = 0x1000;
}

static void exSpriteEnterFrame(ExSprite *s) {
    const ExSprRes *r = s->res;
    if (!r || !r->loaded || s->anim >= r->n_anims) {
        s->cur_image = -1;
        s->wait = 0x7fffffff;
        return;
    }
    const ExSprAnim *a = &r->anims[s->anim];
    s->frame++;
    if (s->frame >= a->frame_count) {
        if (a->next_anim >= 0 && a->next_anim < r->n_anims && a->loop_frame < 0) {
            s->anim = (u16)a->next_anim;
            a = &r->anims[s->anim];
            s->frame = 0;
        } else {
            s->frame = a->loop_frame >= 0 ? a->loop_frame : 0;
        }
    }
    if (a->frame_count == 0) {
        s->cur_image = -1;
        s->wait = 0x7fffffff;
        return;
    }
    const u16 *fr = &r->frametab[(a->first_frame + s->frame) * 2];
    s->cur_image = fr[0] == 0xffff ? -1 : (s16)fr[0];
    s->wait = (s32)fr[1] << 4;
    s->frameNo = (u16)(s->frame + 1);
    s->frameCount = a->frame_count;
}

void ex_sprite_process(ExSprite *s) {
    if (s->flags & 1) return;
    s->flags &= ~2u;
    if (s->wait > 0) {
        s->wait -= s->speed;
        if (s->wait > 0) return;
        if (s->frameNo == s->frameCount) {
            s->flags |= 2;
            if (!(s->flags & 4)) {
                s->flags |= 1;
                return;
            }
        }
    }
    exSpriteEnterFrame(s);
}

void ex_draw_reset(void) {
    s_nitems = 0;
    s_nspr = 0;
    s_ntrail = 0;
}

void ex_set_node_callback(BossModel *m, void (*fn)(BossModel *)) {
    int fr = -1;
    for (int i = 0; i < 8; i++) {
        if (s_cb[i].m == m) {
            s_cb[i].fn = fn;
            if (!fn) s_cb[i].m = nullptr;
            return;
        }
        if (!s_cb[i].m && fr < 0) fr = i;
    }
    if (fn && fr >= 0) { s_cb[fr].m = m; s_cb[fr].fn = fn; }
}

int ex_model_index(const BossModel *m) {
    for (int i = 0; i < 5; i++)
        if (m->res == &g_ex_bsex[i]) return i;
    return -1;
}

void ex_get_slot_mtx(int slot, ExMtx43 *out) {
    const dcm_mtx_t *m = &g_boss_mtx_slot[slot & 31];
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 3; c++)
            out->m[r * 3 + c] = boss_mtx_fx(m, r, c);
}

void ex_draw_model_fx(BossModel *m, int offaxis, const fx32 fr[4]) {
    if (!m || !m->res || !m->res->loaded) return;
    boss_model_pose(m, NULL);
    for (int i = 0; i < 8; i++)
        if (s_cb[i].m == m && s_cb[i].fn) s_cb[i].fn(m);
    int i;
    for (i = 0; i < s_nitems; i++)
        if (s_items[i].m == m) break;
    if (i == s_nitems) {
        if (s_nitems >= kExMaxItems) return;
        s_nitems++;
    }
    Ps1ExDrawItem *it = &s_items[i];
    it->m = m;
    it->mtx = m->mdl_mtx;
    it->offaxis = offaxis;
    if (offaxis && fr) memcpy(it->fr, fr, sizeof(it->fr));
    it->slot = gExtraBossWork ? gExtraBossWork->unk4 : 0;
    it->has_vis = 0;
    if (m->anm[4] && m->anm[4]->res && m->anm[4]->res->loaded) {
        boss_ps1_visibility(m->anm[4], &m->res->mdl, it->vis);
        it->has_vis = 1;
    }
}

void ex_draw_trail(const ExObj *p) {
    const ExTrailWork *s = (const ExTrailWork *)p->unk1DC;
    if (!s || s->unk2A8 <= 0 || !s->unk2A4) return;
    const s32 ox = s->unk2A4->b[0] + data_ov001_0231f524;
    const s32 oy = s->unk2A4->b[1] + data_ov001_0231f520;
    const s32 dx = p->unk30 - ox;
    const s32 dy = p->unk34 - oy;
    const ExTrailNode *cur = s->unk2A4;
    const ExTrailNode *nx = cur->prev;
    const s32 n = s->unk2A8;
    s_trailSlot = gExtraBossWork ? gExtraBossWork->unk4 : 0;
    for (s32 i = 0; i < n && s_ntrail < kExMaxTrail && nx; i++) {
        const fx32 *v[4] = { cur->b, cur->a, nx->b, nx->a };
        Ps1ExTrailQuad *q = &s_trail[s_ntrail++];
        const u16 col = exLerpRgb555(s->unk2B0, s->unk2B2, n, i);
        for (int j = 0; j < 4; j++) {
            const s32 X = ((data_ov001_0231f524 + dx + v[j][0]) >> 12) << 12;
            const s32 Y = -(((data_ov001_0231f520 + dy + v[j][1]) >> 12) << 12);
            q->v[j][0] = X + (ox - 0x10000);
            q->v[j][1] = Y - (oy - 0x4000);
            q->v[j][2] = 0x1000;
        }
        const uint32_t r = (uint32_t)(col & 31) * 255u / 31u;
        const uint32_t g = (uint32_t)((col >> 5) & 31) * 255u / 31u;
        const uint32_t b = (uint32_t)((col >> 10) & 31) * 255u / 31u;
        q->bgr = (b << 16) | (g << 8) | r;
        cur = nx;
        nx = nx->prev;
    }
}

static void queueSpr(const ExSprite *s, s32 sx, s32 sy) {
    if (!s || !s->res || s->cur_image < 0 || s_nspr >= kExMaxSpr) return;
    Ps1ExSprItem *q = &s_spr[s_nspr++];
    q->res = s->res;
    q->image = s->cur_image;
    q->x = s->x;
    q->y = s->y;
    q->sx = sx;
    q->sy = sy;
    q->flags = s->flags;
}

void ex_sprite_draw(const ExSprite *s) { queueSpr(s, 0x1000, 0x1000); }
void ex_sprite_draw_rs(const ExSprite *s, s32 sx, s32 sy, u16 rot) { (void)rot; queueSpr(s, sx, sy); }
void ex_hud_sprite(const ExSprite *s) { ex_sprite_draw(s); }
void ex_camera(int slot, dcm_camera_t *out) { (void)slot; if (out) memset(out, 0, sizeof(*out)); }
void ex_vsbg_load(void) {
    constexpr uint32_t kBytes = (2u * sizeof(VsSheet) + 2047u) & ~2047u;
    s_vsShown = -1;
    if (!s_vs) s_vs = static_cast<VsSheet *>(sr::bossPs1ArenaAlloc(kBytes));
    if (s_vs && !sr::bossPakReadTailSec("VSSH", reinterpret_cast<uint8_t *>(s_vs), kBytes, nullptr)) s_vs = nullptr;
}
void ex_vsbg_free(void) { s_vs = nullptr; }     /* the arena goes with the stage */
void ex_draw_shutdown(void) {
    ex_draw_reset();
    memset(s_cb, 0, sizeof(s_cb));
    s_zexBuf = nullptr;
    s_zexSz = 0;
    s_exHeapHead = nullptr;
}

void ex_draw_frame(int list) {
    if (list != 0) return;

    /* 1. The sky */
    drawSky(1000);

    /* 2. Queued 3D models (Super Sonic / Burning Blaze, Egg Salamander body/hands/weapons, meteors, beams) */
    for (int i = 0; i < s_nitems; i++) {
        const Ps1ExDrawItem &it = s_items[i];
        applyExCamera(it.slot, it.offaxis, it.offaxis ? it.fr : nullptr);
        boss_ps1_model_draw_ex(it.m, it.m->palette, &it.mtx, it.has_vis ? it.vis : nullptr, 0);
    }

    /* 3. Player flight energy trail quads (semi-transparent POLY_F4) */
    if (s_ntrail > 0) {
        applyExCamera(s_trailSlot, 0, nullptr);
        for (int i = 0; i < s_ntrail; i++) {
            int sx[4], sy[4], otz = 300;
            bool ok = true;
            for (int k = 0; k < 4; k++) {
                int ztmp = 300;
                if (!sr::bossCamProject(s_trail[i].v[k][0], s_trail[i].v[k][1], s_trail[i].v[k][2],
                                        &sx[k], &sy[k], &ztmp, nullptr)) {
                    ok = false; break;
                }
                if (k == 0) otz = ztmp;
            }
            if (!ok) continue;
            uint32_t *p = sr::chainPrim(5, otz);
            if (!p) break;
            p[0] = 0x2A000000u | (s_trail[i].bgr & 0xFFFFFFu);
            p[1] = xy(sx[0], sy[0]);
            p[2] = xy(sx[1], sy[1]);
            p[3] = xy(sx[2], sy[2]);
            p[4] = xy(sx[3], sy[3]);
        }
    }

    /* 4. Extra Boss HUD & 2D rings.
     * Playfield rings (itm_ring) scale 5/4 (256x192 -> 320x240) to stay locked to the 3D arena.
     * HUD sprites (ex_fix_moji) draw crisp 1:1 inside NTSC safe bounds (y in [20, 220] of 320x224
     * visible scanlines y=8..231, matching normal-stage core.cpp kHudY0 / kHudY1). */
    for (int i = 0; i < s_nspr; i++) {
        const Ps1ExSprItem &q = s_spr[i];
        const char *bid = sprIdForRes(q.res);
        if (!bid || q.image < 0 || q.image >= q.res->n_images) continue;
        const ExSprImage &im = q.res->images[q.image];
        int psx, psy;
        int32_t scx, scy;
        if (q.res == &data_ov001_0231f320) {
            scx = q.sx;
            scy = q.sy;
            if (q.y < 96) {
                psx = (q.x >= 70 ? 32 : 12) + q.x;
                psy = 20 + q.y;
            } else {
                psx = 12 + q.x;
                psy = 26 + q.y;
            }
        } else {
            psx = (q.x * 5) >> 2;
            psy = (q.y * 5) >> 2;
            scx = (q.sx * 5) >> 2;
            scy = (q.sy * 5) >> 2;
        }
        sr::ps1SprDrawByName(bid, q.image, psx, psy, im.ox, im.oy, scx, scy,
                             15, (q.flags & 0x80u) != 0, false, 0x808080u);
    }

    /* 5. The VS panel, over the HUD and under the pause menu */
    drawVs(14);

    /* 6. Master brightness fade overlay (white/black flash) */
    sr::ps1SprMasterBright(1, g_ex.bright_main);
}

}  // extern "C"
