/* P08/P09: Real Sonic Rush C99 gameplay core on PS1 (in-place Z11.PAK binding + 60 Hz sim + trace CRC). */
#include "game/core.hh"
#include "srbuild.h"

#include <stdint.h>
#include <string.h>
#include <psyqo/cdrom-device.hh>
#include <psyqo/xprintf.h>

#include "gpu_chain.hh"
#include "platform/arena.hh"
#include "platform/cdread.hh"
#include "platform/perf.hh"
#include "platform/vcache.hh"
#include "render/stage.hh"

#if SR_MODEL_BENCH
#include "game/hud.hh"
#include "game/stage_objs.hh"
#include "render/pm1.hh"
#endif

extern "C" {
#include "player/dcp_player.h"
}

namespace sr {

volatile uint32_t g_srCoreOk, g_srCoreVcacheOk, g_srCoreTick, g_srCoreCrc;
volatile int32_t g_srCoreX, g_srCoreY, g_srCoreVx, g_srCoreVy;
volatile uint32_t g_srCoreSimLines, g_srCoreSimMax;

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

/* RPAK section lookup */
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

/* Synthetic rlvl_header_t populated from Z11.PAK's INFO section so rlvl_map_t works in-place! */
rlvl_header_t s_hdr;
rlvl_map_t s_map;
DcPlayer s_player;
StagePack s_stage;
bool s_ready, s_hasStage, s_hasModel;
int32_t s_camX, s_camY;
uint32_t s_crc;
uint16_t s_prevButtons;
bool s_paused;
uint32_t s_goalTicks;
uint32_t s_animPhase;
int s_facing = 1; /* +1 right, -1 left */
int s_chara = 0;  /* 0 = Sonic, 1 = Blaze */
const char *s_stageName = "z11";

/* Scripted deterministic input pattern for P08 console vs host bit-exact parity (first 600 ticks):
 * hold Right throughout, jump on ticks 60..75, boost on ticks 140..220, jump on ticks 260..275. */
uint16_t scriptedKeys(uint32_t tick) {
    uint16_t k = DCP_KEY_RIGHT;
    if ((tick >= 60 && tick < 75) || (tick >= 260 && tick < 275) || (tick >= 420 && tick < 435)) k |= DCP_KEY_A;
    if (tick >= 140 && tick < 220) k |= DCP_KEY_Y;
    return k;
}

uint16_t mapPs1Pad(uint32_t pad) {
    /* psyqo::AdvancedPad::Button bit positions:
     * 0:Select 3:Start 4:Up 5:Right 6:Down 7:Left 12:Triangle 13:Circle 14:Cross 15:Square */
    uint16_t k = 0;
    if (pad & (1u << 4)) k |= DCP_KEY_UP;
    if (pad & (1u << 5)) k |= DCP_KEY_RIGHT;
    if (pad & (1u << 6)) k |= DCP_KEY_DOWN;
    if (pad & (1u << 7)) k |= DCP_KEY_LEFT;
    if (pad & (1u << 14)) k |= DCP_KEY_A;      /* Cross = Jump */
    if (pad & (1u << 15)) k |= DCP_KEY_Y;      /* Square = Boost */
    if (pad & (1u << 13)) k |= DCP_KEY_B;      /* Circle = Trick/Spin */
    if (pad & (1u << 12)) k |= DCP_KEY_X;      /* Triangle = Action */
    if (pad & (1u << 3)) k |= DCP_KEY_START;
    return k;
}

bool bindStageFromRpak(const uint8_t *pak, uint32_t pakSize) {
    uint32_t infoLen = 0, objLen = 0;
    const uint8_t *info = rpakSec(pak, pakSize, "INFO", &infoLen);
    const uint8_t *blks = rpakSec(pak, pakSize, "BLKS", nullptr);
    const uint8_t *laya = rpakSec(pak, pakSize, "LAYA", nullptr);
    const uint8_t *layb = rpakSec(pak, pakSize, "LAYB", nullptr);
    const uint8_t *colh = rpakSec(pak, pakSize, "COLH", nullptr);
    const uint8_t *colw = rpakSec(pak, pakSize, "COLW", nullptr);
    const uint8_t *cola = rpakSec(pak, pakSize, "COLA", nullptr);
    const uint8_t *colx = rpakSec(pak, pakSize, "COLX", nullptr);
    if (!info || infoLen < 36 || !blks || !laya || !layb || !colh || !colw || !cola || !colx) return false;

    memset(&s_hdr, 0, sizeof(s_hdr));
    s_hdr.magic = RLVL_MAGIC;
    s_hdr.version = RLVL_VERSION;
    s_hdr.header_size = sizeof(rlvl_header_t);
    s_hdr.stage = info[0];
    s_hdr.zone = info[1];
    s_hdr.act = info[2];
    s_hdr.flags = info[3];
    s_hdr.width_blocks = le16(info + 4);
    s_hdr.height_blocks = le16(info + 6);
    s_hdr.num_blocks = le16(info + 8);
    s_hdr.num_chars = le16(info + 10);
    s_hdr.region_cols = le16(info + 12);
    s_hdr.region_rows = le16(info + 14);
    s_hdr.num_objects = le16(info + 20);
    s_hdr.num_rings = le16(info + 22);
    s_hdr.num_decor = le16(info + 24);

    memset(&s_map, 0, sizeof(s_map));
    s_map.hdr = &s_hdr;
    s_map.blocks = reinterpret_cast<const uint16_t *>(blks);
    /* LAYA and LAYB carry a 4-byte (u16 w, u16 h) DS .a/.b header before the block grid! */
    s_map.layer[0] = reinterpret_cast<const uint16_t *>(laya + 4);
    s_map.layer[1] = reinterpret_cast<const uint16_t *>(layb + 4);
    s_map.height = reinterpret_cast<const int8_t *>(colh);
    s_map.width = reinterpret_cast<const int8_t *>(colw);
    s_map.angle = cola;
    s_map.attr = colx;
    s_map.left = 0;
    s_map.top = 0;
    s_map.right = (int32_t)s_hdr.width_blocks * RLVL_BLOCK_PX;
    s_map.bottom = (int32_t)s_hdr.height_blocks * RLVL_BLOCK_PX;

    dcp_bind_map(&s_map);
    memset(&g_dcp_world, 0, sizeof(g_dcp_world));
    g_dcp_world.zone = s_hdr.zone;
    g_dcp_world.act = s_hdr.act;
    g_dcp_world.mode = 0;
    g_dcp_world.flags = 1 | 0x20;
    g_dcp_world.objmgr = 0x18;
    g_dcp_world.map_right = s_map.right;
    g_dcp_world.death_y = s_map.bottom;
    g_dcp_world.timescale = 0x100;

    int32_t sx = 128, sy = 768;
    const uint8_t *objs = rpakSec(pak, pakSize, "OBJS", &objLen);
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
    uint32_t rngLen = 0;
    const uint8_t *rngs = rpakSec(pak, pakSize, "RNGS", &rngLen);
#if SR_MODEL_BENCH
    stageObjsBind(rngs, rngLen, objs, objLen);
#else
    (void)rngs; (void)rngLen;
#endif
    g_dcp_world.check_x = sx;
    g_dcp_world.check_y = sy;
    dcp_player_create(&s_player, s_chara, 0, sx, sy);
    s_player.rings = 10;
#if !SR_TEST
    s_player.tension = 150;
#endif
    s_camX = sx - 120;
    s_camY = sy - 140;
    if (s_camX < 0) s_camX = 0;
    if (s_camY < 0) s_camY = 0;
    s_paused = false;
    s_goalTicks = 0;
    s_animPhase = 0;
    s_facing = 1;
    return true;
}

}  // namespace

