/* P08/P09: 1:1 Dreamcast Sonic Rush gameplay core on PS1 (in-place Z11/Z12.PAK binding,
 * full Dreamcast player/camera/zonefx/objects/ui engines, real BAC sprites, 3D GTE Sonic & Blaze). */
#include "game/core.hh"
#include "srbuild.h"

#include <stdint.h>
#include <string.h>
#include <common/syscalls/syscalls.h>
#include <psyqo/cdrom-device.hh>
#include <psyqo/xprintf.h>

#include "debug_overlay.h"
#include "gpu_chain.hh"
#include "platform/arena.hh"
#include "platform/cdread.hh"
#include "platform/perf.hh"
#include "platform/vcache.hh"
#include "render/stage.hh"

#if SR_MODEL_BENCH
#include "render/pm1.hh"
#include "render/ps1_spr.hh"
#include "render/boss_ps1.hh"
#endif

#if SR_AUDIO
#include "audio/snd_out_ps1.hh"
#include "audio/xa_music.hh"
#endif

extern "C" {
#include "player/dcp_player.h"
#if SR_MODEL_BENCH
#include "camera/camera.h"
#include "zonefx/zonefx.h"
#include "objects/objects.h"
#include "objects/obj_internal.h"
#include "ui/ui.h"
#include "boss/boss.h"
#include "boss/boss_extra.h"
#include "engine/input.h"
extern s32 g_cam_x_px, g_cam_y_px;
void ui_extra_pause_open(void);
int ui_extra_pause_frame(const InputState *in);
void boss1_ovl_register(void);
void boss2_ovl_register(void);
void boss3_ovl_register(void);
void boss4_ovl_register(void);
void boss6_ovl_register(void);
void boss7_ovl_register(void);
void bossf_ovl_register(void);
#endif
#if SR_AUDIO
#include "engine/audio.h"
#include "sound/sound.h"
#include "sound/bgm.h"
#endif
}

