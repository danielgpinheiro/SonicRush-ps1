/* P15 step 4: the cutscene 3D scenes (cs_3d.c on the Dreamcast) on the PS1 GTE.
 *
 * A PlayerDemo / TransformDemo names its scene pack (cs3d_scene: PD<NN>.PAK, TR<N>.PAK, tools/ps1/pack_cs3d.py):
 * the boss runtime (boss_ps1.cpp) loads it (resident sections into the cutscene heap, MTPG / MTPL straight into its
 * VRAM pages and CLUT rows, which cs_ps1.cpp's 2D allocator keeps clear of). CsModel / CsAnimSet are the boss
 * runtime's BossModelRes / BossAnimRes (same layout on the PS1, cs_internal.h), so cs_model_load / cs_anim_load are
 * its name lookups; each instance of a frame is posed (DANI joints at its frame, DCV visibility) and drawn through
 * one BossModel per CsModel with the scene camera (G3i_LookAt + the half fovy as bossCamSetExplicit takes them).
 * All integer: cs_f is Q12 on the PS1, as the boss runtime's fx32. */
#include <stdint.h>
#include <string.h>

#include <psyqo/xprintf.h>

#include "platform/arena.hh"
#include "platform/cdread.hh"
#include "gpu_chain.hh"
#include "render/boss_ps1.hh"

extern "C" {
#include "boss/boss_internal.h"
}

/* the cutscene side, declared by hand: cs_internal.h and boss_internal.h both define the DS math helpers */
extern "C" {
typedef int32_t cs_f;
typedef struct {
    dcm_model_t mdl;
    u8 *blob;
    int ok;
    void *ps1;
} CsModel;
typedef struct {
    dca_set_t set;
    u8 *blob;
    int loaded;
    const u16 *nframes;
    u32 count;
} CsAnimSet;
typedef struct {
    cs_f eye[3], at[3], up[3];
    u16 fovy;
    cs_f aspect, near_, far_;
} CsCam;
typedef struct {
    CsModel *model;
    const CsAnimSet *jnt, *vis;
    int jnt_idx, vis_idx;
    const CsAnimSet *mat[3];
    int mat_idx;
    cs_f frame;
    u8 noloop;
    cs_f scale[3], rot[9], trans[3];
    u8 alpha;
    u8 hidden;
} CsInst;
extern int g_boss_force_sky;
extern int g_boss_depth_fine;
void *ps1_cs_malloc(size_t n);
uint32_t ps1_cs_heap_free(void);
void *ps1_cs_malloc_high(size_t n);
void ps1_cs_free(void *p);
}
static_assert(sizeof(CsModel) == sizeof(BossModelRes) + sizeof(void *), "CsModel = BossModelRes + ps1");
static_assert(offsetof(CsAnimSet, count) == offsetof(BossAnimRes, count), "CsAnimSet = BossAnimRes");

