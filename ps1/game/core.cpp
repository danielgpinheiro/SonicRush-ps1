/* P08/P09: 1:1 Dreamcast Sonic Rush gameplay core on PS1 (in-place Z11/Z12.PAK binding,
 * full Dreamcast player/camera/zonefx/objects/ui engines, real BAC sprites, 3D GTE Sonic & Blaze). */
#include "game/core.hh"
#include <stdlib.h>
extern "C" char __bss_end;
extern "C" char __sru_specialovl_end[], __sru_cutsceneovl_end[], __sru_cstalk_bss[], __sru_cstalk_end[], __sru_boss7_vars[], __sru_bossf_vars[], __sru_overlay_slot[], __sru_vs_start[], __sru_zonesovl_end[];
extern "C" void sr_heapSpill(int on);
extern volatile uint32_t g_srHeapSpillBytes, g_srHeapSpillFails; /* the heap runs from here to the overlay slot (ps1/heapcap.ld) */
#include "srbuild.h"

#include <stdint.h>
#include <string.h>
#include <common/syscalls/syscalls.h>
#include <psyqo/cdrom-device.hh>
#include <psyqo/xprintf.h>

#include "debug_overlay.h"
#include "gpu_chain.hh"
#include <psyqo/hardware/gpu.hh>
#include "platform/arena.hh"
#include "platform/pad.hh"
#include "platform/cdread.hh"
#include "platform/perf.hh"
#include "platform/vcache.hh"
#include "render/stage.hh"
#include "render/loading.hh"

#if SR_MODEL_BENCH
#include "render/pm1.hh"
#include "render/ps1_spr.hh"
#include "render/boss_ps1.hh"
#include "render/mn_ps1.hh"
#include "render/cs_ps1.hh"
#include "render/sp_ps1.hh"
#include "prof.hh"
#include "platform/stack.hh"
#include "game/vs_ps1.hh"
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
#include "boss/boss7.h"
#include "engine/input.h"
extern "C" {
#include "demo/demo.h"
}
#include "save/save.h"
#include "save/card.h"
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

#if SR_MODEL_BENCH
extern "C" { SrCard g_srCard; int32_t g_srCardFail, g_srCardSwap; }
#endif

