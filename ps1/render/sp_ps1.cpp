/*
 * P13: SPECIAL.OVL's PS1 backend for the Special Stage modules (dreamcast/game/special): heap, files, 2D.
 *
 *  - files: SP.PAK is an archive (tools/ps1/pack_special.py): sector 0 indexes the files by the FNV-1a of their name.
 *    The stage's 3D pack goes to sp3d_ps1.cpp; the language's 2D pack is read once, its pages and CLUTs go to VRAM and
 *    its image tables stay (8 KiB). No CD during the stage.
 *  - drawing: the game records commands in its draw task as on the Dreamcast (sp_draw.c there); special_draw() turns
 *    them into primitives. The layout is the Dreamcast's 640 x 480 one at half size: the DS touch screen x 1.25, the
 *    top screen's HUD x 0.75 at the edges, the results card over all.
 *  - brightness, exactly: a colour faded to white (fog, the 3D fade quad, the master brightness) is c * (1 - a) + a:
 *    every primitive is drawn with its texture colour scaled by 1 - a, then one additive rectangle adds a. To black: the
 *    scale alone.
 * docs/ports/sonic-rush/execution/p13-special-stages.md.
 */
#include "render/sp_ps1.hh"

#include <psyqo/gpu.hh>
#include <psyqo/xprintf.h>
#include <string.h>

#include "gpu_chain.hh"
#include "platform/cdread.hh"
#include "platform/perf.hh"
#include "render/gte_mtx.hh"
#include "render/ovl2d.hh"
#include "render/sp3d_ps1.hh"
#include "game/vs_ps1.hh"
#include "srbuild.h"

extern "C" {
#include "special/sp_internal.h"
#if SR_DEBUG_OVERLAY
#include "special/sp_debug.h"
#endif
/* sound (sound/sound.h, sound/snd_nns.h, engine/audio.h) */
int sound_load_bank(const char *sdat);
void sound_stop_all(void);
void Sound_PlaySeqArc(void *handle, uint32_t arc, uint32_t id);
void NNS_SndPlayerStopSeqBySeqArcIdx(int32_t arc, int32_t index, int32_t fade);
int audio_music_play(const char *path, uint32_t loop_start, uint32_t loop_end);
void audio_music_stop(void);
void sr_heapSpill(int on);
void sr_heapSpillExtra(int i, void *base, void *end);
void ps1_audio_set_temp_heap(void *(*alloc)(uint32_t), void (*release)(void *));
extern int g_sp_fog;
extern sp_hudf g_sp_hud_palf;
extern int g_sp_layer_main[4], g_sp_layer_sub[4];
int g_input_deadzone = 24;   /* PS1Pad::stickX */
int g_sp_light_mode;
u8 *g_sp_host_fb;
}
#undef malloc
#undef calloc
#undef free