namespace {

constexpr int kMaxInst = 48;
CsInst s_inst[kMaxInst];
int s_ninst;
bool s_camOk;
int s_depthFine;       /* TransformDemo: g_boss_depth_fine for this frame's camera distance */
char s_pack[16];      /* the scene pack loaded now ("" = none) */
uint8_t *s_res;       /* its resident sections (cutscene heap) */
uint8_t *s_scratch;   /* 32 KiB CD bounce for MTPG / MTPL */
uint32_t s_draws, s_drawFails;
/* the boss runtime's doubled chain arena (stage bosses: core.cpp kBossOtWords): the built-in pair as one frame's,
 * this one from the cutscene heap as the other's, when the scene's pack leaves room for it and the talks */
constexpr uint32_t kChainWords = 14848u;
constexpr uint32_t kTalkReserve = 160u * 1024u;
uint32_t *s_chainBuf;
bool s_chainSingle;

void chainBig(bool on) {
    if (!on) {
        if (s_chainSingle) {
            sr::chainSetExternalArena(nullptr, nullptr, 0);
            s_chainSingle = false;
        }
        if (s_chainBuf) {
            sr::chainSetExternalArena(nullptr, nullptr, 0);
            ps1_cs_free(s_chainBuf);
            s_chainBuf = nullptr;
        }
        return;
    }
    if (s_chainBuf) return;
    if (ps1_cs_heap_free() >= kChainWords * 4u + kTalkReserve)
        s_chainBuf = static_cast<uint32_t *>(ps1_cs_malloc_high(kChainWords * 4u));
    if (s_chainBuf) {
        sr::chainEnableBossDoubleBuf(s_chainBuf, kChainWords);
    } else {
        sr::chainEnableBigSingle();
        s_chainSingle = true;
    }
}

/* one boss Model per cutscene model: its palette (pose result) and animation objects */
struct Ps1Mdl {
    BossModel bm;
};

Ps1Mdl *ps1Model(CsModel *m) {
    if (!m || !m->ok) return nullptr;
    if (!m->ps1) {
        Ps1Mdl *p = static_cast<Ps1Mdl *>(ps1_cs_malloc(sizeof(Ps1Mdl)));
        if (!p) return nullptr;
        boss_Model_Init(&p->bm, 0);
        p->bm.res = reinterpret_cast<const BossModelRes *>(m);
        const u32 np = m->mdl.hdr && m->mdl.hdr->num_palette ? m->mdl.hdr->num_palette : 1u;
        p->bm.palette = static_cast<dcm_mtx_t *>(ps1_cs_malloc(np * (u32)sizeof(dcm_mtx_t)));
        if (!p->bm.palette) {
            ps1_cs_free(p);
            return nullptr;
        }
        memset(p->bm.palette, 0, np * sizeof(dcm_mtx_t));
        m->ps1 = p;
    }
    return static_cast<Ps1Mdl *>(m->ps1);
}

int animFrames(const CsAnimSet *a, int idx) {
    if (!a || !a->loaded || idx < 0) return 0;
    BossModel t;
    boss_Model_Init(&t, 0);
    boss_Model_SetAnimation(&t, 0, reinterpret_cast<const BossAnimRes *>(a), (u32)idx);
    return t.anm[0] ? t.anm[0]->numFrames : 0;
}

/* Model_AnimateMdl's frame: the callers wrap the loop; without the loop flag each animation holds its last frame */
cs_f animFrame(const CsInst *in, int nf) {
    cs_f f = in->frame < 0 ? 0 : in->frame;
    if (nf <= 0) return 0;
    if (in->noloop) return f > (cs_f)(nf - 1) << 12 ? (cs_f)(nf - 1) << 12 : f;
    return (cs_f)(((f >> 12) % nf) << 12);
}

/* the instance on its model's boss Model: base scale / rot / trans (v * S * R + T), joints at its frame */
BossModel *poseInst(const CsInst *in) {
    Ps1Mdl *p = ps1Model(in->model);
    if (!p) return nullptr;
    BossModel *bm = &p->bm;
    for (int i = 0; i < 3; i++) {
        bm->scale[i] = in->scale[i];
        bm->trans[i] = in->trans[i];
    }
    for (int i = 0; i < 9; i++) bm->rot.m[i] = in->rot[i];
    bm->anm[0] = nullptr;
    bm->anm2[0] = nullptr;
    if (in->jnt && in->jnt->loaded && in->jnt_idx >= 0) {
        boss_Model_SetAnimation(bm, 0, reinterpret_cast<const BossAnimRes *>(in->jnt), (u32)in->jnt_idx);
        if (bm->anm[0]) bm->anm[0]->frame = animFrame(in, bm->anm[0]->numFrames);
    }
    bm->posed = 0;
    boss_model_pose(bm, nullptr);
    return bm;
}

}  // namespace