extern volatile uint32_t g_srFrame;
namespace sr {

volatile uint32_t g_srCoreOk, g_srCoreVcacheOk, g_srCoreTick, g_srCoreCrc;
volatile int32_t g_srCoreX, g_srCoreY, g_srCoreVx, g_srCoreVy;
volatile uint32_t g_srCoreSimLines, g_srCoreSimMax;
uint32_t g_srPadDirect;
int g_srStickX;
#if SR_MODEL_BENCH
uint32_t g_srVsRaces = 0;
int g_srVsProf = 0;
uint32_t g_srVsLog = 0, g_srVsItem = 0;
const MenusPs1Ops *g_ps1MenusOps = nullptr;
void ps1MenusRegister(const MenusPs1Ops *ops) { g_ps1MenusOps = ops; }
const CutscenePs1Ops *g_ps1CutsceneOps = nullptr;
void ps1CutsceneRegister(const CutscenePs1Ops *ops) { g_ps1CutsceneOps = ops; }
const SpecialPs1Ops *g_ps1SpecialOps = nullptr;
void ps1SpecialRegister(const SpecialPs1Ops *ops) { g_ps1SpecialOps = ops; }
volatile uint32_t g_srMenusActive = 0, g_srSoakCycle = 0, g_srSoakDrift = 0;
#if SR_DEBUG_OVERLAY
extern "C" { volatile uint32_t g_srMenuUnlock = 0; }
#endif
#endif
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
static bool s_hasMenusDisc = false, s_inMenus = false, s_inDemoMode = false;
static DemoInfo s_demoInfo; /* the running attract demo (demo_start) */
#if SR_DEBUG_OVERLAY || SR_TEST
static int32_t s_dbgCrc = 0; /* SRDEBUG crc=N: the draw list's checksum every N stage ticks (A/B of the renderer) */
static bool s_dbgAutoClearArmed = true; /* SRDEBUG autoclear: once per stage (re-armed by startStageInternal) */
#endif
/* P17 Battle Play: the race asked for (startStageInternal reads it while s_vsLoading), and the one running */
static MenuRequest s_vsReq{};
static bool s_vsLoading = false, s_inVs = false;
static InputState s_vsPrev[2];
static uint16_t s_vsPrevKeys[2];
static int s_dbgVs[5] = {-1, 0, 0, 1, 0}; /* SRDEBUG vs=zone,act,c1,c2,cpu: a race at boot (cpu 2: both players) */
static bool startVs(const MenuRequest &r);
static void vsTick(uint32_t pad1, uint32_t pad2);
/* g_dcp_hooks.gravity_flipped = Stage_IsGravityFlipped (DC main.c): Dead Line's acts flip gravity below (act 1) /
 * above (act 2) the split line */
extern "C" s32 Stage_GetSplitLineY(s32 x);
static dcp_bool gravityFlippedHook(void *, s32 x, s32 y) {
    if (g_dcp_world.zone != 6 || g_dcp_world.act >= 2) return DCP_FALSE;
    const s32 l = Stage_GetSplitLineY(x);
    return (g_dcp_world.act == 1 ? y < l : y > l) ? DCP_TRUE : DCP_FALSE;
}
static bool s_audioInited = false, s_saveBackendInited = false;
static bool s_soakMode = false;
/* P15: a full-screen cutscene (CUTSCENE.OVL) runs alone, then the core goes on with s_csAfter */
enum class CsAfter { Menus, Stage, MenusCleared, ZoneMapResume, MenusEnding, BossFight };
static MenuZoneMapResume s_zmResume;   /* CsAfter::ZoneMapResume: where the zone map goes on after its talk */
static CsNext s_csNext = CS_NEXT_NONE; /* the finished cutscene's CsResult.next */
static uint32_t s_csScore = 0, s_csTime = 0; /* CsAfter::MenusCleared: the act results the menus get */
static int s_csLives = 3;
static bool s_inCutscene = false;
static CsAfter s_csAfter = CsAfter::Menus;
static MenuRequest s_csReq;         /* CsAfter::Stage: the stage request the menus made */
static int s_restartLives = -1;     /* pause menu, Restart: the lives the act goes on with (-1: the save's) */
static int s_storyStageNew = 1;     /* StoryProgress_IsStageNew() when the menus asked for the stage */
extern "C" int g_srMenusDbgStory[3];
int g_srMenusDbgStory[3] = {-1, 0, 0};    /* read by MENUS.OVL's opsStart: the story stage set without the menus */
static int s_dbgStory[3] = {-1, 0, 0};    /* SRDEBUG story=zone,act,character: a story stage at boot */
static bool s_inSpecial = false;
/* DC main.c g_ss: what the act gets back after its Special Stage (the DS keeps them in gGameState) */
static struct {
    bool active;
    int16_t rings, tension;
    int32_t ringsTotal;
    uint32_t shield, water, frame, score;
    int x, y, lives, zone, act;
} s_ss;
static bool s_ssPending = false;    /* the special ring took the player (OBJ_EXIT_SPECIAL_STAGE) */
static int s_emeralds = 0;          /* gGameState.unk28: into the save with the lives when the act ends */
static void (*s_prevStageExit)(void *, s32) = nullptr;
static void stageExitHook(void *ctx, s32 kind) {
    if (kind == OBJ_EXIT_SPECIAL_STAGE) {
        s_ssPending = true;
        return;
    }
    if (s_prevStageExit) s_prevStageExit(ctx, kind);
}
static void enterSpecialFromStage();
extern "C" void objects_event_state_move(void *room);
static uint32_t s_ssBytes, s_ssRoom;
/* obj_manager.c, while the stage ends: room for its lists (12 KiB at most) until objects_event_state_move */
extern "C" void *ps1_event_state_room(u32 bytes) {
    s_ssRoom = bytes;
    return sr::chainBorrow(bytes);
}
static bool startSpecialInternal(int stage);
static int s_spProfAt = 1500;
static int32_t s_dbgTalkAt = 0;     /* SRDEBUG talkat=N: the fight's talk (Zone 7, Final Zone) at stage frame N */
static uint8_t s_dbgLives = 0;       /* SRDEBUG lives=N (1..9): a stage starts with so many lives, a test's route does not end in the menus */
static uint16_t s_dbgProgress = 0;  /* SRDEBUG progress=N: the story progress the stage sees (the navigator speaks from 4) */
static int s_dbgSpecial[3] = {-1, 0, 0};  /* SRDEBUG special=stage 0..6,quota,player: a Special Stage at boot */
static int s_dbgCutscene[3] = {-1, 0, 0}; /* SRDEBUG cutscene=kind,id,character: run once before the menus */
static bool startCutsceneInternal(CsKind kind, int id, int zone, int character, const char *returnBank, CsAfter after);
/* P15 D15-2: the zone map's last frame, copied to (448,256) for the talk that runs as a full-screen cutscene */
extern "C" int g_srCsHeldFrame;
extern "C" int g_srFbY;
int g_srCsHeldFrame = 0;
extern "C" int g_srCsTalkOnly;
int g_srCsTalkOnly = 0; /* CUTSCENE.OVL: only the talk's part is in memory (a talk in a boss fight) */
static void holdDisplayedFrame(uint32_t x);
static void startAfterCutscene();
static uint32_t s_soakBaseHeap = 0, s_soakBaseSpu = 0, s_soakStepTick = 0;
static int s_soakPhase = 0; /* 0=Title, 1=Stage, 2=ZoneMap */
static int s_menuLang = 1;  /* default English (1) */
static int s_menuMode = 0, s_menuDiff = 1;
static uint32_t s_demoTicks = 0;
static MenuRequest s_lastReq{};
static int s_goalHeld = -1;
static int s_screenFlash = 0;

/* The DS backup image lives in RAM; MENUS.OVL moves it to and from the memory card (ps1/save/card_ovl.cpp, P16) */
static int ps1SavePresent(void) { return 1; }
static int ps1SaveRead(uint8_t *img, int) {
    if (g_srCard.ramValid) return 0;
    const int r = g_srCard.fetch ? g_srCard.fetch(img) : 1;
    if (r == 0) g_srCard.ramValid = 1;
    return r;
}
static int ps1SaveWrite(const uint8_t *, int) {
    g_srCard.ramValid = 1;
    g_srCard.pending = 1;
    return 0;
}
static void ensureSaveBackend() {
    if (s_saveBackendInited) return;
    s_saveBackendInited = true;
    g_save_backend.present = ps1SavePresent;
    g_save_backend.read = ps1SaveRead;
    g_save_backend.write = ps1SaveWrite;
}

/* P16 WP3: vibration from the state of the stage, once a logic frame. Nothing in the DS game asks for it: boost,
 * damage, launches out of a cannon, rails, screen shakes and boss hits, as the plan lists them. */
static struct { uint32_t pf; void (*state)(DcPlayer *); int32_t boss, rings; } s_rmb;
static void rumbleReset() {
    memset(&s_rmb, 0, sizeof(s_rmb));
    rumbleStop();
}
static void rumbleShake(s32 x, s32 y) {
    const s32 m = (x < 0 ? -x : x) + (y < 0 ? -y : y);
    if (m) rumbleLarge((uint8_t)(m > 12 ? 0xf0 : 0x60 + m * 12), 4);
}
static void rumbleStage(const DcPlayer *w) {
    if (s_inDemoMode) return;
    if ((w->pf & DCP_PF_BOOST) && !(s_rmb.pf & DCP_PF_BOOST)) rumbleLarge(0xb0, 10);
    if (w->state != s_rmb.state) {
        if (w->state == dcp_state_hurt) rumbleLarge(0xd0, 16);
        else if (w->state == dcp_state_die) rumbleLarge(0xff, 30);
        else if (s_rmb.state == Player_State_Cannon) rumbleLarge(0xf0, 14);
    }
    const bool rail = (w->move_flags & 1) && (w->hit & 8) && w->anim >= 0x1a && w->anim <= 0x20;
    if (rail ? (g_dcp_world.frame & 7) == 0 : (w->tension_max != 0 && (g_dcp_world.frame & 31) == 0)) rumbleSmall(3);
    rumbleShake(camera_shake_x(), camera_shake_y());
    if (s_isBoss) {
        s32 x = 0, y = 0;
        boss_shake_offset(&x, &y);
        rumbleShake(x, y);
        const int32_t hp = boss_health();
        if (hp < s_rmb.boss) rumbleLarge(0xa0, 10);
        s_rmb.boss = hp;
    }
    s_rmb.pf = w->pf;
    s_rmb.state = w->state;
}

static void ensureAudioInit() {
#if SR_AUDIO
    if (s_audioInited) return;
    s_audioInited = true;
    audio_init();
    sound_init();
    sound_hooks_install();
    bgm_init();
#endif
}

static bool startStageInternal(const char *forcePak, int forceChara, int forceMode, int forceDiff, int forceLang,
                               bool isDemo);

/* a talk inside a boss fight: see bossTalkStart */
struct BossTalk {
    uint32_t ovlLba, pakLba, pakBytes;
    uint8_t *vars, *pak;      /* the overlay's variables start here; the boss pack in the arena */
    uint32_t *list1, words;   /* the second drawing list (chainEnableBossDoubleBuf) */
    int lang, want;           /* the talk asked for by the fight, 0 = none */
    uint8_t *arenaMark, *heap, *keep;
    uint32_t keepBytes;
#if SR_DEBUG_OVERLAY || SR_TEST
    uint32_t sum[2];
#endif
};
static BossTalk s_bt;
static void bossTalkHook(void *, s32 id) { s_bt.want = (int)id; }

static void teardownStage() {
    s_bt.want = 0;
    s_bt.pak = nullptr;
    rumbleReset();
    if (demo_active()) demo_stop();
    sr_heapSpill(0);
#if SR_AUDIO
    bgm_stop_sound_all();
    sound_stop_all();
    PS1XaStop();
#endif
    if (s_isExtraBoss) {
        boss_extra_shutdown();
        s_isExtraBoss = false;
    }
    if (s_isBoss) {
        boss_shutdown();
        s_isBoss = false;
    }
    if (s_hasUi) {
        ui_shutdown();
        s_hasUi = false;
    }
    if (s_hasObj) {
        ps1SprFx3dFree();
        objects_shutdown();
        s_hasObj = false;
    }
    s_hasStage = s_hasModel = s_bossStarted = s_exPauseOpen = s_inDemoMode = false;
    if (s_ssBytes) arenaKeepTop(0);   /* the object lists brought back from a Special Stage */
    s_ssBytes = 0;
}

/* The menus and the cutscenes own the arenas, so a sound bank's tables (18 KiB for the menus') come from the resident
 * heap; where that cannot hold them (the debug builds: their own code is in its place) the end of the scene's heap is
 * their room. The menus keep `keep` bytes of the resident heap free: an attract demo's table and keys are read while they
 * still run (REG-172). Returns what is left for the scene. */
extern "C" void ps1_audio_set_bank_room(void *p, uint32_t bytes);
static uint32_t bankRoom(uint8_t *heap, uint32_t bytes, uint32_t keep = 0) {
    constexpr uint32_t kBank = 18u * 1024u + 256u;
    void *p = malloc(kBank + keep);
    free(p);
    if (p || !heap || bytes < 2u * kBank) return bytes;
    bytes = (bytes - kBank) & ~63u;
    ps1_audio_set_bank_room(heap + bytes, kBank);
    return bytes;
}
static void sceneBegin() {
    loadingScene();
    ps1_audio_set_bank_room(nullptr, 0);
}

static bool startMenusInternal(bool resumeFromStage, MenuExit exitHow, uint32_t score, int lives, int emeralds,
                               uint32_t time) {
    sceneBegin();
    uint32_t lba = 0, sz = 0;
    s_ready = s_inMenus = false;
#if SR_AUDIO
    if (s_audioInited) {
        bgm_stop_sound_all();
        sound_stop_all();
        PS1XaStop();
    }
#endif
    chainSetExternalArena(nullptr, nullptr, 0);
    arenaSetMergedPackPool(true);
    g_arena[kArPack].reset();
    g_arena[kArOverlay].reset();
    SR_DBG(sr_dbgVramReset());
    ensureSaveBackend();

    /* 0. Init audio BEFORE loading MENUS.OVL so OverlaySlot has full 256 KiB free for STREAMS.TXT + CORE/JINGLE! */
    ensureAudioInit();

    /* 1. Load MENUS.OVL into OverlaySlot (0x801C0000). */
    if (!sr_ftbNeed("MENUS.OVL", &lba, &sz) || sz == 0 || sz > SR_ARENA_OVERLAY_BYTES) {
        printf("SRUSH menus: MENUS.OVL missing or oversized (%u B)\n", (unsigned)sz);
        return false;
    }
    const uint32_t ovlAligned = (sz + 2047u) & ~2047u;
    uint8_t *ovlDst = g_arena[kArOverlay].alloc(ovlAligned, 64);
    if (!ovlDst || !sr_cdReadBlocking(lba, ovlAligned >> 11, ovlDst)) {
        printf("SRUSH menus: MENUS.OVL read fail\n");
        return false;
    }
    syscall_flushCache();
    g_ps1MenusOps = nullptr;
    menus_ovl_register();
    if (!g_ps1MenusOps) {
        printf("SRUSH menus: register fail\n");
        return false;
    }

    /* 2. Load TRIG.BIN (dcp_sin / dcp_cos for affine & 3D menu models). */
    if (!sr_ftbNeed("TRIG.BIN", &lba, &sz) || sz < 16640) {
        printf("SRUSH menus: TRIG.BIN missing\n");
        return false;
    }
    uint8_t *trigBuf = g_arena[kArPack].alloc((sz + 2047u) & ~2047u, 64);
    if (!trigBuf || !sr_cdReadBlocking(lba, (sz + 2047u) >> 11, trigBuf)) return false;
    const s16 *trig = reinterpret_cast<const s16 *>(trigBuf);
    dcp_set_trig(trig, trig + 8192);

    /* 4. Read MNDATA.PAK TOC into PackArena (6 sectors = 12 KiB). */
    uint32_t mnLba = 0, mnSz = 0;
    if (!sr_ftbNeed("MNDATA.PAK", &mnLba, &mnSz) || mnSz < 2048) {
        printf("SRUSH menus: MNDATA.PAK missing\n");
        return false;
    }
    uint8_t *tocProbe = g_arena[kArPack].mark();
    uint8_t *sec0 = g_arena[kArPack].alloc(2048, 64);
    if (!sec0 || !sr_cdReadBlocking(mnLba, 1, sec0) ||
        sec0[0] != 'M' || sec0[1] != 'N' || sec0[2] != 'P' || sec0[3] != 'K') {
        printf("SRUSH menus: MNDATA.PAK bad header\n");
        return false;
    }
    const uint32_t tocCount = le16(sec0 + 6);
    const uint32_t tocSectors = le32(sec0 + 8);
    g_arena[kArPack].release(tocProbe);
    uint8_t *tocBuf = g_arena[kArPack].alloc(tocSectors << 11, 64);
    if (!tocBuf || !sr_cdReadBlocking(mnLba, tocSectors, tocBuf)) {
        printf("SRUSH menus: MNDATA.PAK TOC read fail\n");
        return false;
    }

    /* 5. Load MN3D.PAK (Sonic + Blaze .pm1 + sets 0/1/2 DANI/DVIS) into PackArena & stream VRAM tail. */
    uint32_t m3Lba = 0, m3Sz = 0;
    if (sr_ftbNeed("MN3D.PAK", &m3Lba, &m3Sz) && m3Sz >= 2048) {
        uint8_t *pm = g_arena[kArPack].mark();
        uint8_t *hdrSec = g_arena[kArPack].alloc(2048, 64);
        uint32_t resBytes = m3Sz;
        bool okHdr = hdrSec && sr_cdReadBlocking(m3Lba, 1, hdrSec) &&
                     hdrSec[0] == 'R' && hdrSec[1] == 'P' && hdrSec[2] == 'A' && hdrSec[3] == 'K';
        if (okHdr) {
            const uint16_t nsec = le16(hdrSec + 6);
            for (uint16_t si = 0; si < nsec && 32u + (si + 1u) * 16u <= 2048u; si++) {
                const uint8_t *e = hdrSec + 32u + si * 16u;
                if (e[0] == 'M' && e[1] == 'T' && e[2] == 'P' && (e[3] == 'G' || e[3] == 'L')) {
                    const uint32_t off = le32(e + 4);
                    if (off < resBytes) resBytes = off;
                }
            }
        }
        g_arena[kArPack].release(pm);
        if (okHdr) {
            const uint32_t resAligned = (resBytes + 2047u) & ~2047u;
            uint8_t *m3Buf = g_arena[kArPack].alloc(resAligned, 64);
            if (m3Buf && sr_cdReadBlocking(m3Lba, resAligned >> 11, m3Buf) &&
                pm1LoadResident(m3Buf, resBytes, m3Sz)) {
                /* 3 TPages at X=832..1023, Y=0..255 + 10 CLUTs at Y=240 (right under FB0 y=0..239; 0 FB overlap!). */
                pm1SetVramBase(832, 0, 3, 240);
                uint8_t *sm = g_arena[kArPack].mark();
                uint8_t *scr = g_arena[kArPack].alloc(32768, 64);
                if (scr && pm1UploadFromCd(m3Lba, scr)) {
                    pm1MenuAttach();
                }
                g_arena[kArPack].release(sm);
                /* two whole models without culling (Battle Play's act select and results) pass the built-in 7,424
                 * words: the pair becomes one frame's list, this the other's, as for the bosses */
                constexpr uint32_t kMenuOtWords = 14848u;
                if (uint32_t *b1 = reinterpret_cast<uint32_t *>(g_arena[kArPack].alloc(kMenuOtWords * 4u, 64)))
                    chainEnableBossDoubleBuf(b1, kMenuOtWords);
            }
        }
    }

    /* 6. Hand the remaining ~510 KiB of merged Pack+Pool Arena to the Menu Heap! */
    uint32_t heapBytes = g_arena[kArPack].room() & ~63u;
    uint8_t *heapBase = g_arena[kArPack].alloc(heapBytes, 64);
    heapBytes = bankRoom(heapBase, heapBytes, 1536u);
#if SR_DEBUG_OVERLAY
    if (g_srVsProf == 1) profTable(heapBase + (heapBytes -= 65536u)); /* the sampling profiler's table */
#endif
    if (!heapBase || heapBytes < 65536u) {
        printf("SRUSH menus: heap alloc fail (%u B)\n", (unsigned)heapBytes);
        return false;
    }

    g_ps1MenusOps->setLanguage(s_menuLang);
    if (!g_ps1MenusOps->start(heapBase, heapBytes, mnLba, tocBuf, tocCount, resumeFromStage, exitHow, score, lives,
                              emeralds, time)) {
        printf("SRUSH menus: menus_init fail\n");
        return false;
    }

    s_inMenus = true;
    s_ready = true;
    g_srCoreOk = 1;
    g_srMenusActive = 1;
    {
        printf("SRUSH cd: %u reads %u sectors %u vblanks, retries %u aborts %u give-ups %u skips %u bad %u\n", (unsigned)g_srCdReads,
               (unsigned)g_srCdSectors, (unsigned)g_srCdVblanks, (unsigned)g_srCdRetries, (unsigned)g_srCdAborts,
               (unsigned)g_srCdGiveUps, (unsigned)g_srCdSkips, (unsigned)g_srCdBad);
    }
    printf("SRUSH menus: ready! ovl=%uK heap=%uK lang=%d resume=%d scene=%s\n",
           (unsigned)(ovlAligned >> 10), (unsigned)(heapBytes >> 10), s_menuLang, (int)resumeFromStage,
           g_ps1MenusOps->sceneName());
    return true;
}

static const char *stagePakForRequest(int zone, int act, char buf[16]) {
    if (zone == 8 && act == 2) {
        strcpy(buf, "BEX.PAK");
        return buf;
    }
    if (zone == 7 && act == 2) {
        strcpy(buf, "ZF3.PAK");
        return buf;
    }
    /* DC stage_index: zone 0..6 acts 1-3, zone 7 = z81/z82 (+ zf3), zone 8 = z91/z92 (+ the Extra boss) */
    if ((zone >= 0 && zone <= 6 && act >= 0 && act <= 2) || ((zone == 7 || zone == 8) && act >= 0 && act <= 1)) {
        buf[0] = 'Z';
        buf[1] = (char)('1' + zone);
        buf[2] = (char)('1' + act);
        strcpy(buf + 3, ".PAK");
        return buf;
    }
    strcpy(buf, "Z11.PAK");
    return buf;
}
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
/* the HUD's box on the 240-line picture: a TV hides up to ~8 % at the top and bottom edges (RV-97) */
constexpr int kHudX0 = 16, kHudY0 = 20, kHudX1 = 304, kHudY1 = 220;
#if SR_AUDIO
/* DC main.c ui_voice_hook: the character's line when the rank is stamped (ClearDemo) */
static void uiVoiceHook(void *, s32 arc, s32 id) { Sound_PlayVoice(nullptr, (uint32_t)arc, (uint32_t)id); }
#endif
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
        ((tag[2] == 'P' && tag[3] == 'L') || (tag[2] == 'C' && tag[3] == 'H') || (tag[2] == 'A' && tag[3] == 'P') ||
         (tag[2] == 'M' && tag[3] == 'P'))) /* the backdrop's map: stage.cpp keeps its runs */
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

    if (s_ss.active) g_dcp_world.lives = (u8)s_ss.lives;

    int32_t sx = 128, sy = 768;
    const bool demoStart = s_inDemoMode && demo_active() && (s_demoInfo.start_x || s_demoInfo.start_y);
    if (s_inDemoMode && demo_active()) {
        /* demo_start's Stage_ResetProgress fields, after the world was cleared for this stage */
        g_dcp_world.mode = 3;
        g_dcp_world.flags |= 4;
        if (demoStart) g_dcp_world.flags |= 8;
    }
    if (objs && !demoStart) {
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
    if (s_ss.active) {
        sx = s_ss.x; /* 280 px below the special ring */
        sy = s_ss.y;
    }
    if (demoStart) {
        sx = s_demoInfo.start_x; /* DemoPlay start point (data_02073bd4 / bd6) */
        sy = s_demoInfo.start_y;
    }
    g_dcp_world.check_x = sx;
    g_dcp_world.check_y = sy;
    memset(&s_player, 0, sizeof(s_player));
    camera_bind_split(s_hdr);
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

#if SR_MODEL_BENCH
static bool startStageInternal(const char *forcePak, int forceChara, int forceMode, int forceDiff, int forceLang,
                               bool isDemo) {
    sceneBegin();
    uint32_t lba = 0, sz = 0;
    s_ready = s_hasStage = s_hasModel = s_hasObj = s_hasUi = s_hasAudio = false;
    s_isBoss = s_isExtraBoss = s_bossStarted = false;
    s_inMenus = s_inVs = false;
    g_dcp_hooks.gravity_flipped = gravityFlippedHook;
    s_inDemoMode = isDemo;
    s_demoTicks = 0;
    s_ssPending = false;
#if SR_DEBUG_OVERLAY || SR_TEST
    s_dbgAutoClearArmed = true;
    if (s_dbgCrc) g_srCoreTick = 0; /* the same ticks whatever the loads took */
#endif
    g_srMenusActive = 0;
    s_goalHeld = -1;
    s_screenFlash = 0;
    s_prevButtons = 0;
    s_prevInButtons = 0;

    chainSetExternalArena(nullptr, nullptr, 0);
    arenaSetMergedPackPool(false);
    g_arena[kArPack].reset();
    g_arena[kArPool].reset();
    g_arena[kArOverlay].reset();
    SR_DBG(sr_dbgVramReset());

    /* --- P12 Extra Boss (Egg Salamander, stage 26): self-contained 3D flight mode --- */
    const bool wantBex = forcePak ? (strcmp(forcePak, "BEX.PAK") == 0) : true;
    if (wantBex && sr_ftbFind("BEX.PAK", &lba, &sz) && sz >= 2048) {
        arenaSetMergedPackPool(true);
        g_arena[kArPack].reset();
        g_arena[kArOverlay].reset();
        uint32_t bLba = lba, bSz = sz;
        if (!lowSlotBoss()) { printf("SRUSH core: BOSSRT.OVL load fail\n"); return false; }
        if (!sr_ftbNeed("BOSSEX.OVL", &lba, &sz) || sz == 0) { printf("SRUSH core: BOSSEX.OVL missing\n"); return false; }
        const uint32_t ovlAligned = (sz + 2047u) & ~2047u;
        uint8_t *ovlDst = g_arena[kArOverlay].alloc(ovlAligned, 64);
        if (!ovlDst || !sr_cdReadBlocking(lba, ovlAligned >> 11, ovlDst)) { printf("SRUSH core: BOSSEX.OVL fail\n"); return false; }
        syscall_flushCache();

        if (!sr_ftbNeed("TRIG.BIN", &lba, &sz) || sz < 16640) return false;
        uint8_t *trigBuf = g_arena[kArPack].alloc((sz + 2047u) & ~2047u, 64);
        if (!trigBuf || !sr_cdReadBlocking(lba, (sz + 2047u) >> 11, trigBuf)) return false;
        const s16 *trig = reinterpret_cast<const s16 *>(trigBuf);
        dcp_set_trig(trig, trig + 8192);

#if SR_AUDIO
        ensureAudioInit();
        {
            sr_heapSpill(1);
            if (sound_load_bank("ze") == 0) s_hasAudio = true;
            sr_heapSpill(0);
            bgm_set_context("ze");
            sound_hooks_reset_players();
        }
#endif
        /* Load BSPR.PAK (ex_fix_moji, itm_ring, ex_vs) into OverlaySlot */
        if (sr_ftbNeed("BSPR.PAK", &lba, &sz) && sz >= 2048) {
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
        if (!s_hasUi) printf("SRUSH core: ui_init FAILED\n");
        if (s_hasUi) {
            ui_hud_layout(1, kHudX0, kHudY0, kHudX1, kHudY1);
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
        g_ps1UiBgBoss = true;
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
        if (forcePak && strcmp(forcePak, kBossSpecs[bi].stgPak) != 0) continue;
        if (sr_ftbFind(kBossSpecs[bi].stgPak, &lba, &sz)) {
            bossSpec = &kBossSpecs[bi];
            break;
        }
    }

    g_ps1UiBgBoss = bossSpec != nullptr; /* title-card art page: (960,256) on boss stages, else lent (768,0) */
    /* 0. Load overlay into 0x801C0000: BOSS<N>.OVL on boss stages, else ZONES.OVL on normal stages. */
    if (bossSpec) {
        if (!sr_ftbNeed(bossSpec->ovlFile, &lba, &sz) || sz == 0) {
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
        if (!lowSlotBoss()) { printf("SRUSH core: BOSSRT.OVL load fail\n"); return false; }
        bossSpec->regFn();
        s_bt.ovlLba = lba;
    } else if (sr_ftbNeed("ZONES.OVL", &lba, &sz) && sz > 0) {
        /* the battle code at its end only for a race (overlay.ld: at a sector) */
        const uint32_t full = (uint32_t)(__sru_zonesovl_end - __sru_overlay_slot);
        if (!s_vsLoading) sz = (uint32_t)(__sru_vs_start - __sru_overlay_slot);
        const uint32_t ovlAligned = ((s_vsLoading ? full : sz) + 2047u) & ~2047u;
        const uint32_t rd = (sz + 2047u) & ~2047u;
        uint8_t *ovlDst = g_arena[kArOverlay].alloc(ovlAligned, 64);
        if (!ovlDst || !sr_cdReadBlocking(lba, rd >> 11, ovlDst)) {
            printf("SRUSH core: ZONES.OVL load fail (%u B)\n", (unsigned)sz);
            return false;
        }
        if (s_vsLoading && full > sz) memset(ovlDst + sz, 0, full - sz);
        syscall_flushCache();
    }

    /* 1. Read TRIG.BIN, PHYS.BIN, and auto-detect stage PAK (Z11..Z72, Z81..Z92). */
    if (!sr_ftbNeed("TRIG.BIN", &lba, &sz) || sz < 16640) { printf("SRUSH core: TRIG fail\n"); return false; }
    uint8_t *trigBuf = g_arena[kArPack].alloc((sz + 2047u) & ~2047u, 64);
    if (!trigBuf || !sr_cdReadBlocking(lba, (sz + 2047u) / 2048u, trigBuf)) { printf("SRUSH core: TRIG read\n"); return false; }

    if (!sr_ftbNeed("PHYS.BIN", &lba, &sz) || sz < 64) { printf("SRUSH core: PHYS fail\n"); return false; }
    uint8_t *physBuf = g_arena[kArPack].alloc((sz + 2047u) & ~2047u, 64);
    if (!physBuf || !sr_cdReadBlocking(lba, (sz + 2047u) / 2048u, physBuf)) { printf("SRUSH core: PHYS read\n"); return false; }
    const uint32_t physSz = sz;

    s_chara = (forceChara >= 0) ? (forceChara & 1) : ((sr_ftbFind("BLZ.PAK", &lba, &sz) || sr_ftbFind("BLZ.TAG", &lba, &sz)) ? 1 : 0);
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
        if (forcePak && strcmp(forcePak, kStages[si].pak) != 0) continue;
        if (sr_ftbFind(kStages[si].pak, &lba, &sz)) {
            s_stageName = kStages[si].name;
            foundStage = true;
            break;
        }
    }
    if (!foundStage && forcePak) (void)sr_ftbNeed(forcePak, &lba, &sz); /* the story asks for it: an error screen */
    if (!foundStage) { printf("SRUSH core: stage PAK missing\n"); return false; }

    rlvl_header_t *hdrBuf = reinterpret_cast<rlvl_header_t *>(g_arena[kArPack].alloc(sizeof(rlvl_header_t), 64));
    /* Read full Z*.PAK transiently into the top of merged Pack+Pool (748 KiB total -> fits even 430 KiB z61.PAK!),
     * upload VRAM/palettes & cache CHRE/CHRO/BGAP, then compact ONLY resident sections into the bottom of PackArena
     * and restore the Pack/Pool split so PoolArena holds stride-3 SON/BLZ cleanly! */
    arenaExtendPackIntoPool();
    const uint32_t stgAligned = (sz + 2047u) & ~2047u;
    uint8_t *stgTmp = (g_arena[kArPack].room() >= stgAligned + 64u)
                          ? (g_arena[kArPack].mark() + ((g_arena[kArPack].room() - stgAligned) & ~63u))
                          : nullptr;
    if (!hdrBuf || !stgTmp || !sr_cdReadBlocking(lba, stgAligned >> 11, stgTmp)) {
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
        memmove(stgBuf + curOff, sec.data, sec.size);
        sec.data = stgBuf + curOff;
        curOff += (sec.size + 3u) & ~3u;
        dstIdx++;
    }
    s_stage.image = stgBuf;
    s_stage.size = stgResSz;
    arenaRestorePackPoolSplit();
    const uint32_t stgSz = stgResSz;

    /* 2. Bind player trig/physics + stage collision in-place (sets g_dcp_world.zone/act!). */
    const s16 *trig = reinterpret_cast<const s16 *>(trigBuf);
    dcp_set_trig(trig, trig + 8192);
    if (dcp_set_physics(physBuf, physSz) != 2) { printf("SRUSH core: phys bind fail\n"); return false; }
    if (!bindStageFromRpak(hdrBuf, stgBuf, stgSz)) { printf("SRUSH core: stage bind fail\n"); return false; }

#if SR_MODEL_BENCH
    if (s_vsLoading) { /* DC run_vs_stage: gGameState.unk10 / unk18 before the objects are made */
        g_dcp_world.mode = 1;
        g_dcp_world.flags = 0x20;
        g_dcp_world.lives = 0;
    }
    /* On stage bosses, absorb empty PoolArena into PackArena (828 KiB contiguous) so
     * stage+M06+B7/BF all coexist with ~200 KiB headroom! */
    if (bossSpec) arenaExtendPackIntoPool();
#if SR_AUDIO
    /* 3. Preload SPU CORE/JINGLE/zone SRB FIRST while OverlaySlot has ~146 KiB free for 34 KiB streaming scratch! */
    ensureAudioInit();
    {
        const char *sdat = sound_stage_sdat(g_dcp_world.zone, g_dcp_world.act, s_chara);
        sr_heapSpill(1);   /* the bank's tables (10 KiB) live as long as the stage */
        if (sdat && sound_load_bank(sdat) == 0) s_hasAudio = true;
        else {
            printf("SRUSH core: sound bank %s not loaded\n", sdat ? sdat : "-");
            char file[16];
            if (sdat && snprintf(file, sizeof(file), "Z_%s.SRB", sdat) > 0) {
                for (char *c = file; *c; c++)
                    if (*c >= 'a' && *c <= 'z') *c = (char)(*c - 32);
                (void)sr_ftbNeed(file, &lba, &sz);
            }
        }
        sr_heapSpill(0);
        sound_hooks_reset_players();
    }
#endif

    /* 4. Load 3D player model (SON/BLZ) into PoolArena (or merged PackArena on bosses) and stream VRAM tail. */
    uint8_t *modBuf = nullptr;
    uint32_t modResSz = 0, modFileSz = 0, modLba = 0;
    const char *modFile = s_chara ? "BLZ.PAK" : "M06.PAK";
    /* boss 7 needs more of the player's animations, the final boss a smaller pack: their own, coarser key frames */
    if (bossSpec && !strcmp(bossSpec->name, "z73")) modFile = s_chara ? "BLZ7.PAK" : "SON7.PAK";
    if (bossSpec && !strcmp(bossSpec->name, "zf3")) modFile = s_chara ? "BLZF.PAK" : "SONF.PAK";
    if (s_vsLoading) modFile = "BATTLE.PAK"; /* both characters in one */
    if (!sr_ftbNeed(modFile, &lba, &sz)) modFile = s_chara ? "BLZ.PAK" : "M06.PAK";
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
        if (s_vsLoading) sprName[0] = 'V'; /* the battle's sprites instead of the story screens' */
        sprName[1] = (char)('0' + zIdx);
    }
    if (!sr_ftbNeed(sprName, &lba, &sz)) sr_ftbFind("LSSPR.PAK", &lba, &sz);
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
            uint8_t *scr = g_arena[kArOverlay].room() >= 32768u + 64u ? g_arena[kArOverlay].alloc(32768, 64) : chainBorrow(32768u);
            if (sprRes && scr) {
                sprOk = ps1SprUploadFromCd(lba, sz, sprRes, sprResAligned, scr, nullptr);
            }
            g_arena[kArOverlay].release(scrMark);
        }
    }

    /* 6. On boss stages: load B<N>.PAK into PackArena & upload boss VRAM/CLUTs; else load optional Z<N>GMK.PAK. */
    pm1ClearGmk();
    ps1NaviForget();
    bool hasGmk = false;
    if (bossSpec) {
        if (sr_ftbNeed(bossSpec->bossPak, &lba, &sz) && sz >= 2048) {
            bossPakReset();
            bossPakAllocWork();
            uint8_t *scrMark = g_arena[kArOverlay].mark();
            uint8_t *scr = g_arena[kArOverlay].alloc(32768, 64);
            uint8_t *bDst = g_arena[kArPack].mark();
            uint32_t bCap = g_arena[kArPack].room();
            /* the final boss leaves no 32 KiB anywhere: nothing is drawn during a load, so the primitive buffers do */
            if (!scr) scr = chainBorrow(32768u);
            uint32_t bResUsed = 0;
            const bool bossOk = scr && bossPakLoadFromCd(lba, sz, bDst, bCap, scr, &bResUsed);
            if (bossOk) {
                uint16_t nx[4], ny[4];
                const unsigned free = bossPakFreePages(nx, ny, 4);
                if (!ps1NaviFromCd(s_chara, forceLang >= 0 && forceLang < 6 ? forceLang : 1, nx, ny, free, scr)) printf("SRUSH core: no navigator (%u pages)\n", free);
            }
            chainBegin();
            if (bossOk) {
                g_arena[kArPack].alloc(bResUsed, 64);
                s_bt.pak = bDst;
                s_bt.pakLba = lba; s_bt.pakBytes = bResUsed;
                s_bt.list1 = nullptr;
                s_bt.lang = forceLang >= 0 && forceLang < 6 ? forceLang : 1;
                printf("SRUSH core: %s ok (%uK, room=%uK)\n", bossSpec->bossPak,
                       (unsigned)(bResUsed >> 10), (unsigned)(g_arena[kArPack].room() >> 10));
                /* The built-in pair (58 KiB) becomes one frame's list, a block here the other's: up to 14,848 words, as
                 * many as leave 17 KiB: the after-image takes 13.6 KiB there later. Water Palace with Blaze gets fewer. */
                const uint32_t left = g_arena[kArPack].room(), keep = 17u * 1024u;
                uint32_t words = left > keep ? ((left - keep) / 4u) & ~255u : 0u;
                if (words > 14848u) words = 14848u;
                if (words > 7424u)
                    if (uint32_t *b1 = reinterpret_cast<uint32_t *>(g_arena[kArPack].alloc(words * 4u, 64)))
                        chainEnableBossDoubleBuf(s_bt.list1 = b1, s_bt.words = words);
                printf("SRUSH core: drawing list %u words\n", (unsigned)words);
            } else {
                printf("SRUSH core: %s load fail (cap=%u, free: Pack %u Pool %u Overlay %u)\n", bossSpec->bossPak,
                       (unsigned)bCap, (unsigned)g_arena[kArPack].room(), (unsigned)g_arena[kArPool].room(),
                       (unsigned)g_arena[kArOverlay].room());
            }
            g_arena[kArOverlay].release(scrMark);
        }
    } else {
        char gmkName[16] = "Z1GMK.PAK";
        gmkName[1] = (char)('0' + zIdx);
        if (sr_ftbNeed(gmkName, &lba, &sz) && sz >= 2048) {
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
                uint8_t *scr = g_arena[kArOverlay].room() >= 32768u + 64u ? g_arena[kArOverlay].alloc(32768, 64) : chainBorrow(32768u);
                if (gmkRes && scr) {
                    hasGmk = pm1LoadGmkFromCd(lba, sz, gmkRes, gmkResAligned, scr, nullptr);
                }
                chainBegin();
                g_arena[kArOverlay].release(scrMark);
            }
        }
    }

    /* 7. Init Dreamcast zonefx, objects, UI, audio BGM, and camera in exact main.c order! */
    if (s_vsLoading && !vsPs1Load(s_vsReq)) return false;
    sr_heapSpill(1); /* every scene load is done: stage-lifetime heap requests may use the arenas' slack (RV-13) */
    if (s_vsLoading) vsPs1HeapRoom();
    if (sprOk) {
        objects_set_paths("/cd/objects", "/cd/sprites");
        ui_set_paths("/cd/ui", "/cd/sprites");
        zonefx_load_data("/cd/zonefx/zonefx.bin");
        if (s_ss.active) objects_restore_event_state(); /* applied by objects_init where the DS applies it */
        s_hasObj = (objects_init(&s_map, reinterpret_cast<const uint8_t *>(s_hdr)) == 0);
        if (!s_hasObj) {
            /* never run a stage without its objects silently (a heap that has shrunk below the object pools'
             * need did exactly that: no rings, enemies or camera, RV-13) */
            printf("SRUSH core: objects_init FAILED (heap %u B below the overlay slot, spill fails %u)\n",
                   (unsigned)(0x801C0000u - (uint32_t)(uintptr_t)&::__bss_end), (unsigned)g_srHeapSpillFails);
        }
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
        if (s_vsLoading) s_hasUi = vsPs1UiOk(); /* V<n>SPR.PAK has no story screens: ui_init counts them missing */
        if (s_hasUi) {
            ui_hud_layout(1, kHudX0, kHudY0, kHudX1, kHudY1);
            ui_bind_player(&s_player);
            g_dcp_world.mode = (u8)forceMode;
            g_ui_game.language = (u8)(forceLang >= 0 ? forceLang : 1);
            g_ui_game.difficulty = (u8)(forceDiff >= 0 ? forceDiff : 1);
            g_ui_game.save_flags = gSaveData.unk8;
            g_ui_game.save_lives[0] = gSaveData.unkE ? gSaveData.unkE : 3;
            g_ui_game.save_lives[1] = gSaveData.unk66 ? gSaveData.unk66 : 3;
            if (s_restartLives >= 0) g_ui_game.save_lives[s_chara ? 1 : 0] = (u8)s_restartLives;
#if SR_DEBUG_OVERLAY
            if (s_dbgLives) g_ui_game.save_lives[0] = g_ui_game.save_lives[1] = s_dbgLives;
#endif
            g_ui_game.save_progress[0] = s_hasMenusDisc ? gSaveData.unkC : 0xffff;
            g_ui_game.save_progress[1] = s_hasMenusDisc ? gSaveData.unk64 : 0xffff;
#if SR_DEBUG_OVERLAY
            if (s_dbgProgress) g_ui_game.save_progress[0] = g_ui_game.save_progress[1] = s_dbgProgress;
#endif
#if SR_AUDIO
            g_ui_hooks.music = bgm_ui_music_hook;
            g_ui_hooks.music_pause = bgm_ui_music_pause_hook;
            g_ui_hooks.sfx = bgm_ui_sfx_hook;
            g_ui_hooks.sfx_handle = bgm_ui_sfx_handle_hook;
            g_ui_hooks.sfx_stop = bgm_ui_sfx_stop_hook;
            g_ui_hooks.voice = uiVoiceHook;
#endif
            /* StageEntry_StartFromSpecialStage: gGameState.unk18 & 0x40, no title card */
            if (s_ss.active) g_dcp_world.flags |= 0x40;
            ui_stage_start(g_dcp_world.zone, g_dcp_world.act, s_chara);
            if (g_obj_hooks.stage_exit != stageExitHook) {
                s_prevStageExit = g_obj_hooks.stage_exit;
                g_obj_hooks.stage_exit = stageExitHook;
            }
        }
        if (s_ss.active) {
            /* Player_Create with unk18 & 0x40: rings, shield, tension, water flag, blinking invulnerability */
            s_player.rings = s_ss.rings;
            s_player.rings_total = s_ss.ringsTotal;
            s_player.tension = s_ss.tension;
            s_player.pf |= s_ss.shield;
            if (s_hasObj && (s_ss.shield & 0x10000000u)) objects_player_restore_barrier(&s_player);
            if (s_ss.water) s_player.pf2 |= 0x8000;
            s_player.pf2 |= 0x200000;
            s_player.invuln = s_player.invuln_len;
            g_dcp_world.frame = s_ss.frame;
            g_ui_game.total = s_ss.score;
            s_ss.active = false;
        }
        if (bossSpec) {
            memset(&g_boss_hooks, 0, sizeof(g_boss_hooks));
            g_boss_hooks.player_box_flags = bossPlayerBoxFlagsHook;
            g_boss_hooks.navi = ui_boss_navi;
            g_boss_hooks.help = bossHelpHook;
            g_boss_hooks.cleared = bossClearedHook;
            g_boss_hooks.fx3d = ps1SprFx3dSpawn;
            g_boss_hooks.water_fx = ps1SprFx3dWater;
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
            s_bt.want = 0;
            s_bt.vars = nullptr;
            if (!strcmp(bossSpec->name, "z73")) {
                s_bt.vars = reinterpret_cast<uint8_t *>(__sru_boss7_vars);
                boss7_set_talk_hook(bossTalkHook, nullptr);
            } else if (!strcmp(bossSpec->name, "zf3")) {
                s_bt.vars = reinterpret_cast<uint8_t *>(__sru_bossf_vars);
                g_boss_hooks.talk = bossTalkHook;
            }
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
    if (s_vsLoading) {
        if (!s_hasObj || !s_hasUi || !s_hasModel || !s_hasStage) {
            printf("SRUSH vs: stage incomplete (stage %d model %d sprites %d objects %d ui %d; free Pack %u Pool %u Overlay %u)\n",
                   (int)s_hasStage, (int)s_hasModel, (int)sprOk, (int)s_hasObj, (int)s_hasUi,
                   (unsigned)g_arena[kArPack].room(), (unsigned)g_arena[kArPool].room(),
                   (unsigned)g_arena[kArOverlay].room());
            return false;
        }
        vsPs1Start(&s_player, reinterpret_cast<const uint8_t *>(s_hdr));
        s_inVs = true;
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
    if (isDemo && demo_active()) demo_after_stage_load(); /* gRandSeed again + the DS loading lead frames */
    return true;
}
#endif

}  // namespace

/* Small game files for the Dreamcast modules' fopen (attract-demo table and key files): the path's basename,
 * upper-cased, is looked up in FILES.TBL and read into a heap block the module frees. The block has the file's size, not
 * whole sectors: the menus leave little of the heap (REG-172). */
extern "C" int ps1_file_load(const char *path, u8 **out, u32 *size) {
    *out = nullptr;
    *size = 0;
    const char *b = path;
    for (const char *c = path; *c; c++)
        if (*c == '/') b = c + 1;
    char name[24];
    unsigned n = 0;
    for (; b[n] && n < sizeof(name) - 1; n++) name[n] = (b[n] >= 'a' && b[n] <= 'z') ? (char)(b[n] - 32) : b[n];
    name[n] = 0;
    uint32_t lba = 0, sz = 0;
    if (!sr_ftbFind(name, &lba, &sz) || sz == 0 || sz > 64u * 1024u) return -1;
    u8 *buf = static_cast<u8 *>(malloc(sz));
    if (!buf) return -1;
    if (!sr_cdReadBytes(lba, 0, sz, buf)) {
        free(buf);
        return -1;
    }
    *out = buf;
    *size = sz;
    return 0;
}

#if SR_DEBUG_OVERLAY || SR_TEST
/* Test aid (debug/test discs only), after the Dreamcast's /cd/debug switches: SRDEBUG.TXT on the disc holds
 * "key=value" lines. autoclear=N clears the act (goal / boss defeated) at stage frame N after the title card. */
static int32_t s_dbgAutoClear = -1;
static int32_t s_dbgAutoPress = 0;   /* SRDEBUG autopress=N */
static uint32_t s_dbgCrash;          /* SRDEBUG crash=N[h] */
static int32_t s_dbgSpecialAt = -1;  /* SRDEBUG ssat=N */
static int32_t s_dbgRingAt = -1;     /* SRDEBUG ssring=N */
static int32_t s_dbgAt[2] = {-1, 0};   /* SRDEBUG at=X,Y: the act starts there */
static int32_t s_dbgItem[2] = {-1, 0}; /* SRDEBUG item=K,N: the contents of item box K at stage frame N */
static bool s_dbgRumble = false;     /* SRDEBUG rumble=1: each change of the motor bytes on the TTY */
__attribute__((section(".testovl.start"), noinline)) static void readDebugTxt() {
    uint32_t lba = 0, sz = 0;
    if (!sr_ftbFind("SRDEBUG.TXT", &lba, &sz) || sz == 0 || sz > 2047) return;
    uint8_t *sec = g_srSector2k;
    if (!sr_cdReadBlocking(lba, 1, sec)) return;
    sec[sz] = 0;
    const char *c = reinterpret_cast<const char *>(sec);
    while (*c) {
        if (strncmp(c, "autoclear=", 10) == 0) {
            int32_t v = 0;
            for (c += 10; *c >= '0' && *c <= '9'; c++) v = v * 10 + (*c - '0');
            s_dbgAutoClear = v;
            printf("SRUSH debug: autoclear at stage frame %d\n", (int)v);
        }
        if (strncmp(c, "autopress=", 10) == 0) {
            /* Cross for 4 frames every N frames (talks, menus): a scripted route on an emulator with no pad input */
            int32_t v = 0;
            for (c += 10; *c >= '0' && *c <= '9'; c++) v = v * 10 + (*c - '0');
            s_dbgAutoPress = v;
            printf("SRUSH debug: Cross every %d frames\n", (int)v);
        }
        if (strncmp(c, "item=", 5) == 0) {
            s_dbgItem[0] = 0;
            for (c += 5; *c >= '0' && *c <= '9'; c++) s_dbgItem[0] = s_dbgItem[0] * 10 + (*c - '0');
            if (*c == ',')
                for (c++; *c >= '0' && *c <= '9'; c++) s_dbgItem[1] = s_dbgItem[1] * 10 + (*c - '0');
            c--;
        }
        if (strncmp(c, "at=", 3) == 0) { /* the player held at X,Y for the act's first second */
            s_dbgAt[0] = 0;
            for (c += 3; *c >= '0' && *c <= '9'; c++) s_dbgAt[0] = s_dbgAt[0] * 10 + (*c - '0');
            if (*c == ',')
                for (c++; *c >= '0' && *c <= '9'; c++) s_dbgAt[1] = s_dbgAt[1] * 10 + (*c - '0');
            c--;
        }
        if (strncmp(c, "story=", 6) == 0) {
            int v[3] = {0, 0, 0}, k = 0;
            for (c += 6; k < 3; c++) {
                if (*c >= '0' && *c <= '9') v[k] = v[k] * 10 + (*c - '0');
                else if (*c == ',') k++;
                else break;
            }
            memcpy(s_dbgStory, v, sizeof(v));
            printf("SRUSH debug: story zone %d act %d character %d at boot\n", v[0], v[1], v[2]);
            c--;
        }
        if (strncmp(c, "cutscene=", 9) == 0) {
            /* kind,id,character (CsKind numbers, cutscene.h): played once at boot, then the menus */
            int v[3] = {-1, 0, 0}, k = 0;
            for (c += 9; k < 3; c++) {
                if (*c >= '0' && *c <= '9') v[k] = (v[k] < 0 ? 0 : v[k]) * 10 + (*c - '0');
                else if (*c == ',') { k++; if (k < 3) v[k] = 0; }
                else break;
            }
            memcpy(s_dbgCutscene, v, sizeof(v));
            printf("SRUSH debug: cutscene %d/%d character %d at boot\n", v[0], v[1], v[2]);
            c--;
        }
        if (strncmp(c, "special=", 8) == 0) {
            /* stage 0..6[,1: the rings held at the quota: it is cleared without a player[,1: sp_debug.h plays]] */
            s_dbgSpecial[0] = c[8] - '0';
            s_dbgSpecial[1] = c[9] == ',' && c[10] == '1';
            s_dbgSpecial[2] = s_dbgSpecial[1] >= 0 && c[9] == ',' && c[10] && c[11] == ',' && c[12] == '1';
            printf("SRUSH debug: special stage %d quota %d at boot\n", s_dbgSpecial[0] + 1, s_dbgSpecial[1]);
            c += 8;
        }
        if (strncmp(c, "vs=", 3) == 0) {
            int k = 0;
            memset(s_dbgVs, 0, sizeof(s_dbgVs));
            for (c += 3; k < 5; c++) {
                if (*c >= '0' && *c <= '9') s_dbgVs[k] = s_dbgVs[k] * 10 + (*c - '0');
                else if (*c == ',') k++;
                else break;
            }
            c--;
        }
        if (strncmp(c, "card=0", 6) == 0) {
            g_srCard.mode = SR_CARD_OFF; /* scripted routes with no card screens */
            printf("SRUSH debug: memory card off\n");
        }
#if SR_DEBUG_OVERLAY
        if (strncmp(c, "lang=", 5) == 0) s_menuLang = c[5] - '0';  /* 0..5: jpn eng fra deu ita spa */
        if (strncmp(c, "lives=", 6) == 0) s_dbgLives = (uint8_t)(c[6] - '0');
        if (strncmp(c, "talkat=", 7) == 0)
            for (s_dbgTalkAt = 0, c += 7; *c >= '0' && *c <= '9'; c++) s_dbgTalkAt = s_dbgTalkAt * 10 + (*c - '0');
        if (strncmp(c, "progress=", 9) == 0) {
            for (s_dbgProgress = 0, c += 9; *c >= '0' && *c <= '9'; c++) s_dbgProgress = (uint16_t)(s_dbgProgress * 10 + (*c - '0'));
            c--;
        }
#endif
        if (strncmp(c, "cardswap=1", 10) == 0) g_srCardSwap = 1;
        if (strncmp(c, "rumble=1", 8) == 0) s_dbgRumble = true;
        if (strncmp(c, "unlock=1", 8) == 0) g_srMenuUnlock = 1; /* the menus with everything played */
        if (strncmp(c, "ssring=", 7) == 0) { /* at stage frame N to the act's first special ring, and boost in it */
            for (s_dbgRingAt = 0, c += 7; *c >= '0' && *c <= '9'; c++) s_dbgRingAt = s_dbgRingAt * 10 + (*c - '0');
            c--;
        }
        if (strncmp(c, "ssat=", 5) == 0) { /* the act's Special Stage at stage frame N */
            for (s_dbgSpecialAt = 0, c += 5; *c >= '0' && *c <= '9'; c++) s_dbgSpecialAt = s_dbgSpecialAt * 10 + (*c - '0');
            c--;
        }
        if (strncmp(c, "prof=", 5) == 0) { /* 1[,tick] = sampling profiler (a Special Stage: 200 ticks from there), 2 = line counts, 3 = the same, printed at the end */
            g_srVsProf = c[5] - '0';
            if (c[6] == ',')
                for (s_spProfAt = 0, c += 7; *c >= '0' && *c <= '9'; c++) s_spProfAt = s_spProfAt * 10 + (*c - '0');
        }
        if (strncmp(c, "vsitem=", 7) == 0) {
            for (c += 7; *c >= '0' && *c <= '9'; c++) g_srVsItem = g_srVsItem * 10 + (uint32_t)(*c - '0');
            c--;
        }
        if (strncmp(c, "vslog=", 6) == 0) {
            for (c += 6; *c >= '0' && *c <= '9'; c++) g_srVsLog = g_srVsLog * 10 + (uint32_t)(*c - '0');
            c--;
        }
        if (strncmp(c, "crc=", 4) == 0) {
            int32_t v = 0;
            for (c += 4; *c >= '0' && *c <= '9'; c++) v = v * 10 + (*c - '0');
            s_dbgCrc = v;
        }
        if (strncmp(c, "cardfail=", 9) == 0) {
            int32_t v = 0;
            for (c += 9; *c >= '0' && *c <= '9'; c++) v = v * 10 + (*c - '0');
            g_srCardFail = v;
            printf("SRUSH debug: card gone at write %d\n", (int)v);
        }
        if (strncmp(c, "cddropmore=", 11) == 0) {
            uint32_t v = 0;
            for (c += 11; *c >= '0' && *c <= '9'; c++) v = v * 10 + (uint32_t)(*c - '0');
            g_srCdDropMore = v;
        }
        if (strncmp(c, "cdstall=", 8) == 0) {
            uint32_t v = 0;
            for (c += 8; *c >= '0' && *c <= '9'; c++) v = v * 10 + (uint32_t)(*c - '0');
            g_srCdStallTest = v;
        }
        if (strncmp(c, "cdbad=", 6) == 0) {
            uint32_t v = 0;
            for (c += 6; *c >= '0' && *c <= '9'; c++) v = v * 10 + (uint32_t)(*c - '0');
            g_srCdBadTest = v;
            g_srCdSum = 0; /* from here: this file is not the same in the runs that are compared */
        }
        if (strncmp(c, "xalost=", 7) == 0) {
            uint32_t v = 0;
            for (c += 7; *c >= '0' && *c <= '9'; c++) v = v * 10 + (uint32_t)(*c - '0');
            g_srXaLostTest = v;
        }
        if (strncmp(c, "cdretry=", 8) == 0) {
            uint32_t v = 0;
            for (c += 8; *c >= '0' && *c <= '9'; c++) v = v * 10 + (uint32_t)(*c - '0');
            g_srCdRetryTest = v;
        }
        if (strncmp(c, "cddrop=", 7) == 0) {
            uint32_t v = 0;
            for (c += 7; *c >= '0' && *c <= '9'; c++) v = v * 10 + (uint32_t)(*c - '0');
            g_srCdDropTest = v;
            printf("SRUSH debug: CD read %u from now loses its READN\n", (unsigned)v);
        }
        if (strncmp(c, "crash=", 6) == 0) { /* crash=N an exception at frame N, crash=Nh a hang: the crash box */
            uint32_t v = 0;
            for (c += 6; *c >= '0' && *c <= '9'; c++) v = v * 10 + (uint32_t)(*c - '0');
            s_dbgCrash = *c == 'h' ? v | 0x80000000u : v;
        }
        while (*c && *c != '\n') c++;
        if (*c) c++;
    }
}
#endif

/* VERSION.TXT (tools/ps1/gen_version.py): one line, the commit the disc was built from */
extern "C" { char g_srVersion[20]; }
static void readVersionTxt() {
    uint32_t lba = 0, sz = 0;
    if (!sr_ftbFind("VERSION.TXT", &lba, &sz) || sz == 0 || !sr_cdReadBlocking(lba, 1, g_srSector2k)) return;
    g_srVersion[0] = 'v';
    g_srVersion[1] = ' ';
    unsigned n = 2;
    for (uint32_t i = 0; i < sz && n < sizeof(g_srVersion) - 1 && g_srSector2k[i] > ' ' && g_srSector2k[i] < 0x7f; i++)
        g_srVersion[n++] = (char)g_srSector2k[i];
    g_srVersion[n] = 0;
}

bool coreStart(const uint8_t *ftb, uint32_t files, psyqo::CDRomDevice *cd) {
    s_ready = s_hasStage = s_hasModel = s_hasObj = s_hasUi = s_hasAudio = false;
    g_srCoreOk = 0; g_srCoreVcacheOk = 0; g_srCoreTick = 0; g_srCoreSimLines = 0; g_srCoreSimMax = 0;
    s_crc = 0xffffffffu;
    s_prevButtons = 0;
    s_prevInButtons = 0;
    if (!ftb || !cd || files == 0) return false;
    sr_ftbBind(ftb, files);
    if (g_arena[kArPack].room() == 0) arenaInit();
    g_arena[kArPack].reset();
    g_arena[kArPool].reset();
    g_arena[kArOverlay].reset();
    if (vcacheSelfTest()) g_srCoreVcacheOk = 1;
#if SR_DEBUG_OVERLAY || SR_TEST
    readDebugTxt(); /* first: it lies in TEST.OVL, and every load after it uses that memory */
#endif
#if SR_AUDIO
    loadingEnable(ps1AudioLoadIcon());
#endif
    readVersionTxt();

#if SR_MODEL_BENCH
    uint32_t lba = 0, sz = 0;
    s_hasMenusDisc = sr_ftbFind("MENUS.OVL", &lba, &sz) || sr_ftbFind("MNDATA.PAK", &lba, &sz);
    sr_ftbFullDisc(s_hasMenusDisc); /* from here a missing file stops at the disc error screen */
    if (s_hasMenusDisc) s_hasMenusDisc = sr_ftbNeed("MENUS.OVL", &lba, &sz) && sr_ftbNeed("MNDATA.PAK", &lba, &sz);
    s_soakMode = s_hasMenusDisc && sr_ftbFind("SOAK.TAG", &lba, &sz);
    if (s_soakMode) g_srCard.mode = SR_CARD_OFF;
    g_srSoakCycle = 0;
    g_srSoakDrift = 0;
    s_soakPhase = 0;
    s_soakStepTick = 0;
    if (s_hasMenusDisc) {
        if (s_dbgVs[0] >= 0) {
            MenuRequest req{};
            req.kind = MENU_REQ_VS_STAGE;
            req.zone = s_dbgVs[0];
            req.act = s_dbgVs[1];
            req.character = s_dbgVs[2];
            req.character2 = s_dbgVs[3];
            req.cpu = s_dbgVs[4];
            s_dbgVs[0] = -1;
            if (startVs(req)) return true;
        }
        if (s_dbgStory[0] >= 0) {
            /* as MENU_REQ_STAGE from the story zone map (stage_new 1: a first visit) */
            MenuRequest req{};
            req.kind = MENU_REQ_STAGE;
            req.zone = s_dbgStory[0];
            req.act = s_dbgStory[1];
            req.character = s_dbgStory[2];
            req.mode = UI_MODE_STORY;
            s_dbgStory[0] = -1;
            g_srMenusDbgStory[0] = req.zone;
            g_srMenusDbgStory[1] = req.act;
            g_srMenusDbgStory[2] = req.character;
            s_lastReq = req;
            s_menuMode = req.mode;
            s_storyStageNew = 1;
            s_csReq = req;
            if (req.act == 2 && startCutsceneInternal(CS_SCRIPT, 0, req.zone, req.character, nullptr, CsAfter::Stage))
                return true;
            s_ready = false;
            s_csAfter = CsAfter::Stage;
            startAfterCutscene();
            return true;
        }
        if (s_dbgSpecial[0] >= 0 && s_dbgSpecial[0] < 7) { /* 9: only the options, for one entered from an act */
            const int n = s_dbgSpecial[0];
            s_dbgSpecial[0] = -1;
            if (startSpecialInternal(n)) return true;
        }
        if (s_dbgCutscene[0] > 0) {
            s_csReq = MenuRequest{};
            s_csReq.character = s_dbgCutscene[2];
            const int kind = s_dbgCutscene[0];
            s_dbgCutscene[0] = -1;
            /* the endings as the menus start them (run_ending: zone 7 / 8, then PostStaffRoll or the logo) */
            const bool ending = kind == CS_ENDING || kind == CS_EXTRA_ENDING;
            if (startCutsceneInternal(static_cast<CsKind>(kind), s_dbgCutscene[1],
                                      kind == CS_ENDING ? 7 : kind == CS_EXTRA_ENDING ? 8 : 0, s_csReq.character,
                                      ending ? "sys" : nullptr, ending ? CsAfter::MenusEnding : CsAfter::Menus))
                return true;
        }
        return startMenusInternal(false, MENU_EXIT_QUIT, 0, 3, 0, 0);
    }
    return startStageInternal(nullptr, -1, 0, 1, 1, false);
#else
    uint32_t lba = 0, sz = 0;
    chainSetExternalArena(nullptr, nullptr, 0);
    arenaSetMergedPackPool(false);
    SR_DBG(sr_dbgVramReset());
    if (!sr_ftbNeed("TRIG.BIN", &lba, &sz) || sz < 16640) return false;
    uint8_t *trigBuf = g_arena[kArPack].alloc((sz + 2047u) & ~2047u, 64);
    if (!trigBuf || !sr_cdReadBlocking(lba, (sz + 2047u) / 2048u, trigBuf)) return false;
    if (!sr_ftbNeed("PHYS.BIN", &lba, &sz) || sz < 64) return false;
    uint8_t *physBuf = g_arena[kArPack].alloc((sz + 2047u) & ~2047u, 64);
    if (!physBuf || !sr_cdReadBlocking(lba, (sz + 2047u) / 2048u, physBuf)) return false;
    const uint32_t physSz = sz;
    s_chara = (sr_ftbFind("BLZ.PAK", &lba, &sz) || sr_ftbFind("BLZ.TAG", &lba, &sz)) ? 1 : 0;
    static const struct { const char *pak; const char *name; } kStages[] = {
        {"Z11.PAK", "z11"}, {"Z12.PAK", "z12"},
    };
    bool foundStage = false;
    for (unsigned si = 0; si < 2; si++) {
        if (sr_ftbFind(kStages[si].pak, &lba, &sz)) { s_stageName = kStages[si].name; foundStage = true; break; }
    }
    if (!foundStage) return false;
    rlvl_header_t *hdrBuf = reinterpret_cast<rlvl_header_t *>(g_arena[kArPack].alloc(sizeof(rlvl_header_t), 64));
    uint8_t *stgTmp = g_arena[kArPool].alloc((sz + 2047u) & ~2047u, 64);
    if (!hdrBuf || !stgTmp || !sr_cdReadBlocking(lba, (sz + 2047u) / 2048u, stgTmp)) return false;
    if (stageParse(s_stage, stgTmp, sz) && stageUpload(s_stage)) s_hasStage = true;
    uint8_t *stgBuf = g_arena[kArPack].alloc(sz, 64);
    if (!stgBuf) return false;
    memcpy(stgBuf, stgTmp, sz);
    g_arena[kArPool].reset();
    const s16 *trig = reinterpret_cast<const s16 *>(trigBuf);
    dcp_set_trig(trig, trig + 8192);
    if (dcp_set_physics(physBuf, physSz) != 2) return false;
    if (!bindStageFromRpak(hdrBuf, stgBuf, sz)) return false;
    s_ready = true; g_srCoreOk = 1; g_srCoreX = s_player.x; g_srCoreY = s_player.y;
    return true;
#endif
}

/* ============================================================================
 * P15: story cutscenes. DC main.c's run_cutscene: one cutscene runs to its end in its own loop (here: the core's
 * cutscene mode), with the stage and the menus gone; CUTSCENE.OVL takes the overlay slot and the merged Pack + Pool
 * arena is its heap (docs/ports/sonic-rush/execution/p15-cutscenes.md D15-1).
 * ============================================================================ */
namespace {
static bool startCutsceneInternal(CsKind kind, int id, int zone, int character, const char *returnBank, CsAfter after) {
    sceneBegin();
    uint32_t lba = 0, sz = 0;
    s_ready = s_inMenus = s_inCutscene = false;
    s_csAfter = after;
#if SR_AUDIO
    if (s_audioInited) {
        bgm_stop_sound_all();
        sound_stop_all();
        PS1XaStop();
    }
#endif
    chainSetExternalArena(nullptr, nullptr, 0);
    arenaSetMergedPackPool(true);
    g_arena[kArPack].reset();
    g_arena[kArOverlay].reset();
    SR_DBG(sr_dbgVramReset());
    ensureSaveBackend();
    ensureAudioInit();
    if (!sr_ftbNeed("CUTSCENE.OVL", &lba, &sz) || sz == 0 || sz > SR_ARENA_OVERLAY_BYTES) {
        printf("SRUSH cutscene: CUTSCENE.OVL missing\n");
        return false;
    }
    const uint32_t ovlAligned = (sz + 2047u) & ~2047u;
    uint8_t *ovlDst = g_arena[kArOverlay].alloc(ovlAligned, 64);
    if (!ovlDst || !sr_cdReadBlocking(lba, ovlAligned >> 11, ovlDst)) {
        printf("SRUSH cutscene: CUTSCENE.OVL read fail\n");
        return false;
    }
    syscall_flushCache();
    g_ps1CutsceneOps = nullptr;
    cutscene_ovl_register();
    if (!g_ps1CutsceneOps) return false;
    /* the overlay's .bss: zeroed (it is not part of the file) */
    {
        uint8_t *end = reinterpret_cast<uint8_t *>(__sru_cutsceneovl_end);
        if (end > ovlDst + sz) memset(ovlDst + sz, 0, (size_t)(end - (ovlDst + sz)));
    }
    /* TRIG.BIN (dcp_sin / dcp_cos: the transform, the boss runtime's camera): the pointer the last scene set is into
     * the Pack arena just reset, which the cutscene's heap now overwrites (or NULL after a boot straight to a story
     * stage), so the cutscene reads its own copy */
    {
        uint32_t tl = 0, ts = 0;
        uint8_t *trigBuf = nullptr;
        if (!sr_ftbNeed("TRIG.BIN", &tl, &ts) || ts < 16640 ||
            !(trigBuf = g_arena[kArPack].alloc((ts + 2047u) & ~2047u, 64)) ||
            !sr_cdReadBlocking(tl, (ts + 2047u) >> 11, trigBuf)) {
            printf("SRUSH cutscene: TRIG.BIN missing\n");
            return false;
        }
        const s16 *trig = reinterpret_cast<const s16 *>(trigBuf);
        dcp_set_trig(trig, trig + 8192);
    }
    /* room() counts from the unaligned top: leave the 64-byte alignment slack */
    uint32_t heapBytes = (g_arena[kArPack].room() - 64u) & ~63u;
    uint8_t *heapBase = g_arena[kArPack].alloc(heapBytes, 64);
    heapBytes = bankRoom(heapBase, heapBytes);
    CsStory st;
    memset(&st, 0, sizeof(st));
    st.character = character;
    st.zone = zone;
    st.stage_new = s_storyStageNew;
    st.save_flags = gSaveData.unk8;
    st.sonic_progress = gSaveData.unkC;
    st.blaze_progress = gSaveData.unk64;
    st.language = s_menuLang;
    st.sonic_emeralds = gSaveData.unkF & 0x7f;
    const uint32_t t0 = g_srCdVblanks;
    if (!heapBase || !g_ps1CutsceneOps->start(heapBase, heapBytes, &st, kind, id, character, returnBank)) {
        printf("SRUSH cutscene: %d/%d not started\n", (int)kind, id);
        return false;
    }
    printf("SRUSH cutscene: %d/%d zone %d ready, ovl %uK heap %uK, load %u vblanks\n", (int)kind, id, zone,
           (unsigned)(ovlAligned >> 10), (unsigned)(heapBytes >> 10), (unsigned)(g_srCdVblanks - t0));
    s_inCutscene = true;
    s_ready = true;
    return true;
}

/* ============================================================================
 * P13: one Special Stage (SPECIAL.OVL), alone in memory as a cutscene: the act it was entered from is loaded again
 * afterwards. stage 0..6: the zone's emerald. false: not started (nothing is running).
 * ============================================================================ */
static uint32_t s_spTicks;
static bool s_spLegend = true;   /* the controller card: once a session */
static bool startSpecialInternal(int stage) {
    sceneBegin();
    uint32_t lba = 0, sz = 0;
    s_ready = s_inMenus = s_inCutscene = s_inSpecial = false;
#if SR_AUDIO
    if (s_audioInited) {
        bgm_stop_sound_all();
        sound_stop_all();
        PS1XaStop();
    }
#endif
    chainSetExternalArena(nullptr, nullptr, 0);
    arenaSetMergedPackPool(true);
    g_arena[kArPack].reset();
    g_arena[kArOverlay].reset();
    SR_DBG(sr_dbgVramReset());
    ensureSaveBackend();
    ensureAudioInit();
    if (!sr_ftbNeed("SPECIAL.OVL", &lba, &sz) || sz == 0 || sz > SR_ARENA_OVERLAY_BYTES) {
        printf("SRUSH special: SPECIAL.OVL missing\n");
        return false;
    }
    const uint32_t ovlAligned = (sz + 2047u) & ~2047u;
    uint8_t *end = reinterpret_cast<uint8_t *>(__sru_specialovl_end);
    uint8_t *ovlDst = g_arena[kArOverlay].alloc(ovlAligned, 64);
    if (!ovlDst || !sr_cdReadBlocking(lba, ovlAligned >> 11, ovlDst)) return false;
    if (end > ovlDst + sz) memset(ovlDst + sz, 0, (size_t)(end - (ovlDst + sz)));
    if (end > ovlDst + ovlAligned) g_arena[kArOverlay].alloc((uint32_t)(end - (ovlDst + ovlAligned)), 4); /* its .bss */
    syscall_flushCache();
    g_ps1SpecialOps = nullptr;
    special_ovl_register();
    if (!g_ps1SpecialOps) return false;
    uint32_t heapBytes = (g_arena[kArPack].room() - 64u) & ~63u;
#if SR_DEBUG_OVERLAY
    if (g_srVsProf == 1) heapBytes -= 66u * 1024u; /* the sampling profiler's table */
#endif
    uint8_t *heapBase = g_arena[kArPack].alloc(heapBytes, 64);
    const uint32_t t0 = g_srCdVblanks;
#if SR_DEBUG_OVERLAY || SR_TEST
    const int quota = s_dbgSpecial[1] | s_dbgSpecial[2] << 1;
#else
    const int quota = 0;
#endif
    if (!heapBase || !g_ps1SpecialOps->start(heapBase, heapBytes, stage, s_emeralds & 0x7f, s_menuLang, s_spLegend, quota)) {
        g_ps1SpecialOps = nullptr;
        return false;
    }
    printf("SRUSH special: stage %d ready, ovl %uK heap %uK, load %u vblanks\n", stage + 1, (unsigned)(ovlAligned >> 10),
           (unsigned)(heapBytes >> 10), (unsigned)(g_srCdVblanks - t0));
    s_spLegend = false;
    s_spTicks = 0;
    s_inSpecial = s_ready = true;
    return true;
}
/* the act the Special Stage was entered from, as it was left (DC run_special_stage's end) */
static void returnToStage() {
    char pakName[16];
    stagePakForRequest(s_ss.zone, s_ss.act, pakName);
    if (startStageInternal(pakName, s_chara, s_menuMode, s_menuDiff, s_menuLang, false)) return;
    s_ss.active = false;
    teardownStage();
    startMenusInternal(true, MENU_EXIT_QUIT, 0, s_ss.lives, s_emeralds, 0);
}
/* pause menu, Restart (DC main.c, UI_EXIT_RESTART): the same act loaded again from its start, the lives as they are */
static void restartStage() {
    char pakName[16];
    stagePakForRequest(g_dcp_world.zone, g_dcp_world.act, pakName);
    const int lives = g_dcp_world.lives;
    teardownStage();
    s_restartLives = lives;
    const bool ok = startStageInternal(pakName, s_chara, s_menuMode, s_menuDiff, s_menuLang, false);
    s_restartLives = -1;
    if (ok) return;
    teardownStage();
    startMenusInternal(true, MENU_EXIT_QUIT, 0, lives, s_emeralds, 0);
}
/* DC run_special_stage: Player_ExitToSpecialStage took the player */
static void enterSpecialFromStage() {
    s_ssPending = false;
    s_ss.rings = s_player.rings;
    s_ss.ringsTotal = s_player.rings_total;
    s_ss.tension = s_player.tension;
    s_ss.shield = s_player.pf & 0x30000000u;
    s_ss.water = s_player.pf2 & 0x8000u;
    s_ss.x = s_player.x >> 8;
    s_ss.y = (s_player.y >> 8) + (s_player.grav_rot != 0 ? -0x118 : 0x118); /* Player_Destructor: unk5 = gravity flipped */
    s_ss.frame = g_dcp_world.frame;
    s_ss.score = g_ui_game.total;
    s_ss.lives = g_dcp_world.lives;
    s_ss.zone = g_dcp_world.zone;
    s_ss.act = g_dcp_world.act;
    chainWait();
    s_ssRoom = 0;
    objects_save_event_state(); /* into the primitive buffers: nothing is drawn until they are moved */
    teardownStage();
    s_ssBytes = s_ssRoom;
    objects_event_state_move(s_ssBytes ? arenaKeepTop(s_ssBytes) : nullptr);
    chainBegin();
    s_ss.active = true;
    printf("SRUSH special: from zone %d act %d at (%d,%d), rings %d, %u B kept\n", s_ss.zone, s_ss.act, s_ss.x,
           s_ss.y, (int)s_ss.rings, (unsigned)s_ssBytes);
    if (!startSpecialInternal(s_ss.zone)) returnToStage();
}
static void finishSpecial() {
    SpecialResult r;
    memset(&r, 0, sizeof(r));
    g_ps1SpecialOps->result(&r);
    g_ps1SpecialOps->shutdown();
    g_ps1SpecialOps = nullptr;
    s_inSpecial = false;
    printf("SRUSH special: stage %d %s, rings %d of %d / %d, %d frames\n", r.stage + 1, r.cleared ? "cleared" : "failed",
           r.rings, r.quota_1, r.quota_2, r.frames);
    s_emeralds = r.emerald_flags;   /* SpecialStage_Shutdown: unk28 |= 1 << stage when cleared */
    if (s_ss.active) {
        returnToStage();
        return;
    }
    startMenusInternal(false, MENU_EXIT_QUIT, 0, 3, 0, 0);
}

/* the frame on screen (the last one the menus drew) into (x,256) with GP0 80h, once the GPU is idle: CUTSCENE.OVL
 * keeps that rectangle for a CS_TALK_MAP and copies it behind the talk every frame */
static void holdDisplayedFrame(uint32_t x) {
    loadingEnd(); /* never the loading picture in the kept frame */
    chainWait();
    /* coreTick runs after this frame's chainBegin: the menus' last drawn frame is in the other buffer */
    const uint32_t srcY = g_srFbY ? 0u : 256u;
    while ((psyqo::Hardware::GPU::Ctrl & (1u << 26)) == 0) {}
    psyqo::Hardware::GPU::Data = 0x01000000u;   /* clear the cache */
    while ((psyqo::Hardware::GPU::Ctrl & (1u << 26)) == 0) {}
    psyqo::Hardware::GPU::Data = 0x80000000u;
    psyqo::Hardware::GPU::Data = srcY << 16;
    psyqo::Hardware::GPU::Data = (256u << 16) | x;
    psyqo::Hardware::GPU::Data = (240u << 16) | 320u;
    while ((psyqo::Hardware::GPU::Ctrl & (1u << 26)) == 0) {}
    g_srCsHeldFrame = (int)x;
}

/* ============================================================================
 * REG-114: the talks inside the fights of Zone 7 (ids 0xa / 0xb) and the Final Zone (0xf / 0x10). The Dreamcast draws
 * the talk over the frozen fight (System_Freeze). Here the fight's last frame is kept in VRAM as the talk's background
 * and the talk's part of CUTSCENE.OVL takes the place of the boss code; its heap is the end of the boss pack. Both are
 * read again afterwards, only what the fight changed (the overlay's variables, whatever lies behind it) is kept in RAM.
 * VRAM: boss pages 4..10, x 512..959 of y 256: five hold the frame, two the talk's pictures. The CLUT rows 240..255 the
 * talk uses are kept in the 16 rows under the held frame.
 * ============================================================================ */
constexpr uint32_t kTalkHeap = 200u * 1024u;     /* 97 KiB of talk (Blaze, Japanese), 24 of tables, 32 of directory */
constexpr uint32_t kTalkX = 512;

static void vramCopy(uint32_t from, uint32_t to, uint32_t size) {
    while ((psyqo::Hardware::GPU::Ctrl & (1u << 26)) == 0) {}
    psyqo::Hardware::GPU::Data = 0x80000000u;
    psyqo::Hardware::GPU::Data = from;
    psyqo::Hardware::GPU::Data = to;
    psyqo::Hardware::GPU::Data = size;
    while ((psyqo::Hardware::GPU::Ctrl & (1u << 26)) == 0) {}
}
#if SR_DEBUG_OVERLAY || SR_TEST
static uint32_t wordSum(const uint8_t *p, const uint8_t *end) {
    uint32_t v = 0;
    for (; p < end; p += 4) v = (v << 5 | v >> 27) ^ *reinterpret_cast<const uint32_t *>(p);
    return v;
}
#endif

__attribute__((optimize("Os"))) static void bossTalkEnd() {
    BossTalk &b = s_bt;
    uint8_t *slot = reinterpret_cast<uint8_t *>(__sru_overlay_slot);
    chainWait();
    g_srCsTalkOnly = g_srCsHeldFrame = 0;
    vramCopy((496u << 16) | kTalkX, 240u << 16, (16u << 16) | 320u);
    /* the boss's pages under the talk, through the heap the talk has left, then the navigator's */
    bool ok = sr_cdReadBlocking(b.pakLba, 1, b.heap);
    uint32_t at = 0, pages = 0;
    for (unsigned i = 0; ok && i < le16(b.heap + 6); i++) {
        const uint8_t *e = b.heap + 32u + i * 16u;
        if (memcmp(e, "MTPG", 4) == 0) { at = le32(e + 4) >> 11; pages = le32(e + 8) >> 15; }
    }
    uint16_t x[8], y[8];
    for (unsigned i = 0; i < 8; i++) { x[i] = (uint16_t)(kTalkX + 64u * i); y[i] = 256; }
    if (pages > 4) ok = cdPagesToVram(b.pakLba + at + 4u * 16u, pages - 4u, b.heap, x, y) && ok;
    ps1NaviFromCd(s_chara, b.lang, x, y, bossPakFreePages(x, y, 4), b.heap);
    /* the RAM: the pack's end, the overlay's code, what the fight had changed */
    const uint32_t from = (uint32_t)(b.heap - b.pak);
    if (from < b.pakBytes) ok = sr_cdReadBlocking(b.pakLba + (from >> 11), (b.pakBytes - from) >> 11, b.heap) && ok;
    ok = sr_cdReadBlocking(b.ovlLba, ((uint32_t)(b.vars - slot) + 2047u) >> 11, slot) && ok;
    memcpy(b.vars, b.keep, b.keepBytes);
    syscall_flushCache();
    g_arena[kArPack].release(b.arenaMark);
    if (b.list1) chainEnableBossDoubleBuf(b.list1, b.words);
    else chainBegin();
#if SR_DEBUG_OVERLAY || SR_TEST
    printf("SRUSH talk: fight back, read %d, code and variables %s, pack %s\n", (int)ok,
           wordSum(slot, b.vars + b.keepBytes) == b.sum[0] ? "same" : "CHANGED",
           wordSum(b.heap, b.pak + b.pakBytes) == b.sum[1] ? "same" : "CHANGED");
#else
    if (!ok) printf("SRUSH talk: the fight could not be read again\n");
#endif
}

__attribute__((optimize("Os"))) static void bossTalkStart() {
    BossTalk &b = s_bt;
    const int id = b.want;
    b.want = 0;
    uint32_t lba = 0, sz = 0;
    uint8_t *slot = reinterpret_cast<uint8_t *>(__sru_overlay_slot);
    uint8_t *codeEnd = reinterpret_cast<uint8_t *>(__sru_cstalk_bss), *end = reinterpret_cast<uint8_t *>(__sru_cstalk_end);
    if (!b.pak || !b.vars || !sr_ftbFind("CUTSCENE.OVL", &lba, &sz)) return;
    end = reinterpret_cast<uint8_t *>(((uintptr_t)end + 3u) & ~3u);
    b.keepBytes = end > b.vars ? (uint32_t)(end - b.vars) : 0u;
    Arena &a = g_arena[kArPack];
    b.arenaMark = a.mark();
    uint8_t *top = reinterpret_cast<uint8_t *>((uintptr_t)(a.mark() + a.room()) & ~63u);
    /* the second drawing list is free too: its frame is drawn, and the talk builds into the built-in pair */
    uint8_t *low = b.list1 ? reinterpret_cast<uint8_t *>(b.list1) : a.mark();
    b.keep = top - ((b.keepBytes + 63u) & ~63u);
    if (b.keep < low || b.keep < b.pak + kTalkHeap) {
        printf("SRUSH talk: no room (%u B to keep)\n", (unsigned)b.keepBytes);
        return;
    }
    b.heap = b.pak + ((uint32_t)(b.keep - b.pak - kTalkHeap) & ~2047u);
    loadingScene();
    holdDisplayedFrame(kTalkX);
    vramCopy(240u << 16, (496u << 16) | kTalkX, (16u << 16) | 320u);
    chainSetExternalArena(nullptr, nullptr, 0);
    a.alloc(a.room() - 64u, 64);   /* nobody else takes from it meanwhile */
#if SR_DEBUG_OVERLAY || SR_TEST
    b.sum[0] = wordSum(slot, b.vars + b.keepBytes);
    b.sum[1] = wordSum(b.heap, b.pak + b.pakBytes);
#endif
    memcpy(b.keep, b.vars, b.keepBytes);
    g_ps1CutsceneOps = nullptr;
    const uint32_t code = (uint32_t)(codeEnd - slot);
    bool ok = sr_cdReadBlocking(lba, (code + 2047u) >> 11, slot);
    if (ok) {
        memset(codeEnd, 0, (size_t)(end - codeEnd));
        syscall_flushCache();
        cutscene_ovl_register();
        CsStory st;
        memset(&st, 0, sizeof(st));
        st.character = s_chara;
        st.zone = g_dcp_world.zone;
        st.save_flags = gSaveData.unk8;
        st.language = b.lang;
        g_srCsTalkOnly = 1;
        ok = g_ps1CutsceneOps && g_ps1CutsceneOps->start(b.heap, (uint32_t)(b.keep - b.heap), &st, CS_TALK, id, s_chara, nullptr);
    }
    if (!ok) {
        printf("SRUSH talk: %#x not started\n", (unsigned)id);
        g_ps1CutsceneOps = nullptr;
        bossTalkEnd();
        return;
    }
    printf("SRUSH talk: %#x, %u B kept, heap %uK, %uK of the pack to read again\n", (unsigned)id, (unsigned)b.keepBytes,
           (unsigned)((uint32_t)(b.keep - b.heap) >> 10), (unsigned)((b.pak + b.pakBytes - b.heap) >> 10));
    s_csAfter = CsAfter::BossFight;
    s_csReq.character = s_chara;
    s_inCutscene = true;
}

/* DC main.c cs_finish: DemoScript_Finish / TalkDemo_MarkSeen / StaffRoll_State_Finish write the save */
static void startAfterCutscene() {
    if (s_csAfter == CsAfter::BossFight) { bossTalkEnd(); return; }
    g_srCsHeldFrame = 0;
    if (s_csAfter == CsAfter::ZoneMapResume) {
        /* the talk over the zone map ended: the map again, at the step after the talk */
        if (startMenusInternal(false, MENU_EXIT_QUIT, 0, 3, 0, 0) && g_ps1MenusOps) g_ps1MenusOps->resumeZoneMap(&s_zmResume);
        return;
    }
    if (s_csAfter == CsAfter::MenusEnding) {
        /* run_ending: PostStaffRoll's unlock notices, else the scene the staff roll goes to (SceneChange_ToSegaLogo) */
        if (startMenusInternal(false, MENU_EXIT_QUIT, 0, 3, 0, 0) && g_ps1MenusOps && s_csNext == CS_NEXT_UNLOCK_NOTICES)
            g_ps1MenusOps->postStaffRoll();
        return;
    }
    if (s_csAfter == CsAfter::Menus && s_csNext == CS_NEXT_ZONEMAP) {
        /* DemoScript 4 (SceneChange_ToZoneMap_1_0, progress saved): the zone map */
        startMenusInternal(true, MENU_EXIT_QUIT, 0, s_csLives, s_emeralds, 0);
        return;
    }
    if (s_csAfter == CsAfter::Stage) {
        char pakName[16];
        stagePakForRequest(s_csReq.zone, s_csReq.act, pakName);
        if (startStageInternal(pakName, s_csReq.character, s_csReq.mode, s_menuDiff, s_menuLang, false)) return;
        startMenusInternal(true, MENU_EXIT_QUIT, 0, 3, s_emeralds, 0);
        return;
    }
    if (s_csAfter == CsAfter::MenusCleared) {
        startMenusInternal(true, MENU_EXIT_CLEARED, s_csScore, s_csLives, s_emeralds, s_csTime);
        return;
    }
    startMenusInternal(false, MENU_EXIT_QUIT, 0, 3, 0, 0);
}

static void finishCutscene() {
    const CsResult *r = g_ps1CutsceneOps ? g_ps1CutsceneOps->result() : nullptr;
    s_csNext = r ? r->next : CS_NEXT_NONE;
    if (r) {
        const int chara = s_csReq.character;
        if (r->progress >= 0) {
            if (chara) SaveData_SetBlazeProgress((uint16_t)r->progress);
            else SaveData_SetSonicProgress((uint16_t)r->progress);
            SaveData_StoreLives(chara, (uint8_t)g_dcp_world.lives, (uint16_t)s_emeralds);
        }
        if (r->set_save_flags) SaveData_SetProgressFlags(SaveData_GetProgressFlags() | r->set_save_flags);
        if (r->set_sonic_progress >= 0) SaveData_SetSonicProgress((uint16_t)r->set_sonic_progress);
        if (r->set_blaze_progress >= 0) SaveData_SetBlazeProgress((uint16_t)r->set_blaze_progress);
        if (r->game_cleared) SaveData_SetGameCleared();
        if (r->progress >= 0 || r->set_save_flags || r->set_sonic_progress >= 0 || r->set_blaze_progress >= 0 ||
            r->game_cleared)
            SaveData_Commit();
        printf("SRUSH cutscene: end, next %d progress %d flags %#x\n", (int)r->next, r->progress,
               (unsigned)r->set_save_flags);
    }
    if (g_ps1CutsceneOps) g_ps1CutsceneOps->shutdown();
    g_ps1CutsceneOps = nullptr;
    s_inCutscene = false;
}

/* P17: one Battle Play race (DC run_vs_stage's loop body) */
static bool startVs(const MenuRequest &r) {
    s_vsReq = r;
    if (s_vsReq.character2 == s_vsReq.character) s_vsReq.character2 = !s_vsReq.character; /* never the same one */
    char pakName[16];
    stagePakForRequest(r.zone, r.act, pakName);
    memset(s_vsPrev, 0, sizeof(s_vsPrev));
    s_vsPrevKeys[0] = s_vsPrevKeys[1] = 0;
    s_vsLoading = true;
    const bool ok = startStageInternal(pakName, s_vsReq.character, 1, s_menuDiff, s_menuLang, false);
    s_vsLoading = false;
    if (!ok) teardownStage();
    return ok;
}

static void vsTick(uint32_t pad1, uint32_t pad2) {
    const uint32_t pads[2] = {pad1, pad2};
    InputState in[2];
    uint16_t held[2], pressed[2], released[2];
    for (int i = 0; i < 2; i++) {
        in[i] = InputState{};
        in[i].held = mapPs1ToInputState(pads[i]);
        in[i].pressed = in[i].held & ~s_vsPrev[i].held;
        in[i].released = s_vsPrev[i].held & ~in[i].held;
        s_vsPrev[i] = in[i];
        held[i] = mapPs1Pad(pads[i]);
        pressed[i] = (uint16_t)(held[i] & ~s_vsPrevKeys[i]);
        released[i] = (uint16_t)(s_vsPrevKeys[i] & ~held[i]);
        s_vsPrevKeys[i] = held[i];
    }
    const int r = vsPs1Tick(in, held, pressed, released);
    if (r == VS_PS1_RUN) {
        rumbleStage(&s_player);
        return;
    }
    VsRaceResult res;
    vsPs1End(&res);
    s_inVs = false;
    g_dcp_world.mode = 0;
    g_dcp_world.flags = 0;
    teardownStage();
    const MenuRequest race = s_vsReq;
    if (r == VS_PS1_RESTART && startVs(race)) return;
    if (startMenusInternal(false, MENU_EXIT_QUIT, 0, 3, 0, 0) && g_ps1MenusOps) g_ps1MenusOps->vsExit(&race, &res);
}
}  // namespace

void coreTick(uint32_t padButtons, uint32_t pad2Buttons) {
    if (!s_ready) return;
#if SR_DEBUG_OVERLAY || SR_TEST
    if (s_dbgCrash && ::g_srFrame > (s_dbgCrash & 0x7fffffffu)) {
        if (!(s_dbgCrash >> 31)) asm volatile(".word 0xfc000000"); /* no such instruction: the emulators do not trap a misaligned store */
        for (;;) asm volatile("");
    }
    if (s_dbgAutoPress > 0 && ((g_srCoreTick ? g_srCoreTick : ::g_srFrame) % (uint32_t)s_dbgAutoPress) < 4u) padButtons |= 1u << 14;
    if (s_dbgRumble) {
        static uint32_t last;
        const uint32_t m = g_srRumbleMotors;
        if (m != last)
            printf("SRUSH pad: motors %04x pad %u tick %u state %08x anim %x\n", (unsigned)m, (unsigned)g_srRumblePad,
                   (unsigned)g_srCoreTick, (unsigned)(uintptr_t)s_player.state, (unsigned)s_player.anim);
        last = m;
    }
#endif
    const uint16_t l0 = lines();
    const uint32_t tick = g_srCoreTick;
#if SR_DEBUG_OVERLAY && SR_MODEL_BENCH
    if (g_srVsProf == 1 && !s_inMenus && !s_inVs && !s_inSpecial && !s_inCutscene) { /* acts and bosses: 600 ticks from prof=1,TICK */
        static uint32_t at; /* counted in the scene: a boss's opening counts in g_srCoreTick */
        if (++at == (uint32_t)s_spProfAt) profStart();
        if (at == (uint32_t)s_spProfAt + 600u) profStop();
    }
#endif

#if SR_MODEL_BENCH
#if SR_DEBUG_OVERLAY
    if (s_dbgTalkAt && s_isBoss && g_dcp_world.frame == (u32)s_dbgTalkAt) {
        s_dbgTalkAt = 0;
        s_bt.want = (g_dcp_world.zone == 6 ? 0xa : 0xf) + s_chara;
    }
#endif
    if (s_bt.want) bossTalkStart();
    if (s_inCutscene && g_ps1CutsceneOps) {
        InputState in{};
        in.held = mapPs1ToInputState(padButtons);
        in.pressed = in.held & ~s_prevInButtons;
        in.released = s_prevInButtons & ~in.held;
        s_prevInButtons = in.held;
        const int done = g_ps1CutsceneOps->runFrame(&in);
#if SR_AUDIO
        sound_update();
        audio_update();
#endif
        g_srCoreTick = tick + 1;
        if (done) {
            finishCutscene();
            startAfterCutscene();
        }
        return;
    }
#endif

#if SR_MODEL_BENCH
    if (s_inSpecial && g_ps1SpecialOps) {
        InputState in{};
        in.dpad = mapPs1ToInputState(g_srPadDirect) & (IN_LEFT | IN_RIGHT | IN_UP | IN_DOWN);
        in.held = mapPs1ToInputState(padButtons);
        in.pressed = in.held & ~s_prevInButtons;
        in.released = s_prevInButtons & ~in.held;
        s_prevInButtons = in.held;
        in.ax = g_srStickX;
        in.lt = in.held & IN_L ? 255 : 0;
        in.rt = in.held & IN_R ? 255 : 0;
#if SR_DEBUG_OVERLAY
        if (g_srVsProf == 1 && ++s_spTicks == s_spProfAt) profStart();
        if (g_srVsProf == 1 && s_spTicks == s_spProfAt + 200) profStop();
#endif
        const int done = g_ps1SpecialOps->runFrame(&in);
#if SR_AUDIO
        sound_update();
        audio_update();
#endif
        g_srCoreTick = tick + 1;
        g_srCoreSimLines = (uint16_t)(lines() - l0);
        if (done) finishSpecial();
        return;
    }
    if (s_inMenus && g_ps1MenusOps) {
        InputState in{};
        in.held = mapPs1ToInputState(padButtons);
        in.pressed = in.held & ~s_prevInButtons;
        in.released = s_prevInButtons & ~in.held;
        s_prevInButtons = in.held;

        {
#if SR_DEBUG_OVERLAY || SR_TEST
            static uint32_t lastOver;
            if (g_srChainOverflows > lastOver) printf("SRUSH menus: %u packets did not fit\n", (unsigned)(g_srChainOverflows - lastOver));
            lastOver = g_srChainOverflows;
#endif
            static uint32_t prev2;
            InputState in2{};
            in2.held = mapPs1ToInputState(pad2Buttons);
            in2.pressed = in2.held & ~prev2;
            in2.released = prev2 & ~in2.held;
            prev2 = in2.held;
            g_ps1MenusOps->setPad2(&in2);
        }

        /* P14 WP3: Automated 20-cycle Title -> ZoneMap -> Stage -> Quit -> ZoneMap -> Title soak test (SOAK.TAG). */
        if (s_soakMode) {
            s_soakStepTick++;
            if (s_soakPhase == 0 && s_soakStepTick >= 15) {
                /* Title -> Stage (Z11) */
                g_ps1MenusOps->shutdown();
                s_inMenus = false;
                if (startStageInternal("Z11.PAK", 0, 0, 1, s_menuLang, false)) {
                    s_soakPhase = 1;
                    s_soakStepTick = 0;
                    return;
                }
            } else if (s_soakPhase == 2 && s_soakStepTick >= 15) {
                /* ZoneMap -> Title (complete 1 full cycle, record stats!) */
                MenusStats st{};
                g_ps1MenusOps->getStats(&st);
                g_ps1MenusOps->shutdown();
                s_inMenus = false;
                g_srSoakCycle = g_srSoakCycle + 1;
                const uint32_t curHeap = st.heapUsed;
                const uint32_t curSpu =
#if SR_AUDIO
                    g_srSndSpuBytes;
#else
                    0u;
#endif
                if (g_srSoakCycle == 1) {
                    s_soakBaseHeap = curHeap;
                    s_soakBaseSpu = curSpu;
                } else if (curHeap != s_soakBaseHeap || curSpu != s_soakBaseSpu || st.heapFails != 0 ||
                           PS1StackGuardBroken()) {
                    g_srSoakDrift = g_srSoakDrift + 1;
                }
                printf("SRUSH soak %u/20: heap=%u (base=%u) peak=%u fail=%u spu=%u (base=%u) stackFree=%u guard=%d drift=%u\n",
                       (unsigned)g_srSoakCycle, (unsigned)curHeap, (unsigned)s_soakBaseHeap,
                       (unsigned)st.heapPeak, (unsigned)st.heapFails, (unsigned)curSpu, (unsigned)s_soakBaseSpu,
                       (unsigned)PS1StackFree(), (int)PS1StackGuardBroken(), (unsigned)g_srSoakDrift);
                if (g_srSoakCycle >= 20) {
                    printf("SRUSH soak DONE: cycles=%u drift=%u guard=%d\n",
                           (unsigned)g_srSoakCycle, (unsigned)g_srSoakDrift, (int)PS1StackGuardBroken());
                    s_soakMode = false;
                }
                startMenusInternal(false, MENU_EXIT_QUIT, 0, 3, 0, 0);
                s_soakPhase = 0;
                s_soakStepTick = 0;
                return;
            }
        }

#if SR_DEBUG_OVERLAY
        static bool s_menuUnlockDone = false;
        if (g_srMenuUnlock == 1 && !s_menuUnlockDone) {
            s_menuUnlockDone = true;
            g_ps1MenusOps->setSavePreset(0x1300u, 26, 28, 0x7fu);
        }
#endif
        /* PS1 EUR 6-language live selector: press SELECT on TitleScreen to cycle En/Fr/De/It/Es/Ja! */
        static bool s_prevSelect = false;
        const bool selNow = (padButtons & 1u) != 0;
        if (selNow && !s_prevSelect && g_ps1MenusOps->select()) {
            /* a memory card screen (language) or Options (vibration) used it */
        } else if (selNow && !s_prevSelect && strcmp(g_ps1MenusOps->sceneName(), "TitleScreen") == 0) {
            s_menuLang = (s_menuLang + 1) % 6;
            g_ps1MenusOps->setLanguage(s_menuLang);
            printf("SRUSH menus: language -> %d\n", s_menuLang);
        }
        s_prevSelect = selNow;
#if SR_DEBUG_OVERLAY
        static uint32_t s_mnTicks;
        if (g_srVsProf == 1 && ++s_mnTicks == (uint32_t)s_spProfAt) profStart();
        if (g_srVsProf == 1 && s_mnTicks == (uint32_t)s_spProfAt + 200u) profStop();
#endif
        MenuRequest req = g_ps1MenusOps->runFrame(&in);
        if (req.kind == MENU_REQ_UNAVAILABLE && req.scene) {
            /* P15: the scenes the menus hand to main.c (DC main.c: run_ending, run_cutscene, the talk hook) */
            CsKind k = CS_NONE;
            int id = 0, zone = 0;
            CsAfter after = CsAfter::Menus;
            if (!strcmp(req.scene, "TalkMap")) {
                k = CS_TALK_MAP; id = -1 - req.demo; after = CsAfter::ZoneMapResume;
                g_ps1MenusOps->talkResume(&s_zmResume);
            } else if (!strcmp(req.scene, "Ending")) {
                k = CS_ENDING; zone = 7; after = CsAfter::MenusEnding;
            } else if (!strcmp(req.scene, "ExtraEnding")) {
                k = CS_EXTRA_ENDING; zone = 8; after = CsAfter::MenusEnding;
            } else if (!strcmp(req.scene, "DemoScript4")) {
                k = CS_SCRIPT; id = 4; zone = 6;
            }
            if (k != CS_NONE) {
                if (k == CS_TALK_MAP) holdDisplayedFrame(448);
                g_ps1MenusOps->shutdown();
                s_inMenus = false;
                s_csReq = req;
                s_csLives = req.lives > 0 ? req.lives : s_csLives;
                if (startCutsceneInternal(k, id, zone, req.character, "sys", after)) return;
                g_srCsHeldFrame = 0;
                if (k == CS_TALK_MAP) {   /* no talk data: the map goes on as if it had ended (unk88 = 2) */
                    if (startMenusInternal(false, MENU_EXIT_QUIT, 0, 3, 0, 0)) g_ps1MenusOps->resumeZoneMap(&s_zmResume);
                } else {
                    startMenusInternal(false, MENU_EXIT_QUIT, 0, 3, 0, 0);
                }
                return;
            }
        }
        if (req.kind == MENU_REQ_VS_STAGE) {
            s_menuLang = g_ps1MenusOps->getLanguage();
            s_menuDiff = (gSaveData.unk8 & 1u) ? 0 : 1;
            g_ps1MenusOps->shutdown();
            s_inMenus = false;
            g_srMenusActive = 0;
            if (!startVs(req)) startMenusInternal(false, MENU_EXIT_QUIT, 0, 3, 0, 0);
            return;
        }
        if (req.kind != MENU_REQ_NONE && req.kind != MENU_REQ_STAGE && req.kind != MENU_REQ_DEMO) {
            static int s_lastLogged = -1;
            if (s_lastLogged != (int)req.kind) {
                s_lastLogged = (int)req.kind;
                printf("SRUSH menus: request %d (%s) not handled yet\n", (int)req.kind, req.scene ? req.scene : "-");
            }
        }
        s_menuLang = g_ps1MenusOps->getLanguage();
#if SR_AUDIO
        sound_update();
        audio_update();
#endif
        if (req.kind == MENU_REQ_STAGE || req.kind == MENU_REQ_DEMO) {
            s_lastReq = req;
            s_ss.active = false;
            s_emeralds = req.emeralds;
            s_menuMode = req.mode;
            s_menuDiff = (gSaveData.unk8 & 1u) ? 0 : 1;
            char pakName[16];
            if (req.kind == MENU_REQ_DEMO) {
                /* SceneChange_ToDemoPlay: DemoPlay_Create reads the DS table entry (zone, act, character, start
                 * point, frame limit) and its recorded key file */
                if (demo_start(req.demo, &s_demoInfo) != 0) {
                    printf("SRUSH core: demo %d not available\n", req.demo);
                    g_ps1MenusOps->shutdown();
                    startMenusInternal(true, MENU_EXIT_DEMO_END, 0, 3, 0, 0);
                    return;
                }
                req.character = s_demoInfo.character;
                req.mode = 3;
                stagePakForRequest(s_demoInfo.zone, s_demoInfo.act, pakName);
            } else {
                stagePakForRequest(req.zone, req.act, pakName);
            }
            uint32_t plba = 0, psz = 0;
            if (!sr_ftbNeed(pakName, &plba, &psz)) {
                /* never silently swap in another stage: say so and stay in the menus */
                printf("SRUSH core: %s is not on this disc\n", pakName);
                if (req.kind == MENU_REQ_DEMO) demo_stop();
                return;
            }
            /* Game_StartStoryStage: the boss act of a story zone starts with DemoScript_StartScript0 (DC main.c) */
            const bool script0 = req.kind == MENU_REQ_STAGE && req.mode == UI_MODE_STORY && req.act == 2 &&
                                 req.zone != 8 && sr_ftbFind("CUTSCENE.OVL", &plba, &psz);
            if (req.kind == MENU_REQ_STAGE && req.mode == UI_MODE_STORY)
                s_storyStageNew = g_ps1MenusOps->storyStageNew();
            g_ps1MenusOps->shutdown();
            s_inMenus = false;
            g_srMenusActive = 0;
            if (script0) {
                s_csReq = req;
                if (startCutsceneInternal(CS_SCRIPT, 0, req.zone, req.character, nullptr, CsAfter::Stage)) return;
            }
            if (!startStageInternal(pakName, req.character, req.mode, s_menuDiff, s_menuLang,
                                    req.kind == MENU_REQ_DEMO)) {
                /* Failed to load stage -> return cleanly to menus! */
                startMenusInternal(true, MENU_EXIT_QUIT, 0, 3, s_emeralds, 0);
            }
            return;
        }
        g_srCoreTick = tick + 1;
        const uint32_t dt = (uint16_t)(lines() - l0);
        g_srCoreSimLines = dt;
        if (dt > g_srCoreSimMax) g_srCoreSimMax = dt;
        return;
    }
#endif

#if SR_MODEL_BENCH
    if (s_inVs) {
        vsTick(padButtons, pad2Buttons);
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
#endif

    uint16_t keys = 0;
#if SR_TEST
    keys = scriptedKeys(tick);
#else
    keys = mapPs1Pad(padButtons);
#if SR_DEBUG_OVERLAY || SR_TEST
    if (s_dbgRingAt > 0 && s_player.gimmick) {
        s_player.tension = 0x12c0;
        keys |= DCP_KEY_Y;
    }
#endif
    if (keys != 0) s_userInputSeen = true;
#endif
    uint16_t pressed = (uint16_t)(keys & (uint16_t)~s_prevButtons);
    uint16_t released = (uint16_t)(s_prevButtons & (uint16_t)~keys);
    s_prevButtons = keys;

#if SR_MODEL_BENCH
    InputState in{};
    in.held = mapPs1ToInputState(padButtons);
    if (SR_TEST && !s_hasMenusDisc && !s_isBoss && !s_isExtraBoss && tick < 600) {
        if (keys & DCP_KEY_RIGHT) in.held |= IN_RIGHT;
        if (keys & DCP_KEY_A)     in.held |= IN_JUMP;
        if (keys & DCP_KEY_Y)     in.held |= IN_BOOST;
    }
    in.pressed = in.held & ~s_prevInButtons;
    in.released = s_prevInButtons & ~in.held;
    s_prevInButtons = in.held;
    const InputState realIn = in;
    if (s_inDemoMode && demo_active()) {
        /* DemoInput_Main: the recorded pad replaces this frame's gPad (the real pad only skips the demo) */
        DemoPad dp;
        demo_input_frame(&realIn, &dp);
        in = dp.in;
        keys = dp.held;
        pressed = dp.pressed;
        released = dp.released;
    }

    /* P14 Soak Phase 1: run 15 live frames of Z11 gameplay, then simulate Pause->Quit to ZoneMap! */
    if (s_soakMode && s_soakPhase == 1) {
        s_soakStepTick++;
        if (s_soakStepTick >= 15) {
            teardownStage();
            s_soakPhase = 2;
            s_soakStepTick = 0;
            startMenusInternal(true, MENU_EXIT_QUIT, 1000, 3, 0, 600);
            return;
        }
    }

    if (s_isExtraBoss) {
        if (s_exPauseOpen) {
            const int pr = ui_extra_pause_frame(&in);
            if (pr == 1) {
                boss_extra_resume();
                s_exPauseOpen = false;
            } else if (pr == 2) {
                if (s_hasMenusDisc) {
                    teardownStage();
                    startMenusInternal(true, MENU_EXIT_EXTRA_QUIT, 0, 3, gSaveData.unkF, 0);
                    return;
                }
                boss_extra_resume();
                s_exPauseOpen = false;
            }
        } else {
            boss_extra_run_frame(&in);
            {
                s32 sx = 0, sy = 0;
                boss_shake_offset(&sx, &sy);
                rumbleShake(sx, sy);
                const int32_t rings = boss_extra_rings(); /* one goes every second; a hit scatters more */
                if (rings < s_rmb.rings - 1) rumbleLarge(0xd0, 16);
                s_rmb.rings = rings;
            }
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
            /* Altitude Limit's rising rides: the player low in the picture (obj_paltitude.c is in ZONES.OVL, which a
             * boss act does not load) */
            camera_set_window_bias(!s_isBoss && obj_player_rising_ride(&s_player) ? -0x38 : 0);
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
        /* test builds only: their scripted run-right input would walk into the boss, so boss acts take no keys until
         * a real button. Elsewhere the keys always reach the player (an attract demo's recorded pad included, RV-50) */
        const bool mute = SR_TEST && s_isBoss && !s_userInputSeen;
        uint16_t pKeys = mute ? 0u : keys;
        uint16_t pPr = mute ? 0u : pressed;
        uint16_t pRl = mute ? 0u : released;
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
        if (s_isBoss) {
            boss_update(&s_player);
            ps1SprFx3dTick();
        }
        if (s_hasObj) camera_frame_end();
        rumbleStage(&s_player);
#if SR_DEBUG_OVERLAY || SR_TEST
        if (s_dbgAutoClear > 0 && s_dbgAutoClearArmed && !s_inDemoMode && s_hasUi && !ui_titlecard_active() && (int32_t)g_dcp_world.frame == s_dbgAutoClear) {
            s_dbgAutoClearArmed = false;
            if (s_isBoss) bossClearedHook(nullptr);
            else if (g_obj_hooks.stage_exit) g_obj_hooks.stage_exit(g_obj_hooks.ctx, OBJ_EXIT_CLEAR_DEMO);
        }
#endif
    } else {
        if (s_hasModel) pm1PlayerStep(&s_player, 1);
        if (ui_is_paused()) rumbleStop();
    }
#if SR_DEBUG_OVERLAY || SR_TEST
    if (s_dbgSpecialAt > 0 && !s_inDemoMode && s_hasUi && !ui_titlecard_active() && (int32_t)g_dcp_world.frame == s_dbgSpecialAt) {
        s_dbgSpecialAt = -1;
        s_ssPending = true;
        s_player.y -= (s_player.grav_rot != 0 ? -0x118 : 0x118) << 8;   /* where a ring would have been */
    }
#endif
#if SR_DEBUG_OVERLAY || SR_TEST
    if (s_dbgItem[0] > 0 && s_hasUi && !ui_titlecard_active() && (int32_t)g_dcp_world.frame >= s_dbgItem[1]) {
        printf("SRUSH debug: item %d\n", (int)s_dbgItem[0]);
        obj_give_item(&s_player, s_dbgItem[0]);
        s_dbgItem[0] = -1;
    }
    if (s_dbgAt[0] >= 0 && s_hasUi && !ui_titlecard_active()) {
        static uint32_t held;
        s_player.x = s_dbgAt[0] << 8;
        s_player.y = s_dbgAt[1] << 8;
        s_player.vel_y = 0;
        if (++held == 40) objects_respawn_view(); /* the camera is there */
        if (held == 60) s_dbgAt[0] = -1;
    }
    if (s_dbgRingAt > 0 && s_hasUi && !ui_titlecard_active() && (int32_t)g_dcp_world.frame >= s_dbgRingAt) {
        if (!s_player.gimmick && !s_ssPending && g_dcp_world.frame < (uint32_t)s_dbgRingAt + 240u) { /* held there until it takes him */
            const rlvl_object_t *o = reinterpret_cast<const rlvl_object_t *>(reinterpret_cast<const uint8_t *>(s_hdr) +
                                                                             s_hdr->sec[RLVL_SEC_OBJECTS].offset);
            for (uint32_t i = 0; i < s_hdr->num_objects; i++)
                if (o[i].type == 0x9e) {
                    s_player.x = ((int32_t)o[i].x - 4) << 8;
                    s_player.y = (int32_t)o[i].y << 8;
                    s_player.vel_y = 0;
                    s_player.rings = 34;
                    if (g_dcp_world.frame == (uint32_t)s_dbgRingAt + 60u) objects_respawn_view(); /* the camera is there */
                    break;
                }
        }
        if (s_ssPending) s_dbgRingAt = -1;
    }
#endif
    if (s_ssPending) {
        if (!s_inDemoMode && !s_isBoss && s_hasObj && s_hasMenusDisc && g_dcp_world.zone < 7) {
            enterSpecialFromStage();
            return;
        }
        s_ssPending = false;
    }
    if (s_screenFlash > 0) s_screenFlash--;
    if (s_hasUi) {
        ui_post_update(&s_player);
        if (s_hasMenusDisc && s_inDemoMode && demo_active()) {
            /* DemoPlay_Main: fade-in, skip on A/B/START/X/Y (the real pad), the table's frame limit */
            const int dk = demo_play_frame(&realIn);
            if (dk != DEMO_RUNNING) {
                teardownStage();
                startMenusInternal(true, dk == DEMO_EXIT_TITLE ? MENU_EXIT_DEMO_END : MENU_EXIT_DEMO_TIMEOUT, 0, 3, 0,
                                   0);
                return;
            }
        }
        if (s_hasMenusDisc && ui_state() == UI_EXIT) {
            const int ek = ui_exit_kind();
            if (ek == UI_EXIT_RESTART) {
                restartStage();
                return;
            } else {
                MenuExit how = MENU_EXIT_QUIT;
                if (ek == UI_EXIT_NEXT_ACT) how = MENU_EXIT_CLEARED;
                else if (ek == UI_EXIT_GAME_OVER) how = MENU_EXIT_GAME_OVER;
                else if (ek == UI_EXIT_TRY_AGAIN) how = MENU_EXIT_TRY_AGAIN;
                const uint32_t sc = g_ui_game.total ? g_ui_game.total : g_ui_game.score;
                const int lv = g_dcp_world.lives;
                const uint32_t tm = g_dcp_world.frame;
                /* Stage_OnBossCleared: a story boss of zones 0..6 runs DemoScript_StartAfterBoss (script 1). The DC
                 * runs it over the loaded stage before the results; the PS1 has no room for both, so it runs once
                 * the results end, the stage gone (plan D15-9): same script, same save, the results first */
                uint32_t csl = 0, css = 0;
                const bool afterBoss = how == MENU_EXIT_CLEARED && s_isBoss && s_menuMode == UI_MODE_STORY &&
                                       s_lastReq.zone != 7 && sr_ftbFind("CUTSCENE.OVL", &csl, &css);
#if SR_DEBUG_OVERLAY || SR_TEST
                printf("SRUSH core: stage exit %d -> %d boss %d mode %d zone %d after-boss %d\n", ek, (int)how,
                       (int)s_isBoss, s_menuMode, s_lastReq.zone, (int)afterBoss);
#endif
                teardownStage();
                if (afterBoss) {
                    s_csReq = s_lastReq;
                    s_csScore = sc;
                    s_csLives = lv;
                    s_csTime = tm;
                    if (startCutsceneInternal(CS_SCRIPT, 1, s_lastReq.zone, s_lastReq.character, nullptr,
                                              CsAfter::MenusCleared))
                        return;
                }
                startMenusInternal(true, how, sc, lv, s_emeralds, tm);
#if SR_DEBUG_OVERLAY || SR_TEST
                printf("SRUSH core: emeralds %02x, in the save %02x, lives %d\n", (unsigned)s_emeralds, (unsigned)gSaveData.unkF, lv);
#endif
                return;
            }
        }
    }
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
#if SR_MODEL_BENCH && (SR_DEBUG_OVERLAY || SR_PERF)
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

bool coreDrawsFirst() {
#if SR_MODEL_BENCH
    return s_inVs;
#else
    return false;
#endif
}

unsigned coreSceneKind() {
#if SR_MODEL_BENCH
    if (coreIsBoss30Hz()) return s_inVs ? 3u : 2u;
    return s_inMenus ? 4u : s_inCutscene ? 5u : s_inSpecial ? 6u : (s_isBoss || !s_hasStage) ? 0u : 1u;
#else
    return 0;
#endif
}

bool coreIsBoss30Hz() {
#if SR_MODEL_BENCH
    return !s_inMenus && (s_inVs || s_isExtraBoss || (s_isBoss && s_bossStarted));
#else
    return false;
#endif
}

/* DC draw_player_model: the results model, else the title-card close-up, replace the player's own draw; both sit in
 * bucket 13, between the card / tally background (16) and their sprites (10) (ps1UiDraw). */
static void drawPlayerModel(bool boss) {
    if (s_hasUi) {
        s32 pos[3], scale = 0, jnt = 0, vis = 0, frame = 0;
        u16 ry = 0;
        if (ui_results_model(pos, &scale, &ry, &jnt, &vis, &frame)) {
            pm1PlayerDrawResults(pos, scale, ry, jnt, vis, frame, 13);
            return;
        }
        s32 tsp = 0, eye[3], at[3], ax = 0, ay = 0;
        int zoom = 0;
        if (ui_titlecard_player_draw(&tsp, eye, at, &ax, &ay, &zoom)) {
            pm1PlayerDrawTitleCard(&s_player, eye, at, ax, ay, zoom, ui_titlecard_light_scale(), 13);
            return;
        }
    }
    if (boss) pm1PlayerDrawBoss(&s_player);
    else pm1PlayerDraw(&s_player, s_camX, s_camY);
}

bool coreDraw() {
    if (!s_ready) return false;
#if SR_MODEL_BENCH
    if (s_inMenus && g_ps1MenusOps) {
        g_ps1MenusOps->draw();
        return true;
    }
    if (s_inCutscene && g_ps1CutsceneOps) {
        g_ps1CutsceneOps->draw();
        return true;
    }
    if (s_inSpecial && g_ps1SpecialOps) {
        g_ps1SpecialOps->draw();
        return true;
    }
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
        if (s_hasModel) drawPlayerModel(true);
        uint16_t t3 = lines();
        bossPs1DrawAll();
        bossPs1DrawScreenFx();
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
    if (s_inVs) {
        vsPs1Draw(s_stage, g_srFbY);
        return true;
    }
#endif
    if (!s_hasStage) return false;
    /* behind the title card nothing of the act is seen: with it the list was full in Huge Crisis 2 (REG-174) */
    const bool hidden = g_srStageHidden = s_hasUi && ui_titlecard_covers();
#if SR_DEBUG_OVERLAY || SR_PERF
    uint16_t t0 = lines();
    stageDraw(s_stage, s_camX, s_camY, g_srCoreTick);
    uint16_t t1 = lines();
    g_srDrawSplit[0] = (uint16_t)(t1 - t0);
#if SR_MODEL_BENCH
    if (s_hasObj && !hidden) ps1ObjectsDraw(s_camX, s_camY);
    uint16_t t2 = lines();
    g_srDrawSplit[1] = (uint16_t)(t2 - t1);
    if (s_hasModel) {
        drawPlayerModel(false);
        uint16_t t3 = lines();
        g_srDrawSplit[2] = (uint16_t)(t3 - t2);
        if (!hidden) pm1DrawObjectModels(&s_player, s_camX, s_camY);
        uint16_t t4 = lines();
        g_srDrawSplit[3] = (uint16_t)(t4 - t3);
    }
    uint16_t t5 = lines();
    if (s_hasUi) ps1UiDraw(s_screenFlash);
    pm1PlayerImages(1000u); /* (the loading picture and the debug overlay come later) */
    g_srDrawSplit[4] = (uint16_t)(lines() - t5);
#endif
#else
    stageDraw(s_stage, s_camX, s_camY, g_srCoreTick);
#if SR_MODEL_BENCH
    if (s_hasObj && !hidden) ps1ObjectsDraw(s_camX, s_camY);
    if (s_hasModel) {
        drawPlayerModel(false);
        if (!hidden) pm1DrawObjectModels(&s_player, s_camX, s_camY);
    }
    if (s_hasUi) ps1UiDraw(s_screenFlash);
    pm1PlayerImages(1000u); /* (the loading picture and the debug overlay come later) */
#endif
#endif
    return true;
}

void corePrintHud(psyqo::GPU &, psyqo::FontBase &) {}

#if SR_DEBUG_OVERLAY || SR_TEST
void coreDebugCrc() {
    if (s_dbgCrc && s_ready && s_hasStage && !s_inMenus && g_srCoreTick % (uint32_t)s_dbgCrc == 0)
        printf("SRUSH crc %u %08x\n", (unsigned)g_srCoreTick, (unsigned)chainCrcDraw());
}
#endif

}  // namespace sr