namespace {

/* ============================================================================ heap: first fit, coalescing */
struct HeapBlk {
    uint32_t size; /* payload bytes (8-byte aligned), bit 0 = used */
    HeapBlk *next, *prev;
};
constexpr uint32_t kHdrSz = (sizeof(HeapBlk) + 7u) & ~7u;
HeapBlk *s_heapHead;
uint32_t s_heapUsed, s_heapPeak, s_heapFails;

void heapInit(uint8_t *base, uint32_t bytes) {
    const uintptr_t a0 = ((uintptr_t)base + 7u) & ~7u, a1 = (uintptr_t)(base + bytes) & ~7u;
    s_heapUsed = s_heapPeak = s_heapFails = 0;
    s_heapHead = reinterpret_cast<HeapBlk *>(a0);
    s_heapHead->size = (uint32_t)(a1 - a0 - kHdrSz) & ~7u;
    s_heapHead->next = s_heapHead->prev = nullptr;
}
void *heapTake(HeapBlk *b) {
    b->size |= 1u;
    s_heapUsed += b->size & ~1u;
    if (s_heapUsed > s_heapPeak) s_heapPeak = s_heapUsed;
    return reinterpret_cast<uint8_t *>(b) + kHdrSz;
}
void *heapAlloc(uint32_t req, bool high) {
    const uint32_t need = ((req ? req : 8u) + 7u) & ~7u;
    HeapBlk *b = s_heapHead;
    if (high)
        while (b && b->next) b = b->next;
    for (; b; b = high ? b->prev : b->next) {
        if ((b->size & 1u) || b->size < need) continue;
        if (b->size >= need + kHdrSz + 16u) {
            const uint32_t first = high ? b->size - need - kHdrSz : need;
            HeapBlk *nb = reinterpret_cast<HeapBlk *>(reinterpret_cast<uint8_t *>(b) + kHdrSz + first);
            nb->size = b->size - first - kHdrSz;
            nb->prev = b;
            nb->next = b->next;
            if (nb->next) nb->next->prev = nb;
            b->next = nb;
            b->size = first;
            if (high) b = nb;
        }
        return heapTake(b);
    }
    s_heapFails++;
    printf("special: heap full (%u B asked, %u used)\n", (unsigned)req, (unsigned)s_heapUsed);
    return nullptr;
}
void join(HeapBlk *a) {   /* a and the block after it, both free */
    HeapBlk *n = a->next;
    if (!n || ((a->size | n->size) & 1u)) return;
    a->size += kHdrSz + n->size;
    a->next = n->next;
    if (a->next) a->next->prev = a;
}
void heapFree(void *p) {
    if (!p) return;
    HeapBlk *b = reinterpret_cast<HeapBlk *>(static_cast<uint8_t *>(p) - kHdrSz);
    if (!(b->size & 1u)) return;
    b->size &= ~1u;
    s_heapUsed -= b->size;
    join(b);
    if (b->prev) join(b->prev);
}

/* ============================================================================ SP.PAK */
uint32_t s_pakLba;
struct Toc { uint32_t hash, sector, size; } *s_toc;
uint32_t s_ntoc;

const Toc *find(const char *name) {
    uint32_t h = 0x811c9dc5u;
    for (const char *c = name; *c; c++) h = (h ^ (uint8_t)*c) * 0x01000193u;
    for (uint32_t i = 0; i < s_ntoc; i++)
        if (s_toc[i].hash == h) return &s_toc[i];
    return nullptr;
}
bool openPak() {
    uint32_t size = 0;
    if (!sr_ftbNeed("SP.PAK", &s_pakLba, &size)) return false;
    uint8_t *sec = static_cast<uint8_t *>(heapAlloc(2048, false));
    if (!sec || !sr_cdReadBlocking(s_pakLba, 1, sec) || memcmp(sec, "SRVF", 4)) return false;
    s_ntoc = *reinterpret_cast<uint32_t *>(sec + 4);
    s_toc = reinterpret_cast<Toc *>(sec + 12);
    return s_ntoc <= (2048u - 12u) / 12u;
}

/* ============================================================================ the 2D pack */
/* an image record of the tables: SpDsprImage's place, other fields (pack_special.py) */
static_assert(sizeof(Sp3dSprite) == sizeof(SpDsprImage), "2D image records");
struct Pic { uint16_t x, y, w, h, pad, row; };
uint8_t *s_2d;            /* resident part */
constexpr int kWhiteX = 304, kWhiteY = 245;   /* a CLUT of white: a sprite's shape in one colour */

inline const Pic *pics() { return reinterpret_cast<const Pic *>(s_2d + 36); }
inline const uint16_t *logo() { return reinterpret_cast<const uint16_t *>(s_2d + 24); }

bool load2d(int lang, uint8_t *scratch) {
    static const char kLang[6][4] = {"jpn", "eng", "fra", "deu", "ita", "spa"};
    char name[24] = "special/2d/eng.sps";
    memcpy(name + 11, kLang[lang >= 0 && lang < 6 ? lang : 1], 3);
    const Toc *t = find(name);
    if (!t) return false;
    const uint32_t lba = s_pakLba + t->sector;
    if (!sr_cdReadBlocking(lba, 1, scratch) || memcmp(scratch, "SPS2", 4)) return false;
    uint32_t hd[5];
    memcpy(hd, scratch + 4, sizeof(hd));
    uint16_t xy[24], rows[32];
    if (hd[1] > 12 || hd[2] > 32) return false;
    memcpy(xy, scratch + 24, hd[1] * 4);
    memcpy(rows, scratch + 24 + hd[1] * 4, hd[2] * 2);
    s_2d = static_cast<uint8_t *>(heapAlloc((hd[0] + 2047u) & ~2047u, false));
    if (!s_2d || !sr_cdReadBlocking(lba + 1, (hd[0] + 2047u) >> 11, s_2d)) return false;
    uint16_t px[12], py[12];
    for (uint32_t p = 0; p < hd[1]; p++) {
        px[p] = xy[p * 2];
        py[p] = xy[p * 2 + 1];
    }
    if (!sr::cdPagesToVram(lba + hd[3], hd[1], scratch, px, py)) return false;
    if (!sr_cdReadBlocking(lba + hd[4], (hd[2] * 640u + 2047u) >> 11, scratch)) return false;
    for (uint32_t r = 0; r < hd[2]; r++)
        vramUploadSync(reinterpret_cast<uint16_t *>(scratch + r * 640u), 0, rows[r], 320, 1);
    alignas(4) uint16_t white[16];
    white[0] = 0;
    for (int i = 1; i < 16; i++) white[i] = 0xffff;
    vramUploadSync(white, kWhiteX, kWhiteY, 16, 1);
    return true;
}

/* ============================================================================ commands */
enum { C_MODEL, C_SPR3D, C_SPR2D, C_FADE, C_BAR };
enum : uint8_t { G_MAIN, G_RINGS, G_EMERALDS, G_BAR, G_CARD };
struct Cmd {
    uint8_t kind, group, light, facing;
    uint16_t prio;
    int16_t image;
    const void *src;        /* SpModel, SpSprRes */
    uint32_t flags;
    union {
        int32_t world[12];
        struct { int32_t x, y, sx, sy, f; } s;
        struct { int32_t a, b, f; } v;
    };
};
constexpr int kMaxCmds = 256;
Cmd s_cmd[kMaxCmds];
int s_ncmd, s_cmdMax, s_2dMax;
int s_2dFirst;        /* the first command that is not of the 3D scene: the HUD records after it */
uint32_t s_kinds;     /* the kinds recorded, bit = kind */
uint32_t *s_chainBuf;
constexpr uint32_t kChainWords = 14848u;

Cmd *newCmd(int kind, bool all = true) {
    if (s_ncmd >= kMaxCmds) return nullptr;
    Cmd *c = &s_cmd[s_ncmd++];
    if (all) memset(c, 0, sizeof(*c));
    else c->group = c->facing = 0, c->prio = 0, c->flags = 0, c->image = 0;   /* the caller writes the rest */
    if (kind != C_MODEL && kind != C_SPR3D && s_2dFirst > s_ncmd - 1) s_2dFirst = s_ncmd - 1;
    s_kinds |= 1u << kind;
    c->kind = (uint8_t)kind;
    if (s_ncmd > s_cmdMax) s_cmdMax = s_ncmd;
    return c;
}
/* the model's node commands, bit = command */
inline uint32_t opMask(const SpModel *m) {
    uint32_t r = 0;
    for (int i = 0; i < 8 && m->cb[i]; i++) r |= 1u << (m->cb[i] & 31);
    return r;
}

/* ============================================================================ 2D */
#if SR_DEBUG_OVERLAY
bool s_dbgPlayer;   /* SRDEBUG special=stage,quota,1 */
#endif
#if SR_DEBUG_OVERLAY
/* SRDEBUG prof=1: lines a frame (mean of 64): tick, sky, pipe, models, 2D; the GPU's wait after the flip.
 * prof=3: a speed run: no checksum, and the records are kept and printed at the end (both cost most of a frame). */
struct ProfRec { int f; uint32_t v[20]; } s_rec3[124];
int s_nrec3;
void profPrint(const ProfRec &r) {
    const uint32_t *v = r.v;
    printf("sp prof f%d: tick %u/%u sky %u/%u pipe %u/%u mdl %u/%u 2d %u/%u gpu %u/%u words %u prims %u faces %u split %u cmds %u build %u/%u slow %u\n",
           r.f, (unsigned)v[0], (unsigned)v[1], (unsigned)v[2], (unsigned)v[3], (unsigned)v[4], (unsigned)v[5],
           (unsigned)v[6], (unsigned)v[7], (unsigned)v[8], (unsigned)v[9], (unsigned)v[10], (unsigned)v[11],
           (unsigned)v[12], (unsigned)v[13], (unsigned)v[14], (unsigned)v[15], (unsigned)v[16], (unsigned)v[17],
           (unsigned)v[18], (unsigned)v[19]);
}
void profDump() {
    for (int i = 0; i < s_nrec3; i++) profPrint(s_rec3[i]);
    s_nrec3 = 0;
}
uint32_t s_prof[6], s_profMax[6], s_profN, s_profBuild, s_profBuildMax, s_profSlow;
struct Prof {
    int k;
    uint16_t t;
    explicit Prof(int i) : k(i), t(sr::lines()) {}
    ~Prof() {
        const uint32_t d = (uint16_t)(sr::lines() - t);
        s_prof[k] += d;
        if (d > s_profMax[k]) s_profMax[k] = d;
    }
};
void profFrame() {
    const uint32_t bl = g_srPerf[sr::kPfBuildLines];   /* the frame before this one, whole */
    s_profBuild += bl;
    if (bl > s_profBuildMax) s_profBuildMax = bl;
    s_prof[5] += g_srPerf[sr::kPfGpuTail];
    if (g_srPerf[sr::kPfGpuTail] > s_profMax[5]) s_profMax[5] = g_srPerf[sr::kPfGpuTail];
    if (++s_profN < 64) return;
    if (sr::g_srVsProf) {
        ProfRec r;
        r.f = gSpecialStageWork ? (int)gSpecialStageWork->timer : -1;
        for (int i = 0; i < 6; i++) {
            r.v[i * 2] = s_prof[i] / 64;
            r.v[i * 2 + 1] = s_profMax[i];
        }
        r.v[12] = g_srPerf[sr::kPfChainWords];
        r.v[13] = g_srPerf[sr::kPfPrims];
        r.v[14] = g_sp3dFaces;
        r.v[15] = g_sp3dSplit;
        r.v[16] = (uint32_t)s_ncmd;
        r.v[17] = s_profBuild / 64;
        r.v[18] = s_profBuildMax;
        r.v[19] = g_srPerf[sr::kPfSlow] - s_profSlow;
        if (sr::g_srVsProf == 3) {
            s_rec3[s_nrec3++] = r;
            if (s_nrec3 == 124) profDump();
        } else {
            profPrint(r);
        }
    }
    s_profBuild = s_profBuildMax = 0;
    s_profSlow = g_srPerf[sr::kPfSlow];
    for (int i = 0; i < 6; i++) s_prof[i] = s_profMax[i] = 0;
    s_profN = 0;
}
#define PROF(k) Prof prof_##k(k)
#else
#define PROF(k)
#endif

int s_z;           /* the next 2D bucket: back to front from 119 down (3D from 120) */
int s_t2, s_t3;    /* texture colour of the 2D and of the 3D, 0x80 = 1.0 */

inline int nextOt() { return s_z > 1 ? s_z-- : 1; }
inline uint32_t grey(int t) { return (uint32_t)(t | t << 8 | t << 16); }

/* an image over [x0,x1) x [y0,y1) in Q8 pixels; abr -1: opaque */
void quad(int ot, int32_t x0, int32_t y0, int32_t x1, int32_t y1, const Sp3dSprite &im, uint32_t flags, uint32_t rgb,
          int abr, int clut = -1) {
    const int px0 = (x0 + 128) >> 8, px1 = (x1 + 128) >> 8, py0 = (y0 + 128) >> 8, py1 = (y1 + 128) >> 8;
    if (px1 <= 0 || px0 >= 320 || py1 <= 0 || py0 >= 240 || px1 <= px0 || py1 <= py0) return;
    if (abr < 0 && (px1 - px0) * (py1 - py0) >= 2048 && (px1 - px0 != im.w || py1 - py0 != im.h)) { /* no lines: REG-165 */
        const int32_t u = im.u << 8, v = (im.v & 255) << 8, uw = im.w << 8, vh = im.h << 8;
        const bool fx = (flags & 0x80) != 0, fy = (flags & 0x100) != 0;
        emitTexturedQuad(ot, x0, y0, x1 - x0, y1 - y0, fx ? u + uw : u, fy ? v + vh : v, fx ? u : u + uw, fy ? v : v + vh,
                         (uint16_t)((im.tpage & 15) * 64), (uint16_t)((im.tpage & 16) << 4), (im.tpage & 0x80) != 0,
                         clut >= 0 ? (uint32_t)clut : im.clut, 0xFFFFFFFFu, rgb);
        return;
    }
    unsigned u0 = im.u, u1 = im.u + im.w, v0 = im.v, v1 = im.v + im.h;
    if (u1 > 255) u1 = 255;
    if (v1 > 255) v1 = 255;
    if (flags & 0x80) { const unsigned t = u0; u0 = u1; u1 = t; }
    if (flags & 0x100) { const unsigned t = v0; v0 = v1; v1 = t; }
    uint32_t *p = sr::chainPrim(9, ot);
    if (!p) return;
    p[0] = (abr >= 0 ? 0x2E000000u : 0x2C000000u) | rgb;
    p[1] = packXY(px0, py0); p[2] = (uint32_t)(clut >= 0 ? clut : im.clut) << 16 | v0 << 8 | u0;
    p[3] = packXY(px1, py0); p[4] = (uint32_t)(im.tpage | (abr > 0 ? abr << 5 : 0)) << 16 | v0 << 8 | u1;
    p[5] = packXY(px0, py1); p[6] = v1 << 8 | u0;
    p[7] = packXY(px1, py1); p[8] = v1 << 8 | u1;
}
/* + (r, g, b) over the screen */
void addWhite(int ot, int v) {
    if (v <= 0) return;
    uint32_t *p = sr::chainPrim(4, ot);
    if (!p) return;
    p[0] = 0xE1000020u;
    p[1] = 0x62000000u | grey(v > 255 ? 255 : v);
    p[2] = 0;
    p[3] = 320u | 240u << 16;
}
void rect(int x0, int y0, int x1, int y1, uint32_t rgb) { emitFlatRect(nextOt(), x0, y0, x1, y1, 0xff000000u | rgb); }
void dim() { emitFlatRect(nextOt(), 0, 0, 320, 240, 0x80000000u); }

/* a 256-colour picture of the pack at Q8 screen pixels, colour scaled by tint; abr as quad() */
void picture(int ot, const Pic &pc, int32_t x0, int32_t y0, int32_t w, int32_t h, int tint, int abr) {
    Sp3dSprite im;
    im.tpage = (uint16_t)makeTPage(pc.x, pc.y, 1, 0);
    im.u = 0;
    im.v = pc.y & 255;
    im.w = pc.w;
    im.h = pc.h;
    im.clut = (uint16_t)makeClut(0, pc.row);
    quad(ot, x0, y0, x0 + w, y0 + h, im, 0, grey(tint), abr);
}
/* a BG layer x 1.25 with its scroll, wrapping sideways; res: 1 the intro's backdrop, 2 its caption, 5 / 6 the results' */
void bgLayer(int res, int scrollx, int scrolly, int tint, int abr) {
    const int idx = res == 1 ? 0 : res == 2 ? 1 : res == 5 ? 2 : res == 6 ? 3 : -1;
    if (idx < 0) return;
    const Pic &pc = pics()[idx];
    const int ox = -(scrollx & 255), ot = nextOt();
    for (int k = 0; k < 2; k++) {
        picture(ot, pc, (ox + k * 256) * 320, -scrolly * 320, pc.w * 320, pc.h * 320, tint, abr);
        if (ox == 0) break;
    }
}

int32_t s_barOx, s_barOy;   /* Q8 */
void spriteRect(const Cmd &c, const Sp3dSprite &im, int32_t r[4]) {
    int32_t ox = 0, oy = 0, k = 320, kx = 320;   /* pixels a DS pixel, Q8 */
    switch (c.group) {
    case G_RINGS: ox = -7 * 256; oy = -139 * 128; k = kx = 192; break;
    case G_EMERALDS: ox = 177 * 256; oy = -48 * 256; k = 192; kx = 144; break;
    case G_BAR: ox = s_barOx; oy = s_barOy; k = kx = 192; break;
    default: break;
    }
    const int32_t iox = c.flags & 0x80 ? im.w - im.ox : im.ox, ioy = c.flags & 0x100 ? im.h - im.oy : im.oy;
    const int32_t sx = k * c.s.sx >> 4, sy = k * c.s.sy >> 4;   /* Q16 */
    r[0] = ox + c.s.x * kx - (iox * sx >> 8);
    r[1] = oy + c.s.y * k - (ioy * sy >> 8);
    r[2] = r[0] + (im.w * sx >> 8);
    r[3] = r[1] + (im.h * sy >> 8);
}
inline const Sp3dSprite &image(const void *res, int i) {
    return reinterpret_cast<const Sp3dSprite *>(static_cast<const SpSprRes *>(res)->images)[i];
}
/* the bar at the bottom centre: the extent of its frame (hud spr[8], drawn plain and mirrored) */
void barLayout() {
    int32_t x0 = 0x7fffffff, x1 = -0x7fffffff, y1 = -0x7fffffff;
    for (int i = 0; i < s_ncmd; i++) {
        const Cmd &c = s_cmd[i];
        if (c.kind != C_SPR2D || !c.facing) continue;
        const Sp3dSprite &im = image(c.src, c.image);
        const int32_t a = c.s.x - (c.flags & 0x80 ? im.w - im.ox : im.ox), b = c.s.y - (c.flags & 0x100 ? im.h - im.oy : im.oy) + im.h;
        if (a < x0) x0 = a;
        if (a + im.w > x1) x1 = a + im.w;
        if (b > y1) y1 = b;
    }
    if (x1 > x0) {
        s_barOx = 160 * 256 - (x0 + x1) * 96;
        s_barOy = 235 * 256 - y1 * 192;
    }
}
void sprite2d(const Cmd &c, int bright, int tint, bool faded) {
    const Sp3dSprite &im = image(c.src, c.image);
    int32_t r[4];
    spriteRect(c, im, r);
    const SpObj *pl = gSpecialStageWork ? gSpecialStageWork->unk18 : nullptr;
    /* over the first row of the Trick Spring's targets the bar is see-through */
    const int abr = faded ? 1 : c.group == G_BAR && pl && pl->unk128 ? 0 : -1;
    if (bright > 16) bright = 16;
    const int t = bright > 0 ? tint * (16 - bright) >> 4 : tint;
    if (c.s.f > 0 && gSpecialStageWork) {
        /* OBJ palette slot 8 from the empty emerald's colours to this stage's: c0 (1 - f) + c1 f */
        const SpSprRes *res = static_cast<const SpSprRes *>(c.src);
        const int a = 0x13 + SpecialStage_GetStageIndex();
        const int i2 = a < res->n_anims ? res->frametab[res->anims[a].first_frame * 2] : 0xffff;
        if (i2 != 0xffff) {
            quad(nextOt(), r[0], r[1], r[2], r[3], im, c.flags, grey(t * (4096 - c.s.f) >> 12), abr);
            quad(nextOt(), r[0], r[1], r[2], r[3], image(res, i2), c.flags, grey(t * c.s.f >> 12), 1);
            return;
        }
    }
    quad(nextOt(), r[0], r[1], r[2], r[3], im, c.flags, grey(t), abr);
    /* the top screen's brightness on its sprites alone: their shape in white, added */
    if (bright > 0) quad(nextOt(), r[0], r[1], r[2], r[3], im, c.flags, grey(tint * bright >> 4), 1, (int)makeClut(kWhiteX, kWhiteY));
}

/* ---- the controller's cards (sp_draw.c draw_controller_overlay, at half its size) */
enum { L_CONTROLS, L_MOVE, L_ATTACK, L_TRICK, L_BUTTONS, L_PAUSE, L_BEGIN, L_PAUSED, L_CONTINUE, L_BACK };
const Sp3dSprite *lineImage(int line) {
    const SpSprRes *r = &data_ov001_0231f5c4->spr[4];
    const int a = 70 + line;
    if (!r->loaded || a >= r->n_anims || r->anims[a].frame_count == 0) return nullptr;
    const int i = r->frametab[r->anims[a].first_frame * 2];
    return i >= r->n_images ? nullptr : &image(r, i);
}
void padLine(int line, int y) {
    const Sp3dSprite *im = lineImage(line);
    if (im) quad(nextOt(), (160 * 2 - im->w) * 128, y * 256, (160 * 2 + im->w) * 128, (y + im->h) * 256, *im, 0, grey(s_t2), -1);
}
void padPanel(int x0, int y0, int x1, int y1) {
    const int w = s_t2 * 255 >> 7;
    rect(x0 - 2, y0 - 2, x1 + 2, y1 + 2, grey(w > 255 ? 255 : w));
    rect(x0, y0, x1, y1, 0);
}
void padCard(const uint8_t *lines, int n) {
    int w = 0, h = n * 20 + (n - 1) * 2, y;
    for (int i = 0; i < n; i++) {
        const Sp3dSprite *im = lineImage(lines[i]);
        if (im && im->w > w) w = im->w;
    }
    w += 24;
    y = (240 - h) / 2;
    padPanel(160 - w / 2, y - 8, 160 + w / 2, y + h + 8);
    for (int i = 0; i < n; i++, y += 22) padLine(lines[i], y);
}
void padOverlay() {
    const SpWork *g = gSpecialStageWork;
    const SpHud *h = gSpecialStageHud;
    if (special_paused()) {
        static const uint8_t k[7] = {L_PAUSED, L_MOVE, L_ATTACK, L_TRICK, L_BUTTONS, L_CONTINUE, L_BACK};
        dim();
        padCard(k, g->unk8 & (1u << g->unk4) ? 7 : 6);
    } else if (g->taskC == 0 && g->timer == 0x5c && sp_legend_pending()) {
        static const uint8_t k[7] = {L_CONTROLS, L_MOVE, L_ATTACK, L_TRICK, L_BUTTONS, L_PAUSE, L_BEGIN};
        dim();
        padCard(k, 7);
    } else if (g->taskC == 1 && h && sp_hint_pending() && h->unkBD4 < 0 && h->unkAE0 >= 0x17c && h->unkAE0 < 0x258) {
        const Sp3dSprite *im = lineImage(L_MOVE);
        const int w = (im ? im->w : 0) + 12;
        padPanel(160 - w / 2, 124, 160 + w / 2, 150);
        padLine(L_MOVE, 127);
    }
}

Sp3dAnim slot(const SpModel *m, int k) {
    Sp3dAnim a = {nullptr, 0, 0};
    const SpAnmObj *o = m->anm[k];
    if (o && o->res && o->res->loaded) a = {o->res->bytes, o->idx, (int)(o->frame >> 12)};
    return a;
}

/* the sprites from command i on, up to the next model; returns the command after them */
__attribute__((noinline, optimize("O2"), section(".text.spRing"))) int spriteRun(int i) {
    PROF(3);
    sr::ChainFast cf;
    sr::chainFastBegin(cf);
    for (; i < s_ncmd; i++) {
        const Cmd &c = s_cmd[i];
        if (c.kind != C_SPR3D) break;
        const SpModel *m = static_cast<const SpModel *>(c.src);
        const SpSprRes *res = m->spr.res;
        if (c.image < 0 || !res || !res->loaded) continue;
        const Sp3dSprite &im = image(res, c.image);
        if (c.light) sp3d_sprite_view(im, c.world, c.facing, c.world[6], c.world[7], (c.flags & 0x80) != 0, cf);
        else sp3d_sprite(im, c.world, c.facing, m->scale[0], m->scale[1], (c.flags & 0x80) != 0, cf);
    }
    g_sp3dFaces += cf.prims;
    sr::chainFastEnd(cf);
    return i;
}

void draw3d() {
    int32_t view[12];
    memcpy(view, &g_sp_view, sizeof(view));
    const int32_t sn = g_sp_proj[0] ? g_sp_proj[0] : 1;
    sp3d_begin(view, 120 * g_sp_proj[1] / sn, s_t3);
    for (int i = 0; i < s_ncmd; i++) {
        const Cmd &c = s_cmd[i];
        if (c.kind == C_SPR3D) {
            i = spriteRun(i) - 1;
        } else if (c.kind == C_MODEL) {
            const SpModel *m = static_cast<const SpModel *>(c.src);
            if (!m->res || !m->res->loaded) continue;
            const SpMap *map = gSpecialStageMap;
            if (map && m == &map->sky) {
                PROF(1);
                sp3d_sky(m->res->bytes, slot(m, 3), m->scale[0]);
            } else if (map && m >= &map->models[0] && m < &map->models[7]) {
                PROF(2);
                sp3d_pipe(m->res->bytes, c.world);
            } else {
                PROF(3);
                Sp3dAnim mat = slot(m, 1);
                if (!mat.res) mat = slot(m, 2);
                sp3d_model(m->res->bytes, slot(m, 0), slot(m, 4), mat, c.world, c.light);
            }
        }
    }
}

/* back to front: the higher OAM priority value first, then the later drawn (OAM: first = front) */
void drawSprites(bool main, int bright, int tint, bool faded) {
    static uint8_t idx[kMaxCmds];
    int n = 0;
    for (int i = s_ncmd - 1; i >= s_2dFirst; i--) {
        if (s_cmd[i].kind != C_SPR2D || (s_cmd[i].group == G_MAIN) != main) continue;
        int k = n++;
        while (k > 0 && s_cmd[idx[k - 1]].prio < s_cmd[i].prio) {
            idx[k] = idx[k - 1];
            k--;
        }
        idx[k] = (uint8_t)i;
    }
    for (int k = 0; k < n; k++) sprite2d(s_cmd[idx[k]], bright, tint, faded);
    if (n > s_2dMax) s_2dMax = n;
}

}  // namespace