extern "C" {

void cs3d_scene(const char *pack) {
    uint32_t lba = 0, size = 0;
    if (!pack || !pack[0] || strcmp(pack, s_pack) == 0) return;
    if (!sr::lowSlotBoss()) return;
    chainBig(false);
    /* the work block is this cutscene's only after its first pack (s_res): before that it may be the stage boss
     * runtime's, in an arena the cutscene's start reset (the overlay slot now holds CUTSCENE.OVL) */
    if (s_res) sr::bossPakResetKeepWork();
    else sr::bossPakReset();
    s_pack[0] = 0;
    ps1_cs_free(s_res);
    s_res = nullptr;
    /* the CD bounce only for this load: freed below, the talks' messages and pictures need the room */
    s_scratch = static_cast<uint8_t *>(ps1_cs_malloc(32768));
    if (!s_scratch) return;
    struct Drop {
        ~Drop() {
            ps1_cs_free(s_scratch);
            s_scratch = nullptr;
        }
    } drop;
    /* CS3D.BIN (pack_cs3d.py): sector 0 indexes the packs, {name[16], first sector, size} */
    uint32_t base = 0, all = 0;
    bool found = false;
    if (sr_ftbFind("CS3D.BIN", &base, &all) && sr_cdReadBlocking(base, 1, s_scratch) &&
        memcmp(s_scratch, "CS3D", 4) == 0) {
        const uint32_t n = (uint32_t)(s_scratch[4] | s_scratch[5] << 8);
        for (uint32_t i = 0; i < n && 8u + (i + 1u) * 24u <= 2048u; i++) {
            const uint8_t *e = s_scratch + 8u + i * 24u;
            if (strncmp(reinterpret_cast<const char *>(e), pack, 16) != 0) continue;
            lba = base + (uint32_t)(e[16] | e[17] << 8 | e[18] << 16 | e[19] << 24);
            size = (uint32_t)(e[20] | e[21] << 8 | e[22] << 16 | e[23] << 24);
            found = true;
            break;
        }
    }
    if (!found) {
        printf("cutscene: 3D pack %s missing\n", pack);
        return;
    }
    if (!sr_cdReadBlocking(lba, 1, s_scratch)) return;
    /* the resident part: every section before MTPG / MTPL (pack_boss writes those last) */
    uint32_t resEnd = 0;
    const uint16_t nsec = (uint16_t)(s_scratch[6] | s_scratch[7] << 8);
    for (uint16_t i = 0; i < nsec && 32u + (i + 1u) * 16u <= 2048u; i++) {
        const uint8_t *e = s_scratch + 32u + i * 16u;
        const uint32_t off = (uint32_t)(e[4] | e[5] << 8 | e[6] << 16 | e[7] << 24);
        const uint32_t sz = (uint32_t)(e[8] | e[9] << 8 | e[10] << 16 | e[11] << 24);
        if (memcmp(e, "MTPG", 4) && memcmp(e, "MTPL", 4) && off + sz > resEnd) resEnd = off + sz;
    }
    const uint32_t resCap = (resEnd + 2047u) & ~2047u;
    s_res = static_cast<uint8_t *>(ps1_cs_malloc_high(resCap));
    if (!s_res) {
        printf("cutscene: 3D pack %s: no room for %u B\n", pack, (unsigned)resCap);
        return;
    }
    if (!sr::bossPakAllocWork() || !sr::bossPakLoadFromCd(lba, size, s_res, resCap, s_scratch, nullptr)) {
        printf("cutscene: 3D pack %s load failed\n", pack);
        ps1_cs_free(s_res);
        s_res = nullptr;
        return;
    }
    strncpy(s_pack, pack, sizeof(s_pack) - 1);
    chainBig(true);
    printf("cutscene: 3D pack %s resident %u KiB, chain %s\n", pack, (unsigned)(resCap >> 10),
           s_chainBuf ? "doubled" : "single 58 KiB");
}

/* a 2D-only scene follows (the extra ending's PlayerDemo -> its staff roll): the pack, its pages and the chain arena
 * go back to the heap; the work block stays (bump arena, as on a pack change) */
void ps1_cs_release_3d_vram(void);   /* cs_ps1.cpp */
void cs3d_release(void) {
    if (!s_res && !s_pack[0]) return;
    chainBig(false);
    sr::bossPakResetKeepWork();
    s_pack[0] = 0;
    ps1_cs_free(s_res);
    s_res = nullptr;
    s_ninst = 0;
    s_camOk = false;
    ps1_cs_release_3d_vram();
    printf("cutscene: 3D pack released\n");
}

/* the cutscene ends: its pack and the boss runtime's work go with the heap and the overlay */
void cs3d_shutdown(void) {
    if (s_chainBuf || s_chainSingle) sr::chainSetExternalArena(nullptr, nullptr, 0);   /* the heap goes with the cutscene */
    s_chainBuf = nullptr;
    s_chainSingle = false;
    if (sr::lowSlotIsBoss()) sr::bossPakReset();
    s_pack[0] = 0;
    s_res = nullptr;
    s_scratch = nullptr;
    s_ninst = 0;
    s_camOk = false;
    printf("cutscene: 3D models drawn %u, off screen %u\n", (unsigned)s_draws, (unsigned)s_drawFails);
    s_draws = s_drawFails = 0;
}

int cs_model_load(CsModel *m, const char *file) {
    memset(m, 0, sizeof(*m));
    if (boss_res_load_model(reinterpret_cast<BossModelRes *>(m), file) != 0) {
        printf("cutscene: missing model %s\n", file ? file : "-");
        return -1;
    }
    return 0;
}

void cs_model_free(CsModel *m) {
    int n = 0;
    for (int i = 0; i < s_ninst; i++)
        if (s_inst[i].model != m) s_inst[n++] = s_inst[i];
    s_ninst = n;
    if (m->ps1) {
        Ps1Mdl *p = static_cast<Ps1Mdl *>(m->ps1);
        ps1_cs_free(p->bm.palette);
        ps1_cs_free(p);
    }
    memset(m, 0, sizeof(*m));
}

int cs_anim_load(CsAnimSet *a, const char *file) {
    memset(a, 0, sizeof(*a));
    if (boss_res_load_anim(reinterpret_cast<BossAnimRes *>(a), file) != 0 || !a->loaded) {
        return -1;
    }
    return 0;
}

void cs_anim_free(CsAnimSet *a) { memset(a, 0, sizeof(*a)); }

int cs_anim_frames(const CsAnimSet *a, int idx) { return animFrames(a, idx); }

void cs_lights_from_ds(dcm_lights_t *l, const u16 col[3], const s16 vec[3][3], const CsCam *cam) {
    (void)col;
    (void)vec;
    (void)cam;
    memset(l, 0, sizeof(*l));
}

void cs3d_begin(const CsCam *cam, const dcm_lights_t *lights) {
    (void)lights;
    int32_t eye[3], at[3], up[3];
    for (int i = 0; i < 3; i++) {
        eye[i] = cam->eye[i];
        at[i] = cam->at[i];
        up[i] = cam->up[i];
    }
    sr::bossCamSetExplicit(eye, at, up, cam->fovy, 0, nullptr, 0);
    s_camOk = true;
    /* the TransformDemo camera looks at the character: the finest depth that keeps it within 600 of the 700 buckets */
    s_depthFine = 0;
    if (s_pack[0] == 'T') {
        int32_t d = 0;
        for (int i = 0; i < 3; i++) {
            const int32_t a = (at[i] - eye[i]) >> 12;
            d += a < 0 ? -a : a;   /* the camera moves on two axes: |dy| + |dz| is at most 1.4 times too far */
        }
        while (s_depthFine < 7 && (((d + 8) << (s_depthFine + 1)) >> 3) <= 600) s_depthFine++;
    }
}

void cs3d_add(const CsInst *inst) {
    if (s_ninst < kMaxInst && inst->model && inst->model->ok && !inst->hidden) s_inst[s_ninst++] = *inst;
}

void cs3d_forget_model(const CsModel *m) {
    int n = 0;
    for (int i = 0; i < s_ninst; i++)
        if (s_inst[i].model != m) s_inst[n++] = s_inst[i];
    s_ninst = n;
}

void cs3d_reset(void) {
    s_ninst = 0;
    s_camOk = false;
}

int cs3d_count(void) { return s_ninst; }
int cs3d_matanim_draws(void) { return 0; }

int cs3d_joint_pos(const CsInst *in, const char *name, cs_f out[3]) {
    (void)name;
    BossModel *bm = poseInst(in);
    if (!bm) return 0;
    dcm_mtx_t w;
    boss_model_joint_world(bm, 0, &w);
    for (int i = 0; i < 3; i++) out[i] = boss_mtx_fx(&w, 3, i);
    return 1;
}

void cs3d_draw_list(int list) {
    static u8 vis[64];
    if (!s_camOk || list != 0) return;
    for (int i = 0; i < s_ninst; i++) {
        const CsInst *in = &s_inst[i];
        BossModel *bm = poseInst(in);
        if (!bm) {
            s_drawFails++;
            continue;
        }
        BossAnmObj va;
        memset(&va, 0, sizeof(va));
        if (in->vis && in->vis->loaded && in->vis_idx >= 0) {
            va.res = reinterpret_cast<const BossAnimRes *>(in->vis);
            va.idx = in->vis_idx;
            va.frame = in->frame;
        }
        boss_ps1_visibility(va.res ? &va : nullptr, &in->model->mdl, vis);
        /* PlayerDemo's sky (flags & 2) is scaled 0x3ddf10: the boss runtime's sky path (far OT, near limit 2) */
        g_boss_force_sky = in->scale[0] >= 0x40000;
        /* a scene's large pieces (PD42's Extra-boss backdrop and hands) cross the GPU's limits: clipped and split */
        g_boss_depth_fine = s_depthFine;
        g_boss_draw_alpha = in->alpha ? in->alpha : 255;
        for (int k = 0; k < 3; k++) {   /* the instance's material animations (cs_3d.c matstates) */
            const BossAnimRes *ma = reinterpret_cast<const BossAnimRes *>(in->mat[k]);
            bm->anm[k + 1] = nullptr;
            if (!ma || !ma->loaded || !ma->nframes || in->mat_idx < 0 || (u32)in->mat_idx >= ma->count) continue;
            const int nf = ma->nframes[in->mat_idx], fr = in->frame >> 12;
            BossAnmObj *o = &bm->anm_obj[k + 1][0];
            o->res = ma;
            o->idx = in->mat_idx;
            o->frame = (nf <= 0 ? 0 : !in->noloop ? fr % nf : fr > nf - 1 ? nf - 1 : fr) << 12;
            bm->anm[k + 1] = o;
        }
        const int drawn = boss_ps1_model_draw_ex(bm, bm->palette, &bm->mdl_mtx, vis, 0);
        g_boss_draw_alpha = 255;
        g_boss_force_sky = 0;
        g_boss_depth_fine = 0;
        if (drawn > 0) s_draws++;
        else s_drawFails++;
    }
}

}  // extern "C"