namespace sr {

volatile uint32_t g_srCoreOk, g_srCoreVcacheOk, g_srCoreTick, g_srCoreCrc;
volatile int32_t g_srCoreX, g_srCoreY, g_srCoreVx, g_srCoreVy;
volatile uint32_t g_srCoreSimLines, g_srCoreSimMax;
#if SR_DEBUG_OVERLAY || SR_PERF
volatile uint32_t g_srDrawSplit[5]; /* stage, objects, player3d, gmk3d, ui */
#endif

namespace {

inline uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
inline uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
uint32_t fnvHash(const char *s) {
    uint32_t h = 2166136261u;
    for (; *s; s++) {
        char c = *s;
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        h = (h ^ (uint8_t)c) * 16777619u;
    }
    return h;
}
bool ftbFind(const uint8_t *ftb, uint32_t files, const char *name, uint32_t *lba, uint32_t *size) {
    const uint32_t want = fnvHash(name);
    for (uint32_t i = 0; i < files; i++) {
        const uint8_t *e = ftb + 16 + i * 12;
        if (le32(e) != want) continue;
        *lba = le32(e + 4);
        *size = le32(e + 8);
        return true;
    }
    return false;
}

uint32_t crc32Update(uint32_t crc, uint32_t word) {
    static const uint32_t kNibble[16] = {
        0x00000000u, 0x1db71064u, 0x3b6e20c8u, 0x26d930acu,
        0x76dc4190u, 0x6b6b51f4u, 0x4db26158u, 0x5005713cu,
        0xedb88320u, 0xf00f9344u, 0xd6d6a3e8u, 0xcb61b38cu,
        0x9b64c2b0u, 0x86d3d2d4u, 0xa00ae278u, 0xbdbdf21cu,
    };
    for (int k = 0; k < 4; k++) {
        const uint32_t b = (word >> (k * 8)) & 0xffu;
        crc = (crc >> 4) ^ kNibble[(crc ^ b) & 15u];
        crc = (crc >> 4) ^ kNibble[(crc ^ (b >> 4)) & 15u];
    }
    return crc;
}

const uint8_t *rpakSec(const uint8_t *pak, uint32_t pakSize, const char *tag, uint32_t *outLen) {
    if (!pak || pakSize < 32 || pak[0] != 'R' || pak[1] != 'P' || pak[2] != 'A' || pak[3] != 'K') return nullptr;
    const uint32_t n = le16(pak + 6);
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *e = pak + 32 + i * 16;
        if (e[0] == (uint8_t)tag[0] && e[1] == (uint8_t)tag[1] && e[2] == (uint8_t)tag[2] && e[3] == (uint8_t)tag[3]) {
            const uint32_t off = le32(e + 4), len = le32(e + 8);
            if (off <= pakSize && len <= pakSize - off) {
                if (outLen) *outLen = len;
                return pak + off;
            }
        }
    }
    return nullptr;
}

rlvl_header_t *s_hdr;
rlvl_map_t s_map;
DcPlayer s_player;
StagePack s_stage;
bool s_ready, s_hasStage, s_hasModel, s_hasObj, s_hasUi, s_hasAudio;
bool s_exPauseOpen;
int32_t s_camX, s_camY;
uint32_t s_crc;
uint16_t s_prevButtons;
uint32_t s_prevInButtons;
bool s_userInputSeen;
int s_chara = 0;
const char *s_stageName = "z11";

/* Scripted deterministic input pattern for P08 console vs host parity (first 600 ticks). */
uint16_t scriptedKeys(uint32_t tick) {
    uint16_t k = DCP_KEY_RIGHT;
    if ((tick >= 60 && tick < 75) || (tick >= 260 && tick < 275) || (tick >= 420 && tick < 435)) k |= DCP_KEY_A;
    if (tick >= 140 && tick < 220) k |= DCP_KEY_Y;
    return k;
}

uint16_t mapPs1Pad(uint32_t pad) {
    /* psyqo::AdvancedPad::Button bit positions:
     * 0:Select 3:Start 4:Up 5:Right 6:Down 7:Left 8:L2 9:R2 10:L1 11:R1 12:Tri 13:Cir 14:Cross 15:Sq */
    uint16_t k = 0;
    if (pad & (1u << 4))  k |= DCP_KEY_UP;
    if (pad & (1u << 5))  k |= DCP_KEY_RIGHT;
    if (pad & (1u << 6))  k |= DCP_KEY_DOWN;
    if (pad & (1u << 7))  k |= DCP_KEY_LEFT;
    if (pad & (1u << 14)) k |= DCP_KEY_A;      /* Cross = Jump */
    if (pad & (1u << 13)) k |= DCP_KEY_B;      /* Circle = Trick / Spin */
    if (pad & (1u << 15)) k |= DCP_KEY_X;      /* Square = Boost (DS X = Boost!) */
    if (pad & (1u << 12)) k |= DCP_KEY_Y;      /* Triangle = Alt (DS Y) */
    if (pad & (1u << 11)) k |= DCP_KEY_R;      /* R1 = Trick Shoulder */
    if (pad & (1u << 10)) k |= DCP_KEY_L;      /* L1 = Shoulder */
    if (pad & (1u << 3))  k |= DCP_KEY_START;
    return k;
}

#if SR_MODEL_BENCH
uint32_t mapPs1ToInputState(uint32_t pad) {
    uint32_t b = 0;
    if (pad & (1u << 4))  b |= IN_UP;
    if (pad & (1u << 5))  b |= IN_RIGHT;
    if (pad & (1u << 6))  b |= IN_DOWN;
    if (pad & (1u << 7))  b |= IN_LEFT;
    if (pad & (1u << 14)) b |= IN_JUMP;
    if (pad & (1u << 13)) b |= IN_TRICK;
    if (pad & (1u << 15)) b |= IN_BOOST;
    if (pad & (1u << 12)) b |= IN_ALT;
    if (pad & (1u << 11)) b |= IN_R;
    if (pad & (1u << 10)) b |= IN_L;
    if (pad & (1u << 3))  b |= IN_START;
    return b;
}

static bool s_isBoss, s_isExtraBoss, s_bossStarted;
static int s_goalHeld = -1;
static int s_screenFlash = 0;
static void storyGoalHook(void *, DcPlayer *w, void *ring) {
    if (w->pf & 0x200000u) return;
    dcp_reset_gimmick_state(w);
    w->gimmick = ring;
    w->pf2 |= 0x30u;
    w->pf |= 0x200000u | 0x400000u | 0x1000000u;
    w->obj_flags |= 2u;
    s_goalHeld = (int)((w->held & 0xc03u) | (w->grav_rot ? 0x20u : 0x10u));
    w->tension_max = 0;
    w->invinc = 0;
}
static void ps1ObjEffectHook(void *, DcPlayer *w, s32 kind, s32 a, s32 b) {
    switch (kind) {
    case OBJ_FX_SCREEN_FLASH: s_screenFlash = 16; break;
    case OBJ_FX_ENEMY_ROOM: ui_enemy_room(a, b); break;
    case OBJ_FX_ZONE4_BLDY: zonefx_bldy(a, b); break;
    default:
#if SR_AUDIO
        bgm_obj_effect(w, kind, a);
#else
        (void)w; (void)a;
#endif
        break;
    }
}

/* Map (zone 0..8, act 0..1) -> logical zone pack number 1..7 (handles z81/z82/z91/z92 reuse acts). */
static int zoneAssetIndex(int zone, int act) {
    if (zone >= 0 && zone <= 6) return zone + 1;
    if (zone == 7) return act == 1 ? 3 : 1; /* z81->Z1, z82->Z3 */
    if (zone == 8) return act == 1 ? 5 : 4; /* z91->Z4, z92->Z5 */
    return 1;
}
static void bossHelpHook(void *, s32 kind, s32 a, s32) {
    if (kind == BOSS_HELP_CREATE) BossHelp_Create((u32)a);
    else if (kind == BOSS_HELP_DESTROY) BossHelp_Destroy();
}
static void bossPlayerBoxFlagsHook(void *, DcPlayer *p, s32 box, u16 clear, u16 set) {
    if (!p) return;
    ObjPlayerCtx *ctx = obj_player_ctx(p);
    if (!ctx) return;
    ObjBox *b = (box == 1) ? &ctx->atk : &ctx->body;
    b->flags = (u16)((b->flags & ~clear) | set);
}
static void bossClearedHook(void *) {
    if (s_hasUi) ui_stage_exit(OBJ_EXIT_CLEAR_DEMO);
}
#endif

static bool isStageTransientTag(const char tag[4], bool isBoss) {
    if (tag[0] == 'C' && tag[1] == 'H' && tag[2] == 'R' && (tag[3] == 'E' || tag[3] == 'O' || (isBoss && tag[3] == '0')))
        return true;
    if (tag[0] == 'B' && tag[1] == 'G' &&
        ((tag[2] == 'P' && tag[3] == 'L') || (tag[2] == 'C' && tag[3] == 'H') || (tag[2] == 'A' && tag[3] == 'P')))
        return true;
    if (tag[0] == 'V' && tag[1] == 'R' && tag[2] == 'A' && tag[3] == 'M') return true;
    if (tag[0] == 'C' && tag[1] == 'L' && tag[2] == 'U' && tag[3] == 'T') return true;
    return false;
}

static void writeLe16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void writeLe32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

/* Bind rlvl_header_t (allocated BEFORE pak in PackArena so all section offsets are positive!) in-place! */
bool bindStageFromRpak(rlvl_header_t *hdr, const uint8_t *pak, uint32_t pakSize) {
    uint32_t infoLen = 0, blksLen = 0, layaLen = 0, laybLen = 0;
    uint32_t colhLen = 0, colwLen = 0, colaLen = 0, colxLen = 0, spltLen = 0;
    uint32_t objLen = 0, objrLen = 0, rngLen = 0, rngrLen = 0, decLen = 0, decrLen = 0;
    const uint8_t *info = rpakSec(pak, pakSize, "INFO", &infoLen);
    const uint8_t *blks = rpakSec(pak, pakSize, "BLKS", &blksLen);
    const uint8_t *laya = rpakSec(pak, pakSize, "LAYA", &layaLen);
    const uint8_t *layb = rpakSec(pak, pakSize, "LAYB", &laybLen);
    const uint8_t *colh = rpakSec(pak, pakSize, "COLH", &colhLen);
    const uint8_t *colw = rpakSec(pak, pakSize, "COLW", &colwLen);
    const uint8_t *cola = rpakSec(pak, pakSize, "COLA", &colaLen);
    const uint8_t *colx = rpakSec(pak, pakSize, "COLX", &colxLen);
    const uint8_t *splt = rpakSec(pak, pakSize, "SPLT", &spltLen);
    const uint8_t *objs = rpakSec(pak, pakSize, "OBJS", &objLen);
    const uint8_t *objr = rpakSec(pak, pakSize, "OBJR", &objrLen);
    const uint8_t *rngs = rpakSec(pak, pakSize, "RNGS", &rngLen);
    const uint8_t *rngr = rpakSec(pak, pakSize, "RNGR", &rngrLen);
    const uint8_t *deco = rpakSec(pak, pakSize, "DECO", &decLen);
    const uint8_t *decr = rpakSec(pak, pakSize, "DECR", &decrLen);
    if (!hdr || !info || infoLen < 36 || !blks || !laya || !layb || !colh || !colw || !cola || !colx) return false;

    const uint8_t *base = reinterpret_cast<const uint8_t *>(hdr);
    memset(hdr, 0, sizeof(*hdr));
    hdr->magic = RLVL_MAGIC;
    hdr->version = RLVL_VERSION;
    hdr->header_size = sizeof(*hdr);
    hdr->stage = info[0];
    hdr->zone = info[1];
    hdr->act = info[2];
    hdr->flags = info[3];
    hdr->width_blocks = le16(info + 4);
    hdr->height_blocks = le16(info + 6);
    hdr->num_blocks = le16(info + 8);
    hdr->num_chars = le16(info + 10);
    hdr->region_cols = info[12];
    hdr->region_rows = info[13];
    hdr->num_objects = le32(info + 16);
    hdr->num_rings = le32(info + 20);
    hdr->num_decor = le32(info + 24);

    auto setSec = [&](int id, const uint8_t *ptr, uint32_t len) {
        if (ptr && len && ptr >= base) {
            hdr->sec[id].offset = (uint32_t)(ptr - base);
            hdr->sec[id].size = len;
        }
    };
    setSec(RLVL_SEC_BLOCKS, blks, blksLen);
    setSec(RLVL_SEC_LAYER_A, laya + 4, layaLen > 4 ? layaLen - 4 : 0);
    setSec(RLVL_SEC_LAYER_B, layb + 4, laybLen > 4 ? laybLen - 4 : 0);
    setSec(RLVL_SEC_COLL_HEIGHT, colh, colhLen);
    setSec(RLVL_SEC_COLL_WIDTH, colw, colwLen);
    setSec(RLVL_SEC_COLL_ANGLE, cola, colaLen);
    setSec(RLVL_SEC_COLL_ATTR, colx, colxLen);
    setSec(RLVL_SEC_SPLIT, splt + 4, spltLen > 4 ? spltLen - 4 : 0);
    setSec(RLVL_SEC_OBJECTS, objs, objLen);
    setSec(RLVL_SEC_OBJ_REGION, objr, objrLen);
    setSec(RLVL_SEC_RINGS, rngs, rngLen);
    setSec(RLVL_SEC_RING_REGION, rngr, rngrLen);
    setSec(RLVL_SEC_DECOR, deco, decLen);
    setSec(RLVL_SEC_DECOR_REGION, decr, decrLen);
    s_hdr = hdr;

    memset(&s_map, 0, sizeof(s_map));
    s_map.hdr = hdr;
    s_map.blocks = reinterpret_cast<const uint16_t *>(blks);
    s_map.layer[0] = reinterpret_cast<const uint16_t *>(laya + 4);
    s_map.layer[1] = reinterpret_cast<const uint16_t *>(layb + 4);
    s_map.height = reinterpret_cast<const int8_t *>(colh);
    s_map.width = reinterpret_cast<const int8_t *>(colw);
    s_map.angle = cola;
    s_map.attr = colx;
    s_map.left = 0;
    s_map.top = 0;
    s_map.right = (int32_t)hdr->width_blocks * RLVL_BLOCK_PX;
    s_map.bottom = (int32_t)hdr->height_blocks * RLVL_BLOCK_PX;

    dcp_bind_map(&s_map);
    memset(&g_dcp_world, 0, sizeof(g_dcp_world));
    g_dcp_world.zone = hdr->zone;
    g_dcp_world.act = hdr->act;
    g_dcp_world.mode = 0;
    g_dcp_world.flags = 1 | 0x20;
    g_dcp_world.objmgr = 0x18;
    g_dcp_world.lives = 3;
    g_dcp_world.map_right = s_map.right;
    g_dcp_world.death_y = s_map.bottom;
    g_dcp_world.timescale = 0x100;

    int32_t sx = 128, sy = 768;
    if (objs) {
        const uint32_t cnt = objLen / 12u;
        for (uint32_t i = 0; i < cnt; i++) {
            const uint8_t *o = objs + i * 12u;
            if (le16(o + 4) == 0x72u) {
                sx = le16(o + 0);
                sy = le16(o + 2);
                break;
            }
        }
    }
    g_dcp_world.check_x = sx;
    g_dcp_world.check_y = sy;
    memset(&s_player, 0, sizeof(s_player));
    dcp_player_create(&s_player, s_chara, 0, sx, sy);
#if SR_TEST
    s_player.rings = 10;
#endif
    s_camX = sx - 120;
    s_camY = sy - 140;
    if (s_camX < 0) s_camX = 0;
    if (s_camY < 0) s_camY = 0;
    s_userInputSeen = false;
    return true;
}

}  // namespace