bool coreStart(const uint8_t *ftb, uint32_t files, psyqo::CDRomDevice *cd) {
    s_ready = s_hasStage = s_hasModel = false;
    g_srCoreOk = 0; g_srCoreVcacheOk = 0; g_srCoreTick = 0; g_srCoreSimLines = 0; g_srCoreSimMax = 0;
    s_crc = 0xffffffffu;
    s_prevButtons = 0;
    if (!ftb || !cd) return false;

    /* 1. Read TRIG.BIN, PHYS.BIN, Z11.PAK (and optional M06.PAK) BEFORE any VRAM uploads. */
    uint32_t lba = 0, sz = 0;
    if (g_arena[kArPack].room() == 0) arenaInit();
    g_arena[kArPack].reset();
    g_arena[kArPool].reset();

    if (!ftbFind(ftb, files, "TRIG.BIN", &lba, &sz) || sz < 16640) { printf("SRUSH core: TRIG fail sz=%u\n", (unsigned)sz); return false; }
    uint8_t *trigBuf = g_arena[kArPack].alloc((sz + 2047u) & ~2047u, 64);
    if (!trigBuf || !sr_cdReadBlocking(lba, (sz + 2047u) / 2048u, trigBuf)) { printf("SRUSH core: TRIG read fail\n"); return false; }

    if (!ftbFind(ftb, files, "PHYS.BIN", &lba, &sz) || sz < 64) { printf("SRUSH core: PHYS fail\n"); return false; }
    uint8_t *physBuf = g_arena[kArPack].alloc((sz + 2047u) & ~2047u, 64);
    if (!physBuf || !sr_cdReadBlocking(lba, (sz + 2047u) / 2048u, physBuf)) { printf("SRUSH core: PHYS read fail\n"); return false; }
    const uint32_t physSz = sz;

    /* Detect character (Blaze if BLZ.PAK or BLZ.TAG present) and stage (Z11.PAK or Z12.PAK). */
    s_chara = (ftbFind(ftb, files, "BLZ.PAK", &lba, &sz) || ftbFind(ftb, files, "BLZ.TAG", &lba, &sz)) ? 1 : 0;
    const char *pakFile = "Z11.PAK";
    s_stageName = "z11";
    if (!ftbFind(ftb, files, pakFile, &lba, &sz)) {
        pakFile = "Z12.PAK";
        s_stageName = "z12";
        if (!ftbFind(ftb, files, pakFile, &lba, &sz)) { printf("SRUSH core: stage PAK missing\n"); return false; }
    }
    if (sz < 32) { printf("SRUSH core: stage PAK fail\n"); return false; }
    uint8_t *z11Buf = g_arena[kArPack].alloc((sz + 2047u) & ~2047u, 64);
    if (!z11Buf || !sr_cdReadBlocking(lba, (sz + 2047u) / 2048u, z11Buf)) { printf("SRUSH core: stage read fail\n"); return false; }
    const uint32_t z11Sz = sz;

#if SR_MODEL_BENCH
    uint8_t *m06Buf = nullptr;
    uint32_t m06Sz = 0;
    const char *modFile = s_chara ? "BLZ.PAK" : "M06.PAK";
    if (!ftbFind(ftb, files, modFile, &lba, &sz)) modFile = "M06.PAK";
    if (ftbFind(ftb, files, modFile, &lba, &sz) && sz >= 32) {
        m06Buf = g_arena[kArPool].alloc((sz + 2047u) & ~2047u, 64);
        if (m06Buf && sr_cdReadBlocking(lba, (sz + 2047u) / 2048u, m06Buf)) m06Sz = sz;
    }
#endif

    /* 2. Bind player trig/physics + stage collision in-place! */
    const s16 *trig = reinterpret_cast<const s16 *>(trigBuf);
    dcp_set_trig(trig, trig + 8192);
    if (dcp_set_physics(physBuf, physSz) != 2) return false;
    if (!bindStageFromRpak(z11Buf, z11Sz)) return false;

    /* 3. Upload stage VRAM + optional 3D character model VRAM + run vcache L2 self-test. */
    if (stageParse(s_stage, z11Buf, z11Sz) && stageUpload(s_stage)) s_hasStage = true;
#if SR_MODEL_BENCH
    if (m06Buf && m06Sz && pm1Load(m06Buf, m06Sz)) {
        pm1SetVramBase(896, 0, 2, 505);
        pm1Upload();
        s_hasModel = true;
    }
#endif
    if (vcacheSelfTest()) g_srCoreVcacheOk = 1;

    s_ready = true;
    g_srCoreOk = 1;
    g_srCoreX = s_player.x;
    g_srCoreY = s_player.y;
    printf("SRUSH core: %s/%s bound %ux%u start (%d,%d) vcache %u\n", s_stageName, s_chara ? "blz" : "son",
           (unsigned)s_hdr.width_blocks, (unsigned)s_hdr.height_blocks, (int)(s_player.x >> 8), (int)(s_player.y >> 8),
           (unsigned)g_srCoreVcacheOk);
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
    if (keys == 0 && tick < 600) keys = scriptedKeys(tick); /* auto-run demo when no pad pressed */
#endif
    const uint16_t pressed = (uint16_t)(keys & (uint16_t)~s_prevButtons);
    const uint16_t released = (uint16_t)(s_prevButtons & (uint16_t)~keys);
    s_prevButtons = keys;

#if SR_MODEL_BENCH
    if (pressed & DCP_KEY_START) s_paused = !s_paused;
    if (s_paused) return;
    if (stageObjsState().goalReached) {
        s_goalTicks++;
        return;
    }
#endif

    dcp_player_frame(&s_player, keys, pressed, released);
#if SR_MODEL_BENCH
    stageObjsTick(&s_player, tick);
    if (s_player.vel_x > 16 || s_player.gnd_vel > 16) s_facing = 1;
    else if (s_player.vel_x < -16 || s_player.gnd_vel < -16) s_facing = -1;
    const int32_t absSpd = s_player.gnd_vel >= 0 ? s_player.gnd_vel : -s_player.gnd_vel;
    s_animPhase += (uint32_t)(1 + (absSpd >> 9));
#endif

    /* Smooth integer camera tracking Sonic within map bounds (DcPlayer x/y are Q24.8). */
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
    }
}