void *sp_heap_alloc(uint32_t n) { return heapAlloc(n, false); }
void *sp_heap_alloc_high(uint32_t n) { return heapAlloc(n, true); }
void sp_heap_free(void *p) { heapFree(p); }

extern "C" {

void *ps1_sp_malloc(size_t n) { return heapAlloc((uint32_t)n, false); }
void *ps1_sp_calloc(size_t n, size_t sz) {
    void *p = heapAlloc((uint32_t)(n * sz), false);
    if (p) memset(p, 0, n * sz);
    return p;
}
void ps1_sp_free(void *p) { heapFree(p); }

void *sp_file_load(const char *rel, u32 *size) {
    char name[48] = "special/";
    if (strncmp(rel, "bg/", 3) == 0) return nullptr;   /* the pictures are in VRAM */
    strncpy(name + 8, rel, sizeof(name) - 9);
    const Toc *t = find(name);
    if (!t) {
        printf("special: %s missing\n", rel);
        return nullptr;
    }
    const uint32_t sectors = (t->size + 2047u) >> 11;
    void *p = heapAlloc(sectors << 11, false);
    if (p && !sr_cdReadBlocking(s_pakLba + t->sector, sectors, static_cast<uint8_t *>(p))) {
        heapFree(p);
        return nullptr;
    }
    if (size) *size = t->size;
    return p;
}

int sp_sprres_load(SpSprRes *r, const char *id) {
    memset(r, 0, sizeof(*r));
    /* act__ac_spst, _<lang>, _ann, _efct, _pad, _gmk */
    const char *s = strlen(id) > 12 ? id + 13 : "";
    const int k = !*s ? 0 : !strcmp(s, "ann") ? 2 : !strcmp(s, "efct") ? 3 : !strcmp(s, "pad") ? 4 : !strcmp(s, "gmk") ? 5 : 1;
    const u8 *f = s_2d + reinterpret_cast<const u32 *>(s_2d)[k];
    const u16 *h = reinterpret_cast<const u16 *>(f + 4);   /* version, pages, images, anims, frames */
    if (memcmp(f, "DSPR", 4)) return -1;
    r->n_images = h[2];
    r->n_anims = h[3];
    r->n_frames = h[4];
    r->images = reinterpret_cast<const SpDsprImage *>(f + 16 + 4 * h[1]);
    r->anims = reinterpret_cast<const SpDsprAnim *>(reinterpret_cast<const u8 *>(r->images) + 16 * r->n_images);
    r->frametab = reinterpret_cast<const u16 *>(reinterpret_cast<const u8 *>(r->anims) + 12 * r->n_anims);
    r->loaded = 1;
    return 0;
}
void sp_sprres_free(SpSprRes *r) { memset(r, 0, sizeof(*r)); }

int sp_mdl_load(SpMdlRes *r, const char *file) {
    memset(r, 0, sizeof(*r));
    r->bytes = static_cast<u8 *>(sp3d_model_load(file));
    r->loaded = r->bytes != nullptr;
    return r->loaded ? 0 : -1;
}
void sp_mdl_free(SpMdlRes *r) {
    heapFree(r->bytes);   /* its palette goes with the heap: a stage is the overlay's whole life */
    memset(r, 0, sizeof(*r));
}
void sp_mdl_unlit(SpMdlRes *) {}   /* the pipe and the sky are drawn at full brightness */
int sp_anm_load(SpAnmRes *r, const char *file, int kind) {
    memset(r, 0, sizeof(*r));
    r->kind = kind;
    r->bytes = static_cast<u8 *>(sp3d_anim_load(file, kind));
    r->loaded = r->bytes != nullptr;
    return r->loaded ? 0 : -1;
}
u16 ps1_sp_anim_frames(const SpAnmRes *res, u32 idx, int *ok) {
    const int n = res && res->loaded ? (res->bytes ? sp3d_anim_frames(res->bytes, (int)idx) : res->nframes_fixed) : -1;
    *ok = n >= 0;
    return (u16)(n > 0 ? n : 0);
}
static void baseMatrix(const SpModel *m, int32_t w[12]) {
    for (int r = 0; r < 3; r++) {
        const int32_t *a = m->rot.m + r * 3, s = m->scale[r];
        if (s == 0x1000) {   /* FX_Mul by one is the number itself */
            w[r * 3] = a[0];
            w[r * 3 + 1] = a[1];
            w[r * 3 + 2] = a[2];
        } else
            for (int c = 0; c < 3; c++) w[r * 3 + c] = FX_Mul(a[c], s);
    }
    for (int c = 0; c < 3; c++) w[9 + c] = m->trans[c];
}
int ps1_sp_joint_world(const SpModel *m, int joint, MtxFx43 *out) {
    int32_t w[12];
    if (!m->res || !m->res->loaded) return 0;
    baseMatrix(m, w);
    return sp3d_joint_world(m->res->bytes, slot(m, 0), w, joint, out->m);
}

/* ---- sp_math.c's matrix products on the GTE */
extern const MtxFx43 *g_sp_run;
const MtxFx43 *g_sp_run;   /* the run's matrix in the GTE; every other product overwrites it */
void MTX_Concat33(const MtxFx33 *a, const MtxFx33 *b, MtxFx33 *ab) {
    g_sp_run = nullptr;
    sr::mtx33Mul(ab->m, a->m, b->m);
}
void MTX_Concat43(const MtxFx43 *a, const MtxFx43 *b, MtxFx43 *ab) {
    g_sp_run = nullptr;
    const int32_t bt[3] = {b->m[9], b->m[10], b->m[11]};
    sr::mtx43Mul(ab->m, a->m, a->m + 9, b->m);
    for (int c = 0; c < 3; c++) ab->m[9 + c] += bt[c];
}
void MTX_TransApply43(const MtxFx43 *s, MtxFx43 *d, fx32 x, fx32 y, fx32 z) {
    const int32_t v[3] = {x, y, z};
    int32_t t[3];
    g_sp_run = nullptr;
    sr::vecMul(t, v, s->m);
    for (int c = 0; c < 3; c++) t[c] += s->m[9 + c];
    if (d != s) memcpy(d, s, 36);
    for (int c = 0; c < 3; c++) d->m[9 + c] = t[c];
}
void sp_gte_run(void) { g_sp_run = nullptr; }
void sp_mult_run(const VecFx32 *v, const MtxFx43 *m, VecFx32 *d) {
    const int32_t in[3] = {v->x, v->y, v->z};
    const uint32_t lim = ((uint32_t)in[0] + 0x20000000u) | ((uint32_t)in[1] + 0x20000000u) | ((uint32_t)in[2] + 0x20000000u);
    if (m != g_sp_run) {
        if (!sr::gteFits9(m->m)) {
            MTX_MultVec43(v, m, d);
            return;
        }
        sr::gteLoadM(m->m);
        g_sp_run = m;
    }
    if (lim >= 0x40000000u) {
        MTX_MultVec43(v, m, d);
        return;
    }
    int32_t t[3];
    sr::gteVec(in, t);
    d->x = t[0] + m->m[9];
    d->y = t[1] + m->m[10];
    d->z = t[2] + m->m[11];
}
void MTX_MultVec43(const VecFx32 *v, const MtxFx43 *m, VecFx32 *d) {
    g_sp_run = nullptr;
    const int32_t in[3] = {v->x, v->y, v->z};
    int32_t t[3];
    sr::vecMul(t, in, m->m);
    d->x = t[0] + m->m[9];
    d->y = t[1] + m->m[10];
    d->z = t[2] + m->m[11];
}

/* ---- recording (sp_draw.c) */
void sp_draw_reset(void) {
    s_ncmd = 0;
    s_2dFirst = kMaxCmds;
    s_kinds = 0;
}
int sp_draw_count(void) { return s_ncmd; }
void sp_draw_model(const SpModel *m, int light) {
    if (m->flag & 1) return;
    Cmd *c = newCmd(m->type == 2 ? C_SPR3D : C_MODEL, false);
    if (!c) return;
    c->src = m;
    c->light = m->type == 2 ? 0 : (uint8_t)light;
    const uint32_t ops = opMask(m);
    if (ops & 1u << 2) {
        memcpy(c->world, &g_sp_mtx_slot[m->unk8 & 31], sizeof(c->world));
    } else {
        const bool cam = (ops & (1u << 0x13 | 1u << 0x14)) != 0, mul = (ops & 1u << 0x10) != 0;
        if (cam && !mul && m->type == 2) {
            c->facing = 1;                 /* only its place is needed */
            for (int k = 0; k < 3; k++) c->world[9 + k] = m->trans[k];
        } else {
            if (cam) {
                SpModel t = *m;
                Model_TransposeRot(&g_sp_view, &t.rot);
                baseMatrix(&t, c->world);
            } else {
                baseMatrix(m, c->world);
            }
            if (mul) {
                MtxFx43 b, t;
                memcpy(&b, c->world, sizeof(b));
                MTX_Concat43(&m->unk60, &b, &t);
                if (ops & 1u << 0xd) MTX_TransApply43(&t, &t, m->trans2[0], m->trans2[1], m->trans2[2]);
                memcpy(c->world, &t, sizeof(t));
            }
        }
    }
    if (m->type == 2) {
        c->image = (int16_t)sp_sprite_image(&m->spr);
        c->flags = m->spr.flags;
    }
}
void sp_draw_billboard(const SpModel *m, const VecFx32 *view, const VecFx32 *scale, fx32 sn, fx32 cs) {
    if ((m->flag & 1) || s_ncmd >= kMaxCmds) return;
    Cmd *c = &s_cmd[s_ncmd++];         /* newCmd's work for this kind, without the call */
    s_kinds |= 1u << C_SPR3D;
    if (s_ncmd > s_cmdMax) s_cmdMax = s_ncmd;
    const bool facing = m->cb[0] == 0x13;
    c->kind = C_SPR3D;
    c->group = 0;
    c->light = 1;                      /* in view space */
    c->facing = facing;
    c->prio = 0;
    c->image = m->spr.cur_image;
    c->src = m;
    c->flags = m->spr.flags;
    c->world[9] = view->x;
    c->world[10] = view->y;
    c->world[11] = view->z;
    const int32_t sx = scale->x, sy = scale->y;
    if (facing) {
        c->world[6] = sx;
        c->world[7] = sy;
        return;
    }
    int32_t a[3] = {cs, sn, 0}, b[3] = {-sn, cs, 0};
    if (sx != 0x1000) { a[0] = FX_Mul(cs, sx); a[1] = FX_Mul(sn, sx); }
    if (sy != 0x1000) { b[0] = FX_Mul(-sn, sy); b[1] = FX_Mul(cs, sy); }
    if (g_sp_run != &g_sp_view) {
        g_sp_run = nullptr;
        sr::vecMul(c->world, a, g_sp_view.m);
        sr::vecMul(c->world + 3, b, g_sp_view.m);
        return;
    }
    sr::gteVec(a, c->world);
    sr::gteVec(b, c->world + 3);
}
void sp_draw_sprite(const SpSprite *s, s32 sx, s32 sy, int rotscale) {
    const int im = s->flags & 0x80000 ? -1 : sp_sprite_image(s);
    Cmd *c = im < 0 || !s->res || !s->res->loaded ? nullptr : newCmd(C_SPR2D, false);
    if (!c) return;
    c->light = 0;
    const SpHud *h = gSpecialStageHud;
    c->src = s->res;
    c->image = (int16_t)im;
    c->flags = s->flags;
    c->prio = s->unk46;
    c->group = s->engine == 0 ? G_MAIN : !h || h->unkBD4 >= 0 ? G_CARD
             : (s >= &h->spr[0] && s <= &h->spr[7]) || s == &h->spr[18] ? G_RINGS
             : s >= &h->spr[10] && s <= &h->spr[17] ? G_EMERALDS : G_BAR;
    c->s.x = s->x;
    c->s.y = s->y;
    c->s.sx = rotscale ? sx : 4096;
    c->s.sy = rotscale ? sy : 4096;
    c->s.f = h && s == &h->spr[18] ? g_sp_hud_palf : 0;
    c->facing = h && s == &h->spr[8];
}
void sp_draw_fadequad(s32 alpha) {
    if (Cmd *c = newCmd(C_FADE)) c->v.a = alpha;
}
void sp_draw_ratingbar(sp_hudf f, int color, int blink) {
    if (Cmd *c = newCmd(C_BAR)) {
        c->v.f = f;
        c->v.a = color;
        c->v.b = blink;
    }
}
void sp_draw_bg(int, int, int, s16, s16, int) {}
int sp_render_init(void) { return 0; }
void sp_render_shutdown(void) {}

void sp_render_frame(void) {
    const SpWork *g = gSpecialStageWork;
    const SpHud *h = gSpecialStageHud;
    if (!g) return;
    int mb = gSpDisplayMain.bright, white = 0;
    const int mag = mb < 0 ? (mb < -16 ? 16 : -mb) : (mb > 16 ? 16 : mb);
    s_t2 = 128 * (16 - mag) >> 4;
    if (mb > 0) white = 255 * mag >> 4;
    /* the results card fades in over the stage */
    const bool card = h && h->unkBD4 >= 0;
    int ca = 0;   /* its alpha, 0..16 */
    if (card) {
        ca = h->unkBD4 > 0x32 ? 16 : 16 - gSpDisplaySub.bright;
        ca = ca < 0 ? 0 : ca > 16 ? 16 : ca;
    }
    const int under = s_t2 * (16 - ca) >> 4;   /* what is below the card */
    int keep = 4096;                           /* 3D left by the fog and the fade quad */
    if (g_sp_fog > 0) keep = keep * (127 - g_sp_fog) / 127;
    for (int i = s_kinds & 1u << C_FADE ? s_2dFirst : s_ncmd; i < s_ncmd; i++)
        if (s_cmd[i].kind == C_FADE) keep = keep * (31 - (s_cmd[i].v.a > 31 ? 31 : (int)s_cmd[i].v.a)) / 31;
    s_t3 = under * keep >> 12;
    s_z = 119;
    if (ca < 16 && s_t3 > 0) draw3d();
    PROF(4);
    barLayout();
    if (ca < 16) {
        if ((gSpDisplayMain.bg_enable & 4) && g_sp_layer_main[2] == 1)
            picture(1010, pics()[0], 0, 0, 320 * 256, 240 * 256, s_t3, -1);
        if (g->taskC == 0 && g_sp_layer_sub[2] == 0) {
            /* the top screen of the intro, "SPECIAL STAGE", behind Sonic */
            const uint16_t *l = logo();
            const Sp3dSprite im = {l[0], l[1], l[2], l[3], l[4], 0, 0, l[5]};
            const int32_t w = im.w * 160, x = 314 * 256 - w, y = 62 * 256;
            int b = gSpDisplaySub.bright;
            b = b < 0 ? 0 : b > 16 ? 16 : b;
            quad(1005, x, y, x + w, y + im.h * 160, im, 0, grey(s_t3 * (16 - b) >> 4), -1);
            if (b) quad(1004, x, y, x + w, y + im.h * 160, im, 0, grey(s_t3 * b >> 4), 1, (int)makeClut(kWhiteX, kWhiteY));
        }
        addWhite(nextOt(), (under * (4096 - keep) >> 12) * 255 >> 7);
        for (int i = s_kinds & 1u << C_BAR ? s_2dFirst : s_ncmd; i < s_ncmd; i++) {
            const Cmd &c = s_cmd[i];
            if (c.kind != C_BAR) continue;
            const u16 col = sp_rom_u16(0x02317090u + (u32)(c.v.b ? 4 : c.v.a * 2));
            uint32_t rgb = 0;
            for (int k = 0; k < 3; k++) rgb |= (uint32_t)((((col >> (5 * k)) & 31) * 255 / 31) * under >> 7) << (16 - 8 * k);
            rect(40, 220, 280, 230, 0);
            rect(40, 220, 40 + (240 * c.v.f >> 12), 230, rgb);
        }
        if ((gSpDisplayMain.bg_enable & 2) && g_sp_layer_main[1] >= 0 && g_sp_layer_main[1] != 4) {
            const bool half = gSpDisplayMain.blend_on && g->taskC != 0 && gSpDisplayMain.eva < 14;
            bgLayer(g_sp_layer_main[1], gSpDisplayMain.bg[1].x, gSpDisplayMain.bg[1].y, under, half ? 0 : -1);
        }
        drawSprites(true, 0, under, false);
    }
    if (card && ca > 0) {
        const int t = s_t2 * ca >> 4, abr = ca < 16 ? 1 : -1;
        if (g_sp_layer_sub[2] >= 0) bgLayer(g_sp_layer_sub[2], gSpDisplaySub.bg[2].x, gSpDisplaySub.bg[2].y, t, abr);
        if ((gSpDisplaySub.bg_enable & 2) && g_sp_layer_sub[1] >= 0)
            bgLayer(g_sp_layer_sub[1], gSpDisplaySub.bg[1].x, gSpDisplaySub.bg[1].y, t, abr);
    }
    drawSprites(false, card ? 0 : gSpDisplaySub.bright, s_t2, false);
    padOverlay();
    addWhite(0, white);
}

}  // extern "C"

