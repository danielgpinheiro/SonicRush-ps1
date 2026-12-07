/* P12: Extra Boss (Egg Salamander, stage 26) PS1 GTE renderer + sprite/trail/camera runtime.
 * Compiled into .bossexovl alongside boss_extra*.c (zero .bss in SRUSH.EXE, zero soft-float). */
#pragma GCC optimize("O2")
#include <stdint.h>
#include <string.h>
#include "gpu_chain.hh"
#include "render/boss_ps1.hh"
#include "render/ps1_spr.hh"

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
            /* ZEXD is ~72 KiB; load once into PackArena (merged Pack+Pool has 220 KiB spare!) */
            uint8_t *buf = static_cast<uint8_t *>(sr::bossPs1ArenaAlloc(76u * 1024u));
            if (buf && sr::bossPakReadTailSec("ZEXD", buf, 76u * 1024u, &s_zexSz)) {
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
void ex_vsbg_load(void) {}
void ex_vsbg_free(void) {}
void ex_draw_shutdown(void) {
    ex_draw_reset();
    memset(s_cb, 0, sizeof(s_cb));
    s_zexBuf = nullptr;
    s_zexSz = 0;
    s_exHeapHead = nullptr;
}

void ex_draw_frame(int list) {
    if (list != 0) return;

    /* 1. Smooth cosmic nebula backdrop gradient + scrolling starfield (matching zex.bbg space dimension) */
    static constexpr uint32_t kBgBands[8] = {
        0x1C0810u, 0x280E18u, 0x3A1424u, 0x4E1C32u,
        0x481A2Eu, 0x361222u, 0x240C16u, 0x18060Eu
    };
    for (int b = 0; b < 8; b++)
        sr::ps1SprTileFlat(1000, 0, b * 30, 320, 30, kBgBands[b], false);
    static uint32_t s_starTick = 0;
    s_starTick++;
    for (int s = 0; s < 18; s++) {
        const int sx = (int)((32000u + (uint32_t)s * 53u - s_starTick * (uint32_t)(1 + (s & 3))) % 320u);
        const int sy = (s * 41 + 17) % 240;
        const uint32_t col = (s & 1) ? 0xFFE0C0u : 0xC0D0FFu;
        sr::ps1SprTileFlat(998, sx, sy, (s & 3) == 0 ? 2 : 1, 1, col, false);
    }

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
     * HUD sprites (ex_fix_moji) draw crisp 1:1 inside NTSC safe bounds (y in [12, 226] of 320x224
     * visible scanlines y=8..231, matching normal-stage ui_hud_layout(1, 16, 12, 304, 228)). */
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
                psy = 12 + q.y;
            } else {
                psx = 12 + q.x;
                psy = 34 + q.y;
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

    /* 5. Master brightness fade overlay (white/black flash) */
    const s16 br = g_ex.bright_main;
    if (br != 0) {
        const uint32_t mag = (uint32_t)(br < 0 ? -br : br);
        if (mag >= 14) {
            sr::ps1SprTileFlat(1, 0, 0, 320, 240, br > 0 ? 0xffffffu : 0x000000u, false);
        } else {
            const uint32_t v = (mag * 16u) > 255u ? 255u : (mag * 16u);
            sr::ps1SprTileFlat(1, 0, 0, 320, 240, br > 0 ? ((v << 16) | (v << 8) | v) : 0x000000u, true);
        }
    }
}

}  // extern "C"
