/* P17 Battle Play on the PlayStation: DC main.c run_vs_stage's frame, one tick at a time (see vs_ps1.hh). */
#include "game/vs_ps1.hh"
#include "srbuild.h"

#include <stdlib.h>
#include <string.h>
#include <psyqo/xprintf.h>

#include "gpu_chain.hh"
#include "platform/arena.hh"
#include "platform/cdread.hh"
#include "platform/perf.hh"
#include "prof.hh"
#include "render/pm1.hh"
#include "render/ps1_spr.hh"

extern "C" {
#include "camera/camera.h"
#include "objects/objects.h"
#include "objects/obj_internal.h"
#include "sound/sound.h"
#include "ui/ui.h"
#include "ui/ui_internal.h"
#include "vs/vs.h"
#include "vs/vs_cpu.h"
#include "zonefx/zonefx.h"
extern s32 g_cam_x_px, g_cam_y_px;
void ui_set_dry(int on);
void sr_heapSpillExtra(int i, void *base, void *end);
uint32_t sr_heapSpillExtraRoom(void);
extern char __sru_zo_zone45[], __sru_zo_zone67[], __sru_zo_end[];
}

namespace sr {
extern uint32_t g_srBlockMisses;

namespace {

MenuRequest s_req;
DcPlayer s_p2;
DcPlayer *s_p[2];
void *s_cam[2], *s_zfx[2], *s_hud[2];
constexpr uint32_t kTagBytes = 28; /* "VTAG" + the letters C P U, 1 bit a pixel, behind every packed line */
int s_cur, s_hudCur;          /* whose camera and zone effects, and whose HUD, the modules hold */
uint8_t *s_route[2];
uint32_t s_routeSize[2];
/* view 1's tables, beside the stage's work arrays: the block the two share with the boss renderer has the room in a race,
 * the arenas do not (REG-136: Altitude Limit 1 then had none for the rival's path) */
__attribute__((section(".bss.stagework"), aligned(4))) uint32_t s_otMem[kViewOtWords];
bool s_go, s_paused, s_pauseFresh, s_restart, s_uiPending;
int s_pausePad;
InputState s_in[2];           /* the frame's pads, for the pause menu (stepped with the UI) */
int s_pan[2];                 /* the 112 lines each view shows: the first one, from the camera's top (-24..104) */
uint32_t s_ticks;

/* where a picture's time and list words go (debug builds): sums since the last log line, and the worst picture */
#if SR_DEBUG_OVERLAY || SR_TEST
enum { kSecTick, kSecStage, kSecObj, kSecPlayer, kSecModel, kSecHud, kSecOver, kSecUi, kSecCpu, kSecCam, kSecPl, kSecAnim, kSecUpd, kSecEnd, kSecFrm, kSecUpdCam, kSecLast, kSecVsEnd, kSecs };
uint32_t s_secL[kSecs], s_secW[kSecs], s_pics, s_worstDraw, s_worstTick;
static uint32_t s_draws, s_repeats;
uint16_t s_l0;
uint32_t s_w0;
inline void secStart() { s_l0 = lines(); s_w0 = g_srChainWords; }
inline void sec(int k) {
    const uint16_t l = lines();
    s_secL[k] += (uint16_t)(l - s_l0);
    if ((uint16_t)(l - s_l0) > 260) printf("SRUSH vs: %u lines in section %d, tick %u\n", (unsigned)(uint16_t)(l - s_l0), k, (unsigned)s_ticks);
    s_secW[k] += g_srChainWords - s_w0;
    s_l0 = l;
    s_w0 = g_srChainWords;
}
#else
enum { kSecTick, kSecStage, kSecObj, kSecPlayer, kSecModel, kSecHud, kSecOver, kSecUi, kSecCpu, kSecCam, kSecPl, kSecAnim, kSecUpd, kSecEnd, kSecFrm, kSecUpdCam, kSecLast, kSecVsEnd };
inline void secStart() {}
inline void sec(int) {}
#endif

/* DC vs_load / vs_save (the HUD's part: hudFrame). Every vs_load there follows the vs_save of what changed, so here the contexts move only when
 * the other player's are wanted. */
void take(int i) {
    if (i == s_cur) return;
    camera_ctx_save(s_cam[s_cur]);
    zonefx_view_save(s_zfx[s_cur]);
    s_cur = i;
    camera_ctx_load(s_cam[i]);
    zonefx_view_load(s_zfx[i]);
    zonefx_set_view_only(i == 1);
}

/* the HUD's state: the drawing and the tension gauge's hook alone touch it */
void takeHud(int i) {
    if (i == s_hudCur) return;
    hud_ctx_save(s_hud[s_hudCur]);
    s_hudCur = i;
    hud_ctx_load(s_hud[i]);
}
void (*s_tensionHud)(void *, DcPlayer *, s32);
void tensionHud(void *ctx, DcPlayer *p, s32 v) {
    takeHud(p == s_p[1]);
    s_tensionHud(ctx, p, v);
}

/* vs.c: an object's ScreenShake_Start on player i's camera (the loaded context is kept) */
void camShake(int i, s32 s) {
    const int l = s_cur;
    if (i == l) { camera_shake(s); return; }
    camera_ctx_save(s_cam[l]);
    camera_ctx_load(s_cam[i]);
    camera_shake(s);
    camera_ctx_save(s_cam[i]);
    camera_ctx_load(s_cam[l]);
}

/* player 2's own water level into its camera (DC vs_sync_water) */
void syncWater() {
    u16 wl;
    u32 wf;
    if (!objects_player_water(1, &wl, &wf)) return;
    take(1);
    for (int k = 0; k < 2; k++) {
        g_obj_camera[k].water = wl;
        g_obj_camera[k].flags = (g_obj_camera[k].flags & ~0x3000000u) | wf;
    }
}

uint8_t *arenaAny(uint32_t bytes) {
    for (const ArenaKind k : {kArPool, kArPack}) {
        if (g_arena[k].room() < bytes + 64u) continue;
        if (uint8_t *p = g_arena[k].alloc(bytes, 64)) return p;
    }
    return nullptr;
}

void loadRoute(int who, int chara) {
    char name[16] = "Z11_0.RTP";
    name[1] = (char)('1' + s_req.zone);
    name[2] = (char)('1' + s_req.act);
    name[4] = (char)('0' + chara);
    uint32_t lba = 0, sz = 0;
    s_route[who] = nullptr;
    s_routeSize[who] = 0;
    if (!sr_ftbNeed(name, &lba, &sz) || !sz) { printf("SRUSH vs: %s missing\n", name); return; }
    uint8_t *p = arenaAny((sz + 2047u) & ~2047u);
    if (!p || !sr_cdReadBlocking(lba, (sz + 2047u) >> 11, p)) { printf("SRUSH vs: no room for %s\n", name); return; }
    for (const ArenaKind k : {kArPool, kArPack}) /* the last sector's rest */
        if (g_arena[k].mark() == p + ((sz + 2047u) & ~2047u)) g_arena[k].release(p + ((sz + 3u) & ~3u));
    s_route[who] = p;
    s_routeSize[who] = sz;
}

/* the UI modules advance where they draw (DC: once a frame), and here two ticks share a picture: the UI of a tick that
 * is not drawn runs when the next one starts */
void hudFrame(int i) {
    const DcPlayer *p = s_p[i], *o = s_p[1 - i];
    takeHud(i);
    ui_vs_hud_draw(p, g_dcp_world.frame, 0, kVsViewH * 2, p->x > o->x ? 1 : 2);
}
bool pauseFrame() {
    if (!s_paused) return false;
    if (!s_pauseFresh) {
        const int r = ui_vs_pause_frame(&s_in[s_pausePad]);
        if (r == 1) s_paused = false;
        else if (r == 2) { s_restart = true; vs_request_exit(VS_EXIT_QUIT); }
        else if (r == 3) vs_request_exit(VS_EXIT_QUIT);
    }
    s_pauseFresh = false;
    return s_paused;
}
void uiSkip() {
    ui_set_dry(1);
    if (s_go)
        for (int i = 0; i < 2; i++) hudFrame(i);
    ui_vs_titlecard_draw();
    if (pauseFrame()) ui_vs_pause_draw();
    ui_set_dry(0);
    s_uiPending = false;
}

}  // namespace

bool vsPs1Load(const MenuRequest &r) {
    s_req = r;
    if (r.cpu) loadRoute(1, r.character2);
    /* tests: player 1 a CPU too, on its line where that leaves the heap its room */
    if (r.cpu == 2 && g_arena[kArPack].room() + g_arena[kArPool].room() > 96u * 1024u) loadRoute(0, r.character);
    /* two views with both characters near each other need more list words than one picture: the built-in pair is one
     * arena, which the GPU empties beside the ticks (demo.cpp, coreDrawsFirst) */
    chainEnableBigSingle();
    printf("SRUSH vs: free Pack %u Pool %u Overlay %u\n", (unsigned)g_arena[kArPack].room(), (unsigned)g_arena[kArPool].room(), (unsigned)g_arena[kArOverlay].room());
    return true;
}

void vsPs1HeapRoom() {
    /* the object code of zones this race is not in (overlay.ld; the acts' OBJS and DECO types were checked: only
     * zones 4, 5 and 7 reach the first block, only 5, 6 and 7 the second) */
    const int z = s_req.zone + 1;
    if (z <= 3 || z == 6) sr_heapSpillExtra(0, __sru_zo_zone45, __sru_zo_zone67);
    if (z <= 3) sr_heapSpillExtra(1, __sru_zo_zone67, __sru_zo_end);
}

bool vsPs1UiOk() {
    for (const int r : {UI_RES_MOJI, UI_RES_STDM, UI_RES_STDM_LANG, UI_RES_PAUSE, UI_RES_PAUSE_FRAME})
        if (!g_ui_res[r].n_images) { printf("SRUSH vs: UI sheet %d missing\n", r); return false; }
    return true;
}

void vsPs1Start(DcPlayer *p1, const uint8_t *level) {
    s_p[0] = p1;
    s_p[1] = &s_p2;
    s_cur = s_hudCur = 0;
    s_go = s_paused = s_pauseFresh = s_restart = s_uiPending = false;
    s_pausePad = 0;
    s_ticks = 0;
    g_srBlockMisses = 0;
    g_srChainOverflows = 0;
    for (int i = 0; i < 2; i++) {
        s_cam[i] = malloc(camera_ctx_size());
        s_zfx[i] = malloc(zonefx_view_size());
        s_hud[i] = malloc(hud_ctx_size());
        s_pan[i] = 40;
    }
    g_dcp_world.flags |= 0x20; /* (ui_stage_start clears gGameState.unk18) */
    g_dcp_world.mode = 1;
    memset(&s_p2, 0, sizeof(s_p2));
    {
        /* player 2 has no model yet: its first animation must not reach player 1's */
        const DcpHooks h = g_dcp_hooks;
        g_dcp_hooks.anim = nullptr;
        g_dcp_hooks.anim_speed = nullptr;
        g_dcp_hooks.model_speed = nullptr;
        dcp_player_create(&s_p2, (u8)s_req.character2, 0, p1->x >> 8, p1->y >> 8);
        g_dcp_hooks.anim = h.anim;
        g_dcp_hooks.anim_speed = h.anim_speed;
        g_dcp_hooks.model_speed = h.model_speed;
    }
    p1->rings = s_p2.rings = 1; /* Player_Respawn / Player_Create, VS: unk3AE = 1 */
    pm1PlayerAttachSecond(&s_p2);
    /* No second sound bank (the DC loads player 2's SDAT beside player 1's): Sonic's and Blaze's stage SDATs hold the
     * same samples but one looped one in zone 1, and the sequences differ in a few envelope bytes (ledger RV-64) */
    objects_add_player(&s_p2);
    objects_set_view_count(6);
    objects_set_spawn_views(~0u);
    objects_respawn_view();
    hud_ctx_save(s_hud[0]);
    hud_ctx_save(s_hud[1]);
    camera_set_rival(&s_p2);
    camera_ctx_save(s_cam[0]);
    zonefx_view_save(s_zfx[0]);
    camera_create(level, &s_p2, g_dcp_world.zone, g_dcp_world.act);
    camera_set_rival(p1);
    camera_ctx_save(s_cam[1]);
    zonefx_view_save(s_zfx[1]);
    camera_ctx_load(s_cam[0]);
    zonefx_view_load(s_zfx[0]);
    zonefx_set_view_only(0);
    ui_vs_hud_reset();
    s_tensionHud = g_dcp_hooks.tension_hud;
    if (s_tensionHud) g_dcp_hooks.tension_hud = tensionHud;
    vs_begin(p1, &s_p2);
    vs_set_camera_shake_fn(camShake);
    if (s_req.cpu) {
        const u32 seed = 0x5eed1u + g_srVsRaces * 7919u + (u32)(s_req.zone * 16 + s_req.act) * 131u;
        const int line = vs_cpu_begin(1, s_route[1], s_routeSize[1], seed, VSC_NORMAL);
        if (s_req.cpu == 2 && vs_cpu_begin(0, s_route[0], s_routeSize[0], seed * 31u + 7u, VSC_NORMAL) != 0)
            printf("SRUSH vs: P1 by sight\n");
        printf("SRUSH vs: CPU %s, seed %u\n", line == 0 ? "on its line" : "drives by sight", (unsigned)seed);
    }
    g_srVsRaces++;
    chainViewsMemory(s_otMem);
    printf("SRUSH vs: race z%d%d P1 %s P2 %s cpu %d\n", s_req.zone + 1, s_req.act + 1,
           s_req.character ? "Blaze" : "Sonic", s_req.character2 ? "Blaze" : "Sonic", s_req.cpu);
}

int vsPs1Tick(const InputState in[2], const uint16_t held[2], const uint16_t pressed[2], const uint16_t released[2]) {
    secStart();
#if SR_DEBUG_OVERLAY || SR_TEST
    const uint16_t lt = s_l0;
#endif
    if (s_uiPending) uiSkip();
    sec(kSecUi);
    if (vs_info()->exit != VS_EXIT_NONE) return s_restart ? VS_PS1_RESTART : VS_PS1_OVER;
    s_in[0] = in[0];
    s_in[1] = in[1];
    if (s_req.cpu) memset(&s_in[1], 0, sizeof(s_in[1])); /* Vs CPU: no controller for player 2 */
    if (s_go && !s_paused && ((s_in[0].pressed | s_in[1].pressed) & IN_START)) {
        s_paused = true;
        s_pausePad = (s_in[0].pressed & IN_START) ? 0 : 1;
        ui_vs_pause_open();
        s_pauseFresh = true;
    }
    if (!s_go && ui_titlecard_started()) { /* StageTitleCard "GO!": the race clock runs */
        s_go = true;
        g_dcp_world.flags |= 1;
        s_p[0]->pf &= ~0x600000u;
        s_p[1]->pf &= ~0x600000u;
    }
    const bool run = !s_paused && s_go;
    u16 h[2] = {0, 0}, pr[2] = {0, 0}, rl[2] = {0, 0};
    if (run) {
        for (int i = 0; i < 2; i++) { h[i] = held[i]; pr[i] = pressed[i]; rl[i] = released[i]; }
        if (s_req.cpu) vs_cpu_pad(1, s_p[1], s_p[0], &h[1], &pr[1], &rl[1]);
        if (s_req.cpu == 2) vs_cpu_pad(0, s_p[0], s_p[1], &h[0], &pr[0], &rl[0]);
    }
    sec(kSecCpu);
    if (!s_paused) {
        for (int k = 0; k < 2; k++) { /* the camera that is loaded first: they do not read each other */
            s32 vx, vy, px2, py2;
            const int i = k ? 1 - s_cur : s_cur, b = i * 3;
            take(i);
            sec(kSecCam);
            camera_update();
            sec(kSecUpdCam);
            camera_get_view(&vx, &vy);
            camera_get_partner_view(&px2, &py2);
            objects_set_view(b, camera_layer(0)->x, camera_layer(0)->y);
            objects_set_view(b + 1, px2, py2);
            objects_set_view(b + 2, vx, vy); /* as single player: the picture is 320 wide here, not the DC's 640 */
        }
        take(0);
        sec(kSecCam);
        /* one view a tick, the players in turn (a view and its player's window nearly coincide: 3 ticks apart) */
        static const uint8_t kScan[6] = {1u << 0, 1u << 3, 1u << 1, 1u << 5, 1u << 2, 1u << 4};
        objects_set_spawn_views(s_ticks == 0 ? ~0u : kScan[s_ticks % 6]);
        objects_frame_begin();
        const u32 clock0 = g_dcp_world.frame; /* dcp_player_frame ticks it: Stage_Main does, once */
        for (int i = 0; i < 2; i++) {
            take(i);
            sec(kSecCam);
            vs_player_begin(i);
            vs_filter_input(i, &h[i], &pr[i], &rl[i]);
            sec(kSecPl);
            if (run) dcp_player_frame(s_p[i], h[i], pr[i], rl[i]);
            sec(kSecFrm);
            camera_player_last(s_p[i]);
            sec(kSecLast);
            vs_player_end(i);
            sec(kSecVsEnd);
            g_dcp_world.frame = clock0;
        }
        sec(kSecPl);
        pm1PlayerStep(s_p[0], !run);
        pm1PlayerStep(s_p[1], !run);
        sec(kSecAnim);
        take(0);
        if (run) {
            objects_update(s_p[0]);
            vs_after_players();
#if SR_DEBUG_OVERLAY || SR_TEST
            /* SRDEBUG vsitem=N: player 1 opens the four battle items in turn, one every N ticks */
            if (g_srVsItem && s_ticks % g_srVsItem == 0 && g_obj_hooks.item)
                g_obj_hooks.item(g_obj_hooks.ctx, s_p[0], OBJ_ITEM_VS_SLOW + (int)(s_ticks / g_srVsItem) % 4);
#endif
        }
        sec(kSecUpd);
        syncWater();
        if (g_dcp_world.flags & 1) g_dcp_world.frame++; /* Stage_Main */
        for (int k = 0; k < 2; k++) { /* the camera the water left loaded first: each only steps its own shake */
            const int i = k ? 1 - s_cur : s_cur;
            take(i);
            camera_frame_end();
            /* the part of the 240 lines single player shows (24 more than the camera's 192 above and below) that this
             * view shows: the player a little above its middle */
            s32 vx, vy; /* (g_cam_y_px is the last drawn view's) */
            camera_get_view(&vx, &vy);
            int want = ((s_p[i]->y - vy) >> 8) - 60;
            want = want < -24 ? -24 : want > 216 - kVsViewH ? 216 - kVsViewH : want;
            const int d = want - s_pan[i];
            s_pan[i] += d > 6 ? 6 : d < -6 ? -6 : d;
        }
        vs_frame_end();
    }
    s_uiPending = true;
    s_ticks++;
    sec(kSecEnd);
#if SR_DEBUG_OVERLAY || SR_TEST
    s_secL[kSecTick] += (uint16_t)(s_l0 - lt);
    if ((uint16_t)(s_l0 - lt) > s_worstTick) s_worstTick = (uint16_t)(s_l0 - lt);
#endif
#if SR_DEBUG_OVERLAY || SR_TEST
    if (g_srVsProf == 1 && s_ticks == 600) profStart();
    if (g_srVsProf == 1 && s_ticks == 1800) profStop();
    if (g_srVsLog && s_ticks % g_srVsLog == 0 && s_ticks % 600)
        printf("SRUSH vs %u: clock %u p1 %d,%d r%d p2 %d,%d r%d rnd %08x\n", (unsigned)s_ticks, (unsigned)g_dcp_world.frame,
               (int)(s_p[0]->x >> 8), (int)(s_p[0]->y >> 8), (int)s_p[0]->rings, (int)(s_p[1]->x >> 8),
               (int)(s_p[1]->y >> 8), (int)s_p[1]->rings, (unsigned)g_dcp_world.rand_seed);
    if (s_ticks % 600 == 0)
        printf("SRUSH vs %u: clock %u p1 %d,%d r%d p2 %d,%d r%d rnd %08x words %u over %u miss %u room %u/%u/%u/%u\n", (unsigned)s_ticks,
               (unsigned)g_dcp_world.frame, (int)(s_p[0]->x >> 8), (int)(s_p[0]->y >> 8), (int)s_p[0]->rings,
               (int)(s_p[1]->x >> 8), (int)(s_p[1]->y >> 8), (int)s_p[1]->rings, (unsigned)g_dcp_world.rand_seed, (unsigned)g_srChainLastWords,
               (unsigned)g_srChainOverflows, (unsigned)g_srBlockMisses,
               (unsigned)g_arena[kArPack].room(), (unsigned)g_arena[kArPool].room(), (unsigned)g_arena[kArOverlay].room(),
               (unsigned)sr_heapSpillExtraRoom());
    if (s_ticks % 600 == 0 && s_pics) {
        const uint32_t n = s_pics;
#define SEC(k) (unsigned)(s_secL[k] / n), (unsigned)(s_secW[k] / n)
        printf("SRUSH vsperf: %u pics, lines/words a picture: ticks %u stage %u/%u obj %u/%u players %u/%u models %u/%u hud %u/%u over %u/%u; worst tick %u draw %u; models %u repeats %u\n",
               (unsigned)n, (unsigned)(s_secL[kSecTick] / n), SEC(kSecStage), SEC(kSecObj), SEC(kSecPlayer),
               SEC(kSecModel), SEC(kSecHud), SEC(kSecOver), (unsigned)s_worstTick, (unsigned)s_worstDraw, (unsigned)s_draws,
               (unsigned)s_repeats);
#undef SEC
        printf("SRUSH vstick: ui %u cpu %u cam %u players %u anim %u objects %u end %u frame %u camupd %u last %u vsend %u\n", (unsigned)(s_secL[kSecUi] / n),
               (unsigned)(s_secL[kSecCpu] / n), (unsigned)(s_secL[kSecCam] / n), (unsigned)(s_secL[kSecPl] / n),
               (unsigned)(s_secL[kSecAnim] / n), (unsigned)(s_secL[kSecUpd] / n), (unsigned)(s_secL[kSecEnd] / n),
               (unsigned)(s_secL[kSecFrm] / n), (unsigned)(s_secL[kSecUpdCam] / n), (unsigned)(s_secL[kSecLast] / n),
               (unsigned)(s_secL[kSecVsEnd] / n));
        memset(s_secL, 0, sizeof(s_secL));
        memset(s_secW, 0, sizeof(s_secW));
        s_pics = s_worstDraw = s_worstTick = s_draws = s_repeats = 0;
    }
#endif
    return VS_PS1_RUN;
}

static struct { Pm1Drawn d; int camX, camY; } s_drawn[2]; /* the players' packets in view 0 */
static void drawPlayer(int view, int who, int camX, int camY) {
    const DcPlayer *p = s_p[who];
    if (view == 0) s_drawn[who].d = {};
    const int sx = (int)(p->x >> 8) - camX, sy = (int)(p->y >> 8) - camY;
    if (sx < -96 || sx > 416 || sy < -96 || sy > kVsViewH + 96) return; /* the rival is elsewhere */
    if (view == 1 && pm1PlayerRepeat(s_drawn[who].d, s_drawn[who].camX - camX, s_drawn[who].camY - camY)) {
#if SR_DEBUG_OVERLAY || SR_TEST
        s_repeats++;
#endif
        return;
    }
    pm1PlayerDraw(p, camX, camY);
    if (view == 0) s_drawn[who] = {pm1PlayerLast(), camX, camY};
#if SR_DEBUG_OVERLAY || SR_TEST
    s_draws++;
#endif
}

static uint32_t s_afterView0, s_restWords = 5000u;
void vsPs1Draw(const StagePack &stage, int fbY) {
    secStart();
#if SR_DEBUG_OVERLAY || SR_TEST
    const uint16_t ld = s_l0;
#endif
    const int right = (int)g_dcp_world.map_right, bottom = (int)g_dcp_world.death_y;
    for (int i = 0; i < 2; i++) {
        take(i);
        chainViewBegin(i);
        g_srViewH = kVsViewH;
        camera_apply();
        int camX = g_cam_x_px - 32, camY = g_cam_y_px + s_pan[i];
        camX = camX < 0 ? 0 : camX > right - 320 ? right - 320 : camX;
        camY = camY < 0 ? 0 : camY > bottom - kVsViewH ? bottom - kVsViewH : camY;
        g_srViewRow = s_pan[i];
        stageDraw(stage, camX, camY, s_ticks, i != 0);
        sec(kSecStage);
        ps1ObjectsDraw(camX, camY, i);
        sec(kSecObj);
        drawPlayer(i, 0, camX, camY);
        drawPlayer(i, 1, camX, camY);
        sec(kSecPlayer);
        pm1DrawObjectModels(s_p[0], camX, camY, s_p[1], i == 0);
        sec(kSecModel);
        if (s_go) { /* hidden under the title card */
            hudFrame(i);
            ps1UiEmit(0);
        }
        if (const int fl = vs_fade_level(i)) ps1SprMasterBright(2, (int16_t)-fl);
        /* view 0's images leave the room that all after them took in the last picture (the overlay: 1,200 words) */
        pm1PlayerImages(i ? 1200u : s_restWords + (s_restWords >> 3) + 256u);
        if (i == 0) s_afterView0 = chainUsed();
        chainViewEnd(fbY + (i ? kVsView1Y : 0), kVsViewH);
        sec(kSecHud);
    }
    take(0);
    g_srViewH = 240;
    g_srViewRow = -24;
    chainViewBegin(2);
    /* the bar between the views: player colours, 1P left and 2P right (DC 0xb050e0 Blaze, 0x2060ff Sonic) */
    auto bar = [](int x, int w, uint32_t bgr, int z) { ps1SprTileFlat(z, x, kVsViewH, w, kVsView1Y - kVsViewH, bgr, false); };
    auto bar2 = [](int x, int y, int w) { ps1SprTileFlat(20, x, y, w, 1, 0xffffffu, false); };
    bar(0, 320, 0x281810u, 22);
    bar(0, 4, s_p[0]->chara ? 0xe050b0u : 0xff6020u, 21);
    bar(316, 4, s_p[1]->chara ? 0xe050b0u : 0xff6020u, 21);
    if (s_req.cpu == 1 && s_route[1] && !memcmp(s_route[1] + s_routeSize[1] - kTagBytes, "VTAG", 4)) {
        /* player 2 is the CPU: "CPU" by its colour (DC: x 624 - 48, y 232 of 640x480) */
        const uint8_t *g = s_route[1] + s_routeSize[1] - 24;
        for (int k = 0; k < 24; k++)
            for (int x = 0, w; x < 8; x += w) {
                for (w = 1; x + w < 8 && !((g[k] >> (7 - x) ^ g[k] >> (7 - x - w)) & 1); w++) {}
                if (g[k] & (0x80 >> x)) bar2(288 + (k >> 3) * 8 + x, 116 + (k & 7), w);
            }
    }
    if (ui_vs_titlecard_draw()) ps1UiEmit(0, true);
    if (pauseFrame()) {
        ui_vs_pause_draw();
        ps1UiEmit(0);
        ps1SprTileFlat(18, 0, 0, 320, 240, 0x000000u, true);
    }
    chainViewEnd(fbY, 240);
    s_restWords = chainUsed() - s_afterView0;
    chainViewsLink();
    s_uiPending = false;
    sec(kSecOver);
#if SR_DEBUG_OVERLAY || SR_TEST
    s_pics++;
    if ((uint16_t)(s_l0 - ld) > s_worstDraw) s_worstDraw = (uint16_t)(s_l0 - ld);
#endif
}

void vsPs1End(VsRaceResult *out) {
    const VsInfo *v = vs_info();
    memset(out, 0, sizeof(*out));
    out->winner = v->winner < 0 ? 2 : v->winner;
    for (int i = 0; i < 2; i++) {
        out->time[i] = v->finished[i] ? v->time[i] : g_dcp_world.frame;
        out->rings[i] = s_p[i]->rings;
        out->finished[i] = v->finished[i];
    }
    printf("SRUSH vs: over, winner %d, times %u / %u, overflows %u, block misses %u\n", out->winner,
           (unsigned)out->time[0], (unsigned)out->time[1], (unsigned)g_srChainOverflows, (unsigned)g_srBlockMisses);
    take(0);
    g_dcp_hooks.tension_hud = s_tensionHud;
    vs_end();
    if (s_req.cpu) {
        const VsCpuStats *cs = vs_cpu_stats(1);
        printf("SRUSH vs cpu: %s, recover %d relocate %d on %d off %d jumps %d boosts %d attacks %d\n",
               out->finished[1] ? "GOAL" : "no goal", cs->recover, cs->relocate, cs->on_line, cs->off_line, cs->jumps,
               cs->boosts, cs->rival_attacks);
        vs_cpu_end(1);
        vs_cpu_end(0);
    }
    zonefx_set_view_only(0);
    objects_set_spawn_views(~0u);
    camera_ctx_release();
    hud_ctx_release();
    for (int i = 0; i < 2; i++) { free(s_cam[i]); free(s_zfx[i]); free(s_hud[i]); }
    chainViewsMemory(nullptr);
    chainSetExternalArena(nullptr, nullptr, 0);
}

}  // namespace sr