bool coreStart(const uint8_t *ftb, uint32_t files, psyqo::CDRomDevice *cd) {
    s_ready = s_hasStage = s_hasModel = s_hasObj = s_hasUi = s_hasAudio = false;
#if SR_MODEL_BENCH
    s_isBoss = s_isExtraBoss = s_bossStarted = false;
#endif
    g_srCoreOk = 0; g_srCoreVcacheOk = 0; g_srCoreTick = 0; g_srCoreSimLines = 0; g_srCoreSimMax = 0;
    s_crc = 0xffffffffu;
    s_prevButtons = 0;
    s_prevInButtons = 0;
#if SR_MODEL_BENCH
    s_goalHeld = -1;
    s_screenFlash = 0;
#endif
    if (!ftb || !cd || files == 0) return false;
    sr_ftbBind(ftb, files);

    uint32_t lba = 0, sz = 0;
    if (g_arena[kArPack].room() == 0) arenaInit();
    chainSetExternalArena(nullptr, nullptr, 0);
    arenaSetMergedPackPool(false);
    g_arena[kArPack].reset();
    g_arena[kArPool].reset();
    g_arena[kArOverlay].reset();
    SR_DBG(sr_dbgVramReset());

    /* Run vcache self-test BEFORE uploading BAC/3D-gimmick VRAM pages at (896..1023, 256..511). */
    if (vcacheSelfTest()) g_srCoreVcacheOk = 1;

#if SR_MODEL_BENCH
    /* --- P12 Extra Boss (Egg Salamander, stage 26): self-contained 3D flight mode --- */
    if (sr_ftbFind("BEX.PAK", &lba, &sz) && sz >= 2048) {
        arenaSetMergedPackPool(true);
        g_arena[kArPack].reset();
        g_arena[kArOverlay].reset();
        uint32_t bLba = lba, bSz = sz;
        if (!sr_ftbFind("BOSSEX.OVL", &lba, &sz) || sz == 0) { printf("SRUSH core: BOSSEX.OVL missing\n"); return false; }
        const uint32_t ovlAligned = (sz + 2047u) & ~2047u;
        uint8_t *ovlDst = g_arena[kArOverlay].alloc(ovlAligned, 64);
        if (!ovlDst || !sr_cdReadBlocking(lba, ovlAligned >> 11, ovlDst)) { printf("SRUSH core: BOSSEX.OVL fail\n"); return false; }
        syscall_flushCache();

        if (!sr_ftbFind("TRIG.BIN", &lba, &sz) || sz < 16640) return false;
        uint8_t *trigBuf = g_arena[kArPack].alloc((sz + 2047u) & ~2047u, 64);
        if (!trigBuf || !sr_cdReadBlocking(lba, (sz + 2047u) >> 11, trigBuf)) return false;
        const s16 *trig = reinterpret_cast<const s16 *>(trigBuf);
        dcp_set_trig(trig, trig + 8192);

#if SR_AUDIO
        audio_init();
        sound_init();
        sound_hooks_install();
        bgm_init();
        {
            if (sound_load_bank("ze") == 0) s_hasAudio = true;
            bgm_set_context("ze");
            sound_hooks_reset_players();
        }
#endif
        /* Load BSPR.PAK (ex_fix_moji, itm_ring, ex_vs) into OverlaySlot */
        if (sr_ftbFind("BSPR.PAK", &lba, &sz) && sz >= 2048) {
            uint8_t *pm = g_arena[kArOverlay].mark();
            uint8_t *hdrSec = g_arena[kArOverlay].alloc(2048, 64);
            uint32_t sprResAligned = 0;
            if (hdrSec && sr_cdReadBlocking(lba, 1, hdrSec) &&
                hdrSec[0] == 'R' && hdrSec[1] == 'P' && hdrSec[2] == 'A' && hdrSec[3] == 'K') {
                const uint16_t nsec = le16(hdrSec + 6);
                uint32_t resEnd = 0;
                for (uint16_t si = 0; si < nsec && 32u + (si + 1u) * 16u <= 2048u; si++) {
                    const uint8_t *e = hdrSec + 32u + si * 16u;
                    if (memcmp(e, "VFS0", 4) == 0 || memcmp(e, "STBL", 4) == 0) {
                        const uint32_t end = le32(e + 4) + le32(e + 8);
                        if (end > resEnd) resEnd = end;
                    }
                }
                sprResAligned = (resEnd + 2047u) & ~2047u;
            }
            g_arena[kArOverlay].release(pm);
            if (sprResAligned > 0) {
                uint8_t *sprRes = g_arena[kArOverlay].alloc(sprResAligned, 64);
                uint8_t *sm = g_arena[kArPack].mark();
                uint8_t *scr = g_arena[kArPack].alloc(32768, 64);
                if (sprRes && scr) ps1SprUploadFromCd(lba, sz, sprRes, sprResAligned, scr, nullptr);
                g_arena[kArPack].release(sm);
            }
        }

        /* Load BEX.PAK into merged Pack+Pool arena (844 KiB), using top 32 KiB of PackArena as transient CD scratch */
        bossPakReset();
        if (!bossPakAllocWork()) { printf("SRUSH core: BEX work alloc fail\n"); return false; }
        uint32_t resUsed = 0;
        uint8_t *bexDst = g_arena[kArPack].mark();
        const uint32_t bexRoom = g_arena[kArPack].room();
        const uint32_t bexCap = (bexRoom > 32768u) ? ((bexRoom - 32768u) & ~63u) : 0u;
        uint8_t *scr = bexCap ? (bexDst + bexCap) : nullptr;
        if (!scr || !bossPakLoadFromCd(bLba, bSz, bexDst, bexCap, scr, &resUsed)) {
            printf("SRUSH core: BEX.PAK load fail (cap=%u)\n", (unsigned)bexCap);
            return false;
        }
        g_arena[kArPack].alloc(resUsed, 64);

        /* Reuse built-in 58 KiB s_arenaBuf as buf0 + allocate 58 KiB buf1 from PackArena ->
         * full 2 x 14,848-word double-buffered OT while leaving >= 158 KiB for ZEXD + ExHeap + palettes! */
        constexpr uint32_t kBossOtWords = 14848u;
        if (g_arena[kArPack].room() > 148u * 1024u + kBossOtWords * 4u) {
            uint32_t *b1 = reinterpret_cast<uint32_t *>(g_arena[kArPack].alloc(kBossOtWords * 4u, 64));
            if (b1) chainEnableBossDoubleBuf(b1, kBossOtWords);
        }

#if SR_AUDIO
        g_boss_hooks.music = bgm_boss_music_hook;
        g_boss_hooks.music_stop = bgm_boss_music_stop_hook;
        g_boss_hooks.music_fade = bgm_boss_music_fade_hook;
        g_boss_hooks.music_volume = bgm_boss_music_volume_hook;
        g_boss_hooks.sfx = sound_boss_sfx;
        g_boss_hooks.voice = sound_boss_voice;
        g_boss_hooks.sfx_handle = sound_boss_sfx_handle;
        g_boss_hooks.sfx_stop = sound_boss_sfx_stop;
        g_boss_hooks.sfx_volume = sound_boss_sfx_volume;
#endif
        ui_set_paths("/cd/ui", "/cd/sprites");
        s_hasUi = (ui_init() == 0);
        if (s_hasUi) {
            ui_hud_layout(1, 16, 12, 304, 228);
#if SR_AUDIO
            g_ui_hooks.sfx = bgm_ui_sfx_hook;
            g_ui_hooks.music_pause = bgm_ui_music_pause_hook;
#endif
        }
        s_exPauseOpen = false;
        boss_extra_set_lives(3, 3);
        boss_extra_set_difficulty(1);
        if (boss_extra_init(0) != 0) {
            printf("SRUSH core: boss_extra_init fail\n");
            return false;
        }
        s_stageName = "bex";
        s_isExtraBoss = true;
        s_ready = true;
        g_srCoreOk = 1;
        printf("SRUSH core: Extra Boss (Egg Salamander) ready! res=%uK ui=%d aud=%d\n",
               (unsigned)(resUsed >> 10), (int)s_hasUi, (int)s_hasAudio);
        return true;
    }

    /* Detect stage boss disc (Z13..Z73, ZF3) vs normal act disc (Z11..Z92). */
    struct BossDiscSpec {
        const char *stgPak, *name, *ovlFile, *bossPak;
        void (*regFn)(void);
    };
    static const BossDiscSpec kBossSpecs[] = {
        {"Z13.PAK", "z13", "BOSS1.OVL", "B1.PAK", boss1_ovl_register},
        {"Z23.PAK", "z23", "BOSS2.OVL", "B2.PAK", boss2_ovl_register},
        {"Z33.PAK", "z33", "BOSS3.OVL", "B3.PAK", boss3_ovl_register},
        {"Z43.PAK", "z43", "BOSS4.OVL", "B4.PAK", boss4_ovl_register},
        {"Z53.PAK", "z53", "BOSS1.OVL", "B5.PAK", boss1_ovl_register},
        {"Z63.PAK", "z63", "BOSS6.OVL", "B6.PAK", boss6_ovl_register},
        {"Z73.PAK", "z73", "BOSS7.OVL", "B7.PAK", boss7_ovl_register},
        {"ZF3.PAK", "zf3", "BOSSF.OVL", "BF.PAK", bossf_ovl_register},
    };
    const BossDiscSpec *bossSpec = nullptr;
    for (unsigned bi = 0; bi < sizeof(kBossSpecs) / sizeof(kBossSpecs[0]); bi++) {
        if (sr_ftbFind(kBossSpecs[bi].stgPak, &lba, &sz)) {
            bossSpec = &kBossSpecs[bi];
            break;
        }
    }

    /* 0. Load overlay into 0x801C0000: BOSS<N>.OVL on boss stages, else ZONES.OVL on normal stages. */
    if (bossSpec) {
        if (!sr_ftbFind(bossSpec->ovlFile, &lba, &sz) || sz == 0) {
            printf("SRUSH core: %s missing\n", bossSpec->ovlFile);
            return false;
        }
        const uint32_t ovlAligned = (sz + 2047u) & ~2047u;
        uint8_t *ovlDst = g_arena[kArOverlay].alloc(ovlAligned, 64);
        if (!ovlDst || !sr_cdReadBlocking(lba, ovlAligned >> 11, ovlDst)) {
            printf("SRUSH core: %s load fail (%u B)\n", bossSpec->ovlFile, (unsigned)sz);
            return false;
        }
        syscall_flushCache();
        bossSpec->regFn();
    } else if (sr_ftbFind("ZONES.OVL", &lba, &sz) && sz > 0) {
        const uint32_t ovlAligned = (sz + 2047u) & ~2047u;
        uint8_t *ovlDst = g_arena[kArOverlay].alloc(ovlAligned, 64);
        if (!ovlDst || !sr_cdReadBlocking(lba, ovlAligned >> 11, ovlDst)) {
            printf("SRUSH core: ZONES.OVL load fail (%u B)\n", (unsigned)sz);
            return false;
        }
        syscall_flushCache();
    }
#endif

    /* 1. Read TRIG.BIN, PHYS.BIN, and auto-detect stage PAK (Z11..Z72, Z81..Z92). */
    if (!sr_ftbFind("TRIG.BIN", &lba, &sz) || sz < 16640) { printf("SRUSH core: TRIG fail\n"); return false; }
    uint8_t *trigBuf = g_arena[kArPack].alloc((sz + 2047u) & ~2047u, 64);
    if (!trigBuf || !sr_cdReadBlocking(lba, (sz + 2047u) / 2048u, trigBuf)) { printf("SRUSH core: TRIG read\n"); return false; }

    if (!sr_ftbFind("PHYS.BIN", &lba, &sz) || sz < 64) { printf("SRUSH core: PHYS fail\n"); return false; }
    uint8_t *physBuf = g_arena[kArPack].alloc((sz + 2047u) & ~2047u, 64);
    if (!physBuf || !sr_cdReadBlocking(lba, (sz + 2047u) / 2048u, physBuf)) { printf("SRUSH core: PHYS read\n"); return false; }
    const uint32_t physSz = sz;

    s_chara = (sr_ftbFind("BLZ.PAK", &lba, &sz) || sr_ftbFind("BLZ.TAG", &lba, &sz)) ? 1 : 0;
    static const struct { const char *pak; const char *name; } kStages[] = {
        {"Z11.PAK", "z11"}, {"Z12.PAK", "z12"}, {"Z21.PAK", "z21"}, {"Z22.PAK", "z22"},
        {"Z31.PAK", "z31"}, {"Z32.PAK", "z32"}, {"Z41.PAK", "z41"}, {"Z42.PAK", "z42"},
        {"Z51.PAK", "z51"}, {"Z52.PAK", "z52"}, {"Z61.PAK", "z61"}, {"Z62.PAK", "z62"},
        {"Z71.PAK", "z71"}, {"Z72.PAK", "z72"}, {"Z81.PAK", "z81"}, {"Z82.PAK", "z82"},
        {"Z91.PAK", "z91"}, {"Z92.PAK", "z92"},
    };
    bool foundStage = false;
#if SR_MODEL_BENCH
    if (bossSpec && sr_ftbFind(bossSpec->stgPak, &lba, &sz)) {
        s_stageName = bossSpec->name;
        foundStage = true;
    }
#endif
    for (unsigned si = 0; !foundStage && si < sizeof(kStages) / sizeof(kStages[0]); si++) {
        if (sr_ftbFind(kStages[si].pak, &lba, &sz)) {
            s_stageName = kStages[si].name;
            foundStage = true;
            break;
        }
    }
    if (!foundStage) { printf("SRUSH core: stage PAK missing\n"); return false; }

    rlvl_header_t *hdrBuf = reinterpret_cast<rlvl_header_t *>(g_arena[kArPack].alloc(sizeof(rlvl_header_t), 64));
    /* Read full Z*.PAK transiently into PoolArena, upload VRAM/palettes & cache CHRE/CHRO/BGAP,
     * then compact ONLY resident sections (4-byte aligned, stripping 2048-B sector padding + VRAM tail)
     * into PackArena so even z61.PAK fits with headroom! */
    uint8_t *stgTmp = g_arena[kArPool].alloc((sz + 2047u) & ~2047u, 64);
    if (!hdrBuf || !stgTmp || !sr_cdReadBlocking(lba, (sz + 2047u) / 2048u, stgTmp)) {
        printf("SRUSH core: stage read fail\n"); return false;
    }
    const uint32_t stgFullSz = sz;
    if (stageParse(s_stage, stgTmp, stgFullSz)) {
#if SR_MODEL_BENCH
        if (bossSpec) s_hasStage = true; /* Bosses are 100% 3D arenas + skyboxes (skip 2D tile VRAM upload) */
        else
#endif
        if (stageUpload(s_stage)) s_hasStage = true;
    }

    const bool dropChr0 =
#if SR_MODEL_BENCH
        (bossSpec != nullptr);
#else
        false;
#endif
    unsigned keptCount = 0;
    uint32_t dataBytes = 0;
    for (unsigned si = 0; si < s_stage.count; si++) {
        if (isStageTransientTag(s_stage.sections[si].tag, dropChr0)) continue;
        keptCount++;
        dataBytes += (s_stage.sections[si].size + 3u) & ~3u;
    }
    const uint32_t hdrBytes = 32u + keptCount * 16u;
    const uint32_t stgResSz = hdrBytes + dataBytes;
    uint8_t *stgBuf = g_arena[kArPack].alloc(stgResSz, 64);
    if (!stgBuf) { printf("SRUSH core: stage pack arena fail (%u B)\n", (unsigned)stgResSz); return false; }
    memset(stgBuf, 0, hdrBytes);
    stgBuf[0] = 'R'; stgBuf[1] = 'P'; stgBuf[2] = 'A'; stgBuf[3] = 'K';
    writeLe16(stgBuf + 4, 1);
    writeLe16(stgBuf + 6, (uint16_t)keptCount);
    writeLe32(stgBuf + 8, stgResSz);
    uint32_t curOff = hdrBytes;
    unsigned dstIdx = 0;
    for (unsigned si = 0; si < s_stage.count; si++) {
        StageSection &sec = s_stage.sections[si];
        if (isStageTransientTag(sec.tag, dropChr0)) {
            sec.data = nullptr;
            continue;
        }
        uint8_t *ent = stgBuf + 32u + dstIdx * 16u;
        ent[0] = (uint8_t)sec.tag[0]; ent[1] = (uint8_t)sec.tag[1];
        ent[2] = (uint8_t)sec.tag[2]; ent[3] = (uint8_t)sec.tag[3];
        writeLe32(ent + 4, curOff);
        writeLe32(ent + 8, sec.size);
        writeLe32(ent + 12, 0);
        memcpy(stgBuf + curOff, sec.data, sec.size);
        sec.data = stgBuf + curOff;
        curOff += (sec.size + 3u) & ~3u;
        dstIdx++;
    }
    s_stage.image = stgBuf;
    s_stage.size = stgResSz;
    g_arena[kArPool].reset();
    const uint32_t stgSz = stgResSz;

    /* 2. Bind player trig/physics + stage collision in-place (sets g_dcp_world.zone/act!). */
    const s16 *trig = reinterpret_cast<const s16 *>(trigBuf);
    dcp_set_trig(trig, trig + 8192);
    if (dcp_set_physics(physBuf, physSz) != 2) { printf("SRUSH core: phys bind fail\n"); return false; }
    if (!bindStageFromRpak(hdrBuf, stgBuf, stgSz)) { printf("SRUSH core: stage bind fail\n"); return false; }

#if SR_MODEL_BENCH
    /* On stage bosses, absorb empty PoolArena into PackArena (828 KiB contiguous) so
     * stage+M06+B7/BF all coexist with ~200 KiB headroom! */
    if (bossSpec) arenaExtendPackIntoPool();
#if SR_AUDIO
    /* 3. Preload SPU CORE/JINGLE/zone SRB FIRST while OverlaySlot has ~146 KiB free for 34 KiB streaming scratch! */
    audio_init();
    sound_init();
    sound_hooks_install();
    bgm_init();
    {
        const char *sdat = sound_stage_sdat(g_dcp_world.zone, g_dcp_world.act, s_chara);
        if (sdat && sound_load_bank(sdat) == 0) s_hasAudio = true;
        sound_hooks_reset_players();
    }
#endif

    /* 4. Load 3D player model (SON/BLZ) into PoolArena (or merged PackArena on bosses) and stream VRAM tail. */
    uint8_t *modBuf = nullptr;
    uint32_t modResSz = 0, modFileSz = 0, modLba = 0;
    const char *modFile = s_chara ? "BLZ.PAK" : "M06.PAK";
    if (!sr_ftbFind(modFile, &lba, &sz)) modFile = "M06.PAK";
    Arena &modArena = bossSpec ? g_arena[kArPack] : g_arena[kArPool];
    if (sr_ftbFind(modFile, &lba, &sz) && sz >= 2048) {
        uint8_t *probeMark = modArena.mark();
        uint8_t *hdrSec = modArena.alloc(2048, 64);
        if (hdrSec && sr_cdReadBlocking(lba, 1, hdrSec) &&
            hdrSec[0] == 'R' && hdrSec[1] == 'P' && hdrSec[2] == 'A' && hdrSec[3] == 'K') {
            uint32_t resBytes = sz;
            const uint16_t nsec = le16(hdrSec + 6);
            for (uint16_t si = 0; si < nsec && 32u + (si + 1u) * 16u <= 2048u; si++) {
                const uint8_t *e = hdrSec + 32u + si * 16u;
                if (e[0] == 'M' && e[1] == 'T' && e[2] == 'P' && (e[3] == 'G' || e[3] == 'L')) {
                    const uint32_t off = le32(e + 4);
                    if (off < resBytes) resBytes = off;
                }
            }
            modArena.release(probeMark);
            const uint32_t resAligned = (resBytes + 2047u) & ~2047u;
            modBuf = modArena.alloc(resAligned, 64);
            if (modBuf && sr_cdReadBlocking(lba, resAligned >> 11, modBuf)) {
                modResSz = resBytes;
                modFileSz = sz;
                modLba = lba;
            }
        } else {
            modArena.release(probeMark);
        }
    }
    if (modBuf && modResSz && pm1LoadResident(modBuf, modResSz, modFileSz)) {
        pm1SetVramBase(896, 0, 2, 505);
        uint8_t *ovlMark = g_arena[kArOverlay].mark();
        uint8_t *vramScratch = g_arena[kArOverlay].alloc(32768, 64);
        if (vramScratch && pm1UploadFromCd(modLba, vramScratch)) {
            pm1PlayerAttach(&s_player);
            s_hasModel = true;
        }
        g_arena[kArOverlay].release(ovlMark);
    }

    /* 5. Stream BSPR.PAK (on bosses) or Z<N>SPR.PAK (on acts) into OverlaySlot + VRAM pages via 32 KiB scratch. */
    bool sprOk = false;
    const int zIdx = zoneAssetIndex(g_dcp_world.zone, g_dcp_world.act);
    char sprName[16] = "Z1SPR.PAK";
    if (bossSpec) {
        strcpy(sprName, "BSPR.PAK");
    } else {
        sprName[1] = (char)('0' + zIdx);
    }
    if (!sr_ftbFind(sprName, &lba, &sz)) sr_ftbFind("LSSPR.PAK", &lba, &sz);
    if (lba != 0 && sz >= 2048) {
        uint8_t *probeMark = g_arena[kArOverlay].mark();
        uint8_t *hdrSec = g_arena[kArOverlay].alloc(2048, 64);
        uint32_t sprResAligned = 0;
        if (hdrSec && sr_cdReadBlocking(lba, 1, hdrSec) &&
            hdrSec[0] == 'R' && hdrSec[1] == 'P' && hdrSec[2] == 'A' && hdrSec[3] == 'K') {
            const uint16_t nsec = le16(hdrSec + 6);
            uint32_t resEnd = 0;
            for (uint16_t si = 0; si < nsec && 32u + (si + 1u) * 16u <= 2048u; si++) {
                const uint8_t *e = hdrSec + 32u + si * 16u;
                if (memcmp(e, "VFS0", 4) == 0 || memcmp(e, "STBL", 4) == 0) {
                    const uint32_t end = le32(e + 4) + le32(e + 8);
                    if (end > resEnd) resEnd = end;
                }
            }
            sprResAligned = (resEnd + 2047u) & ~2047u;
        }
        g_arena[kArOverlay].release(probeMark);
        if (sprResAligned > 0) {
            uint8_t *sprRes = g_arena[kArOverlay].alloc(sprResAligned, 64);
            uint8_t *scrMark = g_arena[kArOverlay].mark();
            uint8_t *scr = g_arena[kArOverlay].alloc(32768, 64);
            if (sprRes && scr) {
                sprOk = ps1SprUploadFromCd(lba, sz, sprRes, sprResAligned, scr, nullptr);
            }
            g_arena[kArOverlay].release(scrMark);
        }
    }

    /* 6. On boss stages: load B<N>.PAK into PackArena & upload boss VRAM/CLUTs; else load optional Z<N>GMK.PAK. */
    pm1ClearGmk();
    bool hasGmk = false;
    if (bossSpec) {
        if (sr_ftbFind(bossSpec->bossPak, &lba, &sz) && sz >= 2048) {
            bossPakReset();
            bossPakAllocWork();
            uint8_t *scrMark = g_arena[kArOverlay].mark();
            uint8_t *scr = g_arena[kArOverlay].alloc(32768, 64);
            uint8_t *bDst = g_arena[kArPack].mark();
            uint32_t bCap = g_arena[kArPack].room();
            if (!scr && bCap > 32768u) {
                scr = bDst + ((bCap - 32768u) & ~63u);
                bCap = (uint32_t)(scr - bDst);
            }
            uint32_t bResUsed = 0;
            if (scr && bossPakLoadFromCd(lba, sz, bDst, bCap, scr, &bResUsed)) {
                g_arena[kArPack].alloc(bResUsed, 64);
                printf("SRUSH core: %s ok (%uK, room=%uK)\n", bossSpec->bossPak,
                       (unsigned)(bResUsed >> 10), (unsigned)(g_arena[kArPack].room() >> 10));
                /* Reuse built-in 58 KiB s_arenaBuf as buf0 + allocate 58 KiB buf1 from PackArena ->
                 * full 2 x 14,848-word double-buffered OT on ALL stage bosses (including Boss 7 & Final Boss!)
                 * while leaving 50..216 KiB for boss model palettes & effects! */
                constexpr uint32_t kBossOtWords = 14848u;
                if (g_arena[kArPack].room() > 40u * 1024u + kBossOtWords * 4u) {
                    uint32_t *b1 = reinterpret_cast<uint32_t *>(g_arena[kArPack].alloc(kBossOtWords * 4u, 64));
                    if (b1) chainEnableBossDoubleBuf(b1, kBossOtWords);
                }
            } else {
                printf("SRUSH core: %s load fail (cap=%u)\n", bossSpec->bossPak, (unsigned)bCap);
            }
            g_arena[kArOverlay].release(scrMark);
        }
    } else {
        char gmkName[16] = "Z1GMK.PAK";
        gmkName[1] = (char)('0' + zIdx);
        if (sr_ftbFind(gmkName, &lba, &sz) && sz >= 2048) {
            uint8_t *probeMark = g_arena[kArOverlay].mark();
            uint8_t *hdrSec = g_arena[kArOverlay].alloc(2048, 64);
            uint32_t gmkResAligned = 0;
            if (hdrSec && sr_cdReadBlocking(lba, 1, hdrSec) &&
                hdrSec[0] == 'R' && hdrSec[1] == 'P' && hdrSec[2] == 'A' && hdrSec[3] == 'K') {
                const uint16_t nsec = le16(hdrSec + 6);
                uint32_t resEnd = 0;
                for (uint16_t si = 0; si < nsec && 32u + (si + 1u) * 16u <= 2048u; si++) {
                    const uint8_t *e = hdrSec + 32u + si * 16u;
                    if (memcmp(e, "MTPG", 4) != 0 && memcmp(e, "MTPL", 4) != 0) {
                        const uint32_t end = le32(e + 4) + le32(e + 8);
                        if (end > resEnd) resEnd = end;
                    }
                }
                gmkResAligned = (resEnd + 2047u) & ~2047u;
            }
            g_arena[kArOverlay].release(probeMark);
            if (gmkResAligned > 0) {
                uint8_t *gmkRes = g_arena[kArOverlay].alloc(gmkResAligned, 64);
                uint8_t *scrMark = g_arena[kArOverlay].mark();
                uint8_t *scr = g_arena[kArOverlay].alloc(32768, 64);
                if (gmkRes && scr) {
                    hasGmk = pm1LoadGmkFromCd(lba, sz, gmkRes, gmkResAligned, scr, nullptr);
                }
                g_arena[kArOverlay].release(scrMark);
            }
        }
    }

    /* 7. Init Dreamcast zonefx, objects, UI, audio BGM, and camera in exact main.c order! */
    if (sprOk) {
        objects_set_paths("/cd/objects", "/cd/sprites");
        ui_set_paths("/cd/ui", "/cd/sprites");
        zonefx_load_data("/cd/zonefx/zonefx.bin");
        s_hasObj = (objects_init(&s_map, reinterpret_cast<const uint8_t *>(s_hdr)) == 0);
        if (s_hasObj) {
            objects_add_player(&s_player);
            objects_set_view_count(3);
            objects_respawn_view();
            objects_set_player_anim_done(s_hasModel ? 0 : 1);
            objects_set_model_sprites(hasGmk ? 0 : 1);
            g_obj_hooks.goal = storyGoalHook;
            g_obj_hooks.effect = ps1ObjEffectHook;
        }
        s_hasUi = (ui_init() == 0);
        if (s_hasUi) {
            ui_hud_layout(1, 16, 12, 304, 228);
            ui_bind_player(&s_player);
            g_ui_game.language = 1; /* English */
            g_ui_game.difficulty = 1;
            g_ui_game.save_lives[0] = g_ui_game.save_lives[1] = 3;
            g_ui_game.save_progress[0] = g_ui_game.save_progress[1] = 0xffff;
#if SR_AUDIO
            g_ui_hooks.music = bgm_ui_music_hook;
            g_ui_hooks.music_pause = bgm_ui_music_pause_hook;
            g_ui_hooks.sfx = bgm_ui_sfx_hook;
            g_ui_hooks.sfx_handle = bgm_ui_sfx_handle_hook;
            g_ui_hooks.sfx_stop = bgm_ui_sfx_stop_hook;
#endif
            ui_stage_start(g_dcp_world.zone, g_dcp_world.act, s_chara);
        }
        if (bossSpec) {
            memset(&g_boss_hooks, 0, sizeof(g_boss_hooks));
            g_boss_hooks.player_box_flags = bossPlayerBoxFlagsHook;
            g_boss_hooks.navi = ui_boss_navi;
            g_boss_hooks.help = bossHelpHook;
            g_boss_hooks.cleared = bossClearedHook;
#if SR_AUDIO
            g_boss_hooks.music = bgm_boss_music_hook;
            g_boss_hooks.music_stop = bgm_boss_music_stop_hook;
            g_boss_hooks.music_fade = bgm_boss_music_fade_hook;
            g_boss_hooks.music_volume = bgm_boss_music_volume_hook;
            g_boss_hooks.sfx = sound_boss_sfx;
            g_boss_hooks.voice = sound_boss_voice;
            g_boss_hooks.sfx_handle = sound_boss_sfx_handle;
            g_boss_hooks.sfx_stop = sound_boss_sfx_stop;
            g_boss_hooks.sfx_volume = sound_boss_sfx_volume;
#endif
            boss_set_difficulty(1);
            printf("SRUSH core: calling boss_init(%d)\n", (int)s_hdr->stage);
            int br = boss_init(s_hdr->stage, reinterpret_cast<const uint8_t *>(s_hdr), &s_player, 1);
            printf("SRUSH core: boss_init -> %d\n", br);
            if (br == 0) {
                s_isBoss = true;
            } else {
                printf("SRUSH core: boss_init(%d) FAILED (%d)\n", (int)s_hdr->stage, br);
            }
        }
#if SR_AUDIO
        /* Start stage BGM after all CD data loads finished (zero mid-act data seeks!). */
        bgm_stage_start(g_dcp_world.zone, g_dcp_world.act, s_chara, &s_player);
#endif
        camera_create(reinterpret_cast<const uint8_t *>(s_hdr), &s_player, g_dcp_world.zone, g_dcp_world.act);
        stageZoneFxAttach(g_dcp_world.zone, g_dcp_world.act);
        camera_apply();
        if (s_hasObj) {
            s32 vx = 0, vy = 0, px2 = 0, py2 = 0;
            camera_get_view(&vx, &vy);
            camera_get_partner_view(&px2, &py2);
            objects_set_view(0, camera_layer(0)->x, camera_layer(0)->y);
            objects_set_view(1, px2, py2);
            objects_set_view(2, vx, vy);
        }
        s_camX = g_cam_x_px - 32;
        s_camY = g_cam_y_px - 24;
        if (s_camX < 0) s_camX = 0;
        if (s_camX > s_map.right - 320) s_camX = s_map.right - 320;
        if (s_camY < 0) s_camY = 0;
        if (s_camY > s_map.bottom - 240) s_camY = s_map.bottom - 240;
        ui_set_camera(s_camX, s_camY);
    }
#endif

    s_ready = true;
    g_srCoreOk = 1;
    g_srCoreX = s_player.x;
    g_srCoreY = s_player.y;
    printf("SRUSH core: %s/%s bound %ux%u start (%d,%d) mod=%d obj=%d ui=%d aud=%d vcache=%u\n",
           s_stageName, s_chara ? "blz" : "son", (unsigned)s_hdr->width_blocks, (unsigned)s_hdr->height_blocks,
           (int)(s_player.x >> 8), (int)(s_player.y >> 8), (int)s_hasModel, (int)s_hasObj, (int)s_hasUi,
           (int)s_hasAudio, (unsigned)g_srCoreVcacheOk);
    return true;
}