bool coreDraw() {
    if (!s_ready || !s_hasStage) return false;
    stageDraw(s_stage, s_camX, s_camY, 0);
#if SR_MODEL_BENCH
    stageObjsDraw(s_camX, s_camY, g_srCoreTick);
    if (s_hasModel) {
        const int sx = (s_player.x >> 8) - s_camX - 160;
        const int sy = (s_player.y >> 8) - s_camY - 120 - 12;
        /* Turn Sonic to face his running direction (+75 deg right / -75 deg left) and tilt with slope! */
        const int32_t yawSin = s_facing >= 0 ? 3956 : -3956; /* sin(+-75 deg) in Q12 */
        const int32_t yawCos = 1060;                         /* cos(75 deg) in Q12 */
        const u16 a16 = (u16)((u32)s_player.angle << 8);
        const int32_t rollSin = -dcp_sin(a16);
        const int32_t rollCos = dcp_cos(a16);
        pm1DrawModelEx(0, s_animPhase, sx, sy, 14, yawSin, yawCos, rollSin, rollCos);
    }
    HudState hs{};
    hs.score = stageObjsState().score;
    hs.tick = g_srCoreTick;
    hs.rings = s_player.rings;
    hs.tension = s_player.tension;
    hs.lives = 3;
    hs.act = s_hdr.act;
    hs.chara = s_player.chara;
    hs.boosting = (s_player.pf & 0x80u) != 0;
    hs.paused = s_paused;
    hs.goalReached = stageObjsState().goalReached;
    hs.goalTicks = s_goalTicks;
    hudEmitOT(hs);
#endif
    return true;
}

void corePrintHud(psyqo::GPU &gpu, psyqo::FontBase &font) {
#if SR_MODEL_BENCH
    if (!s_ready) return;
    HudState hs{};
    hs.score = stageObjsState().score;
    hs.tick = g_srCoreTick;
    hs.rings = s_player.rings;
    hs.tension = s_player.tension;
    hs.lives = 3;
    hs.act = s_hdr.act;
    hs.chara = s_player.chara;
    hs.boosting = (s_player.pf & 0x80u) != 0;
    hs.paused = s_paused;
    hs.goalReached = stageObjsState().goalReached;
    hs.goalTicks = s_goalTicks;
    hudPrintText(hs, gpu, font);
#else
    (void)gpu; (void)font;
#endif
}

}  // namespace sr