/* ============================================================================ the core's side */
namespace {

int s_musicFade;
void hookSfx(int arc, int id) { Sound_PlaySeqArc(nullptr, (uint32_t)arc, (uint32_t)id); }
void hookMusic(int seq) {
    s_musicFade = 0;
    /* tools/ps1 MUSIC.TBL slugs; the loop points are the XA track's */
    const bool game = seq == 0x1e;
    if (audio_music_play(game ? "sys__SEQ_SS_GAME" : "sys__SEQ_SS_END", game ? 4153039u : 28814u, game ? 8305907u : 477741u) != 0)
        printf("special: music %d not played\n", seq);
}
void hookMusicStop(int fade) {
    s_musicFade = fade;
    if (fade <= 0) audio_music_stop();
}
void hookSfxStop(int arc, int id, int fade) { NNS_SndPlayerStopSeqBySeqArcIdx(arc, id, fade); }
void *tempAlloc(uint32_t n) { return heapAlloc(n, false); }

bool opsStart(uint8_t *base, uint32_t bytes, int stage, uint32_t flags, int language, int legend, int quota) {
    heapInit(base, bytes);
    s_toc = nullptr;
    s_2d = nullptr;
    s_chainBuf = nullptr;
    s_ncmd = s_cmdMax = s_2dMax = 0;
    s_barOx = (160 - 96) * 256;
    s_barOy = 235 * 256 - 0xb4 * 192;
    if (stage < 0 || stage > 6 || !openPak()) {
        printf("special: SP.PAK missing\n");
        return false;
    }
    ps1_audio_set_temp_heap(tempAlloc, heapFree);
    /* the bank's tables (11.5 KiB) do not fit in what a debug build has left of the C heap: malloc's second choice */
    constexpr uint32_t kBankTables = 14u * 1024u;
    uint8_t *tables = static_cast<uint8_t *>(heapAlloc(kBankTables, true));
    sr_heapSpill(1);
    if (tables) sr_heapSpillExtra(0, tables, tables + kBankTables);
    if (sound_load_bank("sys_ss") != 0) printf("special: sound bank missing\n");
    sr_heapSpill(0);
    uint8_t *scratch = static_cast<uint8_t *>(heapAlloc(32768, false));
    char name[] = "special/3d/ss0.pak";
    name[13] = (char)('0' + stage);
    const Toc *t = find(name);
    if (!scratch || !t || !load2d(language, scratch) || !sp3d_load(s_pakLba + t->sector, t->size, scratch)) {
        printf("special: stage %d not loaded\n", stage);
        return false;
    }
    heapFree(scratch);
    special_hooks.sfx = hookSfx;
    special_hooks.music = hookMusic;
    special_hooks.music_stop = hookMusicStop;
    special_hooks.sfx_stop_arc = hookSfxStop;
    special_set_language(language);
    special_set_emerald_flags(flags);
    special_show_legend(legend);
    special_debug_force_quota(quota & 1);
#if SR_DEBUG_OVERLAY
    s_dbgPlayer = (quota & 2) != 0;
    s_dbg_frame = s_dbg_gap = 0;
#endif
    const int rc = special_init(stage, 0);
    if (rc != 0) {
        printf("special: init %d\n", rc);
        return false;
    }
    s_chainBuf = static_cast<uint32_t *>(heapAlloc(kChainWords * 4u, true));
    if (s_chainBuf) sr::chainEnableBossDoubleBuf(s_chainBuf, kChainWords);
    else sr::chainEnableBigSingle();
    printf("special: stage %d ready, heap %u of %u KiB%s\n", stage + 1, (unsigned)(s_heapUsed >> 10), (unsigned)(bytes >> 10),
           s_chainBuf ? "" : ", single list");
    return true;
}
int opsRunFrame(const InputState *in) {
    if (s_musicFade > 0 && --s_musicFade == 0) audio_music_stop();
#if SR_DEBUG_OVERLAY
    profFrame();
#endif
#if SR_DEBUG_OVERLAY
    if (s_dbgPlayer) {
        InputState play;
        sp_debug_input(&play);
        int r;
        {
            PROF(0);
            r = special_run_frame(&play);
        }
        if ((++s_dbg_frame % 64 == 0 || r) && sr::g_srVsProf != 3)
            printf("sp crc %d %08x rings %d state %d\n", s_dbg_frame, (unsigned)sp_debug_crc(),
                   (int)gSpecialStageWork->unk18->unk148, (int)gSpecialStageWork->unk18->unk228);
        if (r) {
            profDump();
            printf("sp end %d result %d\n", s_dbg_frame, r);
        }
        return r;
    }
#endif
    PROF(0);
    return special_run_frame(in);
}
void opsShutdown() {
    sr::chainSetExternalArena(nullptr, nullptr, 0);
    special_shutdown();
    sound_stop_all();
    ps1_audio_set_temp_heap(nullptr, nullptr);
    sp3d_unload();
    printf("special: end, heap peak %u KiB fails %u, commands %d, 2D sprites %d\n", (unsigned)(s_heapPeak >> 10),
           (unsigned)s_heapFails, s_cmdMax, s_2dMax);
}
void opsStats(sr::SpecialStats *o) {
    o->heapUsed = s_heapUsed;
    o->heapPeak = s_heapPeak;
    o->heapFails = s_heapFails;
    o->cmdsMax = (uint32_t)s_cmdMax;
    o->sprites2dMax = (uint32_t)s_2dMax;
}

const sr::SpecialPs1Ops s_ops = {opsStart, opsRunFrame, special_draw, special_result, opsShutdown, opsStats};

}  // namespace

extern "C" void special_ovl_register(void) { sr::ps1SpecialRegister(&s_ops); }