void coreTick(uint32_t padButtons) {
    if (!s_ready) return;
    const uint16_t l0 = lines();
    const uint32_t tick = g_srCoreTick;

    uint16_t keys = 0;
#if SR_TEST
    keys = scriptedKeys(tick);
#else
    keys = mapPs1Pad(padButtons);
    if (keys != 0) s_userInputSeen = true;
    if (!s_userInputSeen && tick < 600) keys = scriptedKeys(tick);
#endif
    const uint16_t pressed = (uint16_t)(keys & (uint16_t)~s_prevButtons);
    const uint16_t released = (uint16_t)(s_prevButtons & (uint16_t)~keys);
    s_prevButtons = keys;

#if SR_MODEL_BENCH
    InputState in{};
    in.held = mapPs1ToInputState(padButtons);
    if (!s_userInputSeen && !s_isBoss && !s_isExtraBoss && tick < 600) {
        if (keys & DCP_KEY_RIGHT) in.held |= IN_RIGHT;
        if (keys & DCP_KEY_A)     in.held |= IN_JUMP;
        if (keys & DCP_KEY_Y)     in.held |= IN_BOOST;
    }
    in.pressed = in.held & ~s_prevInButtons;
    in.released = s_prevInButtons & ~in.held;
    s_prevInButtons = in.held;

    if (s_isExtraBoss) {
        if (s_exPauseOpen) {
            const int pr = ui_extra_pause_frame(&in);
            if (pr == 1 || pr == 2) {
                boss_extra_resume();
                s_exPauseOpen = false;
            }
        } else {
            boss_extra_run_frame(&in);
            if (boss_extra_paused()) {
                if (s_hasUi) {
                    ui_extra_pause_open();
                    s_exPauseOpen = true;
                } else {
                    boss_extra_resume();
                }
            }
        }
#if SR_AUDIO
        sound_update();
        audio_update();
#endif
        g_srCoreTick = tick + 1;
        const uint32_t dt = (uint16_t)(lines() - l0);
        g_srCoreSimLines = dt;
        if (dt > g_srCoreSimMax) g_srCoreSimMax = dt;
        return;
    }

    if (s_isBoss && s_hasUi) {
        ui_set_boss_health(boss_health());
        if (!s_bossStarted && ui_titlecard_started()) {
            boss_start();
            s_bossStarted = true;
        }
    }
    if (s_hasUi) ui_update(&in, &s_player);
    const bool frozen = s_hasUi && (ui_is_paused() || ui_world_frozen());
    if (!frozen) {
        if (s_hasObj) {
            camera_update();
            s32 vx = 0, vy = 0, px2 = 0, py2 = 0;
            camera_get_view(&vx, &vy);
            camera_get_partner_view(&px2, &py2);
            objects_set_view(0, camera_layer(0)->x, camera_layer(0)->y);
            objects_set_view(1, px2, py2);
            objects_set_view(2, vx, vy);
            objects_frame_begin();
        }
        if (s_isBoss) boss_update_pre(&s_player);
        uint16_t pKeys = (s_isBoss && !s_userInputSeen) ? 0u : keys;
        uint16_t pPr = (s_isBoss && !s_userInputSeen) ? 0u : pressed;
        uint16_t pRl = (s_isBoss && !s_userInputSeen) ? 0u : released;
        if (s_goalHeld >= 0 && (s_player.pf & 0x200000u)) {
            pKeys = (uint16_t)s_goalHeld;
            pPr = pRl = 0;
        }
        dcp_player_frame(&s_player, pKeys, pPr, pRl);
        if (s_hasObj) camera_player_last(&s_player);
        if (s_hasModel) {
            s32 tsp = 0x1000;
            if (s_hasUi) ui_titlecard_player_draw(&tsp, nullptr, nullptr, nullptr, nullptr, nullptr);
            pm1PlayerSetSlotSpeed(tsp);
            pm1PlayerStep(&s_player, 0);
        }
        if (s_hasObj) {
            objects_update(&s_player);
        }
        if (s_isBoss) boss_update(&s_player);
        if (s_hasObj) camera_frame_end();
    } else {
        if (s_hasModel) pm1PlayerStep(&s_player, 1);
    }
    if (s_screenFlash > 0) s_screenFlash--;
    if (s_hasUi) ui_post_update(&s_player);
    if (s_hasObj) {
        /* Exact Dreamcast main.c:1758 order: StageTitleCard_HoldPlayerX/Y snaps camera before camera_apply(). */
        if (s_hasUi && ui_titlecard_active()) camera_snap_to_player(&s_player);
        camera_apply();
        s_camX = g_cam_x_px - 32;
        s_camY = g_cam_y_px - 24;
        if (s_camX < 0) s_camX = 0;
        if (s_camX > s_map.right - 320) s_camX = s_map.right - 320;
        if (s_camY < 0) s_camY = 0;
        if (s_camY > s_map.bottom - 240) s_camY = s_map.bottom - 240;
        if (s_hasUi) ui_set_camera(s_camX, s_camY);
    }
#if SR_AUDIO
#if SR_AUDIO_TEST
    /* P10 WP4 automated audio verification sequence (Leaf Storm SFX + 1-UP pause/resume +
     * Invincibility + Drowning pause/unpause + Water Palace zero-seek Ch0 <-> Ch1 switch). */
    if (tick == 120) Player_AddLives_Sound(1);                                /* SEQ_1up: pauses XA, resumes on ENVX==0 */
    else if (tick == 270) Player_GiveInvincibility(&s_player);                /* SEQ_muteki on SPU voice 16 */
    else if (tick == 320) StageJingle_Create(&s_player, 0x17);                /* SEQ_brethless on SPU voice 16 */
    else if (tick == 350) bgm_pause_players(1);                               /* pause jingle in-place */
    else if (tick == 370) bgm_pause_players(0);                               /* resume jingle in-place */
    else if (tick == 390) audio_jingle_stop(AUDIO_JINGLE_0, 0);               /* clean jingle stop */
    else if (tick == 400) audio_music_play_layers("z2s__SEQ_2sonic", 0, 0, 127, 0); /* Water Palace dual-layer */
    else if (tick == 460) { audio_music_layer_volume(0, 0, 0); audio_music_layer_volume(1, 127, 0); } /* Ch0 -> Ch1 */
    else if (tick == 520) { audio_music_layer_volume(0, 127, 0); audio_music_layer_volume(1, 0, 0); } /* Ch1 -> Ch0 */
#endif
    sound_update();
    audio_update();
#endif
#else
    dcp_player_frame(&s_player, keys, pressed, released);
    const int32_t targetX = (s_player.x >> 8) - 120;
    const int32_t targetY = (s_player.y >> 8) - 140;
    s_camX += (targetX - s_camX) >> 2;
    s_camY += (targetY - s_camY) >> 2;
    const int32_t maxX = s_map.right - 320;
    const int32_t maxY = s_map.bottom - 240;
    if (s_camX < 0) s_camX = 0;
    if (s_camX > maxX) s_camX = maxX;
    if (s_camY < 0) s_camY = 0;
    if (s_camY > maxY) s_camY = maxY;
#endif

    /* Update rolling CRC-32 trace state. */
    uint32_t c = s_crc;
    c = crc32Update(c, tick);
    c = crc32Update(c, (uint32_t)s_player.x);
    c = crc32Update(c, (uint32_t)s_player.y);
    c = crc32Update(c, (uint32_t)(int32_t)s_player.vel_x);
    c = crc32Update(c, (uint32_t)(int32_t)s_player.vel_y);
    c = crc32Update(c, (uint32_t)(int32_t)s_player.gnd_vel);
    c = crc32Update(c, (uint32_t)s_player.angle);
    c = crc32Update(c, s_player.pf);
    c = crc32Update(c, g_dcp_world.rand_seed);
    s_crc = c;

    g_srCoreCrc = ~c;
    g_srCoreX = s_player.x;
    g_srCoreY = s_player.y;
    g_srCoreVx = s_player.vel_x;
    g_srCoreVy = s_player.vel_y;
    g_srCoreTick = tick + 1;

    const uint32_t dt = (uint16_t)(lines() - l0);
    g_srCoreSimLines = dt;
    if (dt > g_srCoreSimMax) g_srCoreSimMax = dt;
    if (tick == 599) {
        printf("SRUSH core600: crc %08x pos (%d,%d) vel (%d,%d) simMax %u\n", (unsigned)g_srCoreCrc,
               (int)(s_player.x >> 8), (int)(s_player.y >> 8), (int)s_player.vel_x, (int)s_player.vel_y,
               (unsigned)g_srCoreSimMax);
#if SR_MODEL_BENCH
        if (s_isBoss) {
            int psx = 0, psy = 0, potz = 0;
            bool pok = bossCamProject24_8(s_player.x, s_player.y, s_player.z, &psx, &psy, &potz, nullptr);
            printf("SRUSH boss600: started=%d hp=%d pScr=(%d,%d,z=%d,ok=%d) split=(%u,%u,%u,%u) cw=%u co=%u\n",
                   (int)s_bossStarted, boss_health(),
                   psx, psy, potz, (int)pok,
                   (unsigned)g_srDrawSplit[0], (unsigned)g_srDrawSplit[1], (unsigned)g_srDrawSplit[2], (unsigned)g_srDrawSplit[4],
                   (unsigned)g_srChainLastWords, (unsigned)g_srChainOverflows);
        }
#endif
#if SR_AUDIO
        printf("SRUSH aud600: starts=%u stops=%u peak=%u spu=%uB xaStarts=%u xaSw=%u xaPause=%u xaRes=%u forced=%u underrun=%u\n",
               (unsigned)g_srSndStarts, (unsigned)g_srSndStops, (unsigned)g_srSndVoicePeak,
               (unsigned)g_srSndSpuBytes, (unsigned)g_srXaStarts, (unsigned)g_srXaLayerSwitches,
               (unsigned)g_srXaPauses, (unsigned)g_srXaResumes, (unsigned)g_srXaForcedStops,
               (unsigned)g_srXaUnderruns);
#endif
    }
}

bool coreIsBoss30Hz() {
#if SR_MODEL_BENCH
    return s_isExtraBoss || (s_isBoss && s_bossStarted);
#else
    return false;
#endif
}

bool coreDraw() {
    if (!s_ready) return false;
#if SR_MODEL_BENCH
    if (s_isExtraBoss) {
        boss_extra_draw(0);
        if (s_exPauseOpen && s_hasUi) ps1UiDraw(0);
        return true;
    }
    if (s_isBoss) {
        /* Update boss 3D camera FIRST so rings, 3D Sonic, and 3D boss share the exact same frame's camera! */
        bossCamUpdate();
        uint16_t t0 = lines();
        if (s_hasUi) ps1UiDraw(s_screenFlash);
        uint16_t t1 = lines();
        if (s_hasObj) ps1ObjectsDrawBoss();
        uint16_t t2 = lines();
        if (s_hasModel) pm1PlayerDrawBoss(&s_player);
        uint16_t t3 = lines();
        bossPs1DrawAll();
#if SR_DEBUG_OVERLAY || SR_PERF
        g_srDrawSplit[0] = (uint16_t)(lines() - t3);
        g_srDrawSplit[1] = (uint16_t)(t2 - t1);
        g_srDrawSplit[2] = (uint16_t)(t3 - t2);
        g_srDrawSplit[3] = 0;
        g_srDrawSplit[4] = (uint16_t)(t1 - t0);
#else
        (void)t0; (void)t1; (void)t2; (void)t3;
#endif
        return true;
    }
#endif
    if (!s_hasStage) return false;
#if SR_DEBUG_OVERLAY || SR_PERF
    uint16_t t0 = lines();
    stageDraw(s_stage, s_camX, s_camY, g_srCoreTick);
    uint16_t t1 = lines();
    g_srDrawSplit[0] = (uint16_t)(t1 - t0);
#if SR_MODEL_BENCH
    if (s_hasObj) ps1ObjectsDraw(s_camX, s_camY);
    uint16_t t2 = lines();
    g_srDrawSplit[1] = (uint16_t)(t2 - t1);
    if (s_hasModel) {
        pm1PlayerDraw(&s_player, s_camX, s_camY);
        uint16_t t3 = lines();
        g_srDrawSplit[2] = (uint16_t)(t3 - t2);
        pm1DrawObjectModels(&s_player, s_camX, s_camY);
        uint16_t t4 = lines();
        g_srDrawSplit[3] = (uint16_t)(t4 - t3);
    }
    uint16_t t5 = lines();
    if (s_hasUi) ps1UiDraw(s_screenFlash);
    g_srDrawSplit[4] = (uint16_t)(lines() - t5);
#endif
#else
    stageDraw(s_stage, s_camX, s_camY, g_srCoreTick);
#if SR_MODEL_BENCH
    if (s_hasObj) ps1ObjectsDraw(s_camX, s_camY);
    if (s_hasModel) {
        pm1PlayerDraw(&s_player, s_camX, s_camY);
        pm1DrawObjectModels(&s_player, s_camX, s_camY);
    }
    if (s_hasUi) ps1UiDraw(s_screenFlash);
#endif
#endif
    return true;
}

void corePrintHud(psyqo::GPU &, psyqo::FontBase &) {}

}  // namespace sr
