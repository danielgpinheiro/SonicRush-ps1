/* P08 WP3: Host reference for bit-exact console vs host CRC-32 parity on Z11.PAK. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../dreamcast/game/player/dcp_player.h"

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint32_t crc32Update(uint32_t crc, uint32_t word) {
    for (int k = 0; k < 4; k++) {
        crc ^= (word >> (k * 8)) & 0xffu;
        for (int b = 0; b < 8; b++) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return crc;
}
static const uint8_t *rpakSec(const uint8_t *pak, uint32_t pakSize, const char *tag, uint32_t *outLen) {
    uint32_t n = le16(pak + 6);
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *e = pak + 32 + i * 16;
        if (memcmp(e, tag, 4) == 0) {
            uint32_t off = le32(e + 4), len = le32(e + 8);
            if (off <= pakSize && len <= pakSize - off) {
                if (outLen) *outLen = len;
                return pak + off;
            }
        }
    }
    return NULL;
}
static uint8_t *loadFile(const char *path, uint32_t *outSz) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = (uint8_t *)malloc((size_t)sz);
    if (fread(b, 1, (size_t)sz, f) != (size_t)sz) { free(b); fclose(f); return NULL; }
    fclose(f);
    *outSz = (uint32_t)sz;
    return b;
}
static uint16_t scriptedKeys(uint32_t tick) {
    uint16_t k = DCP_KEY_RIGHT;
    if ((tick >= 60 && tick < 75) || (tick >= 260 && tick < 275) || (tick >= 420 && tick < 435)) k |= DCP_KEY_A;
    if (tick >= 140 && tick < 220) k |= DCP_KEY_Y;
    return k;
}

int main(int argc, char **argv) {
    const char *pakPath = (argc > 1) ? argv[1] : "build/ps1/packs/z11.PAK";
    const int chara = (argc > 2) ? atoi(argv[2]) : 0;
    uint32_t trigSz = 0, physSz = 0, pakSz = 0;
    uint8_t *trigBuf = loadFile("build/dreamcast/player/trig.bin", &trigSz);
    uint8_t *physBuf = loadFile("build/dreamcast/player/physics.bin", &physSz);
    uint8_t *pak = loadFile(pakPath, &pakSz);
    if (!trigBuf || !physBuf || !pak) { fprintf(stderr, "load failed: %s\n", pakPath); return 1; }

    const s16 *trig = (const s16 *)trigBuf;
    dcp_set_trig(trig, trig + 8192);
    if (dcp_set_physics(physBuf, physSz) != 2) { fprintf(stderr, "phys failed\n"); return 1; }

    uint32_t infoLen = 0, objLen = 0;
    const uint8_t *info = rpakSec(pak, pakSz, "INFO", &infoLen);
    const uint8_t *blks = rpakSec(pak, pakSz, "BLKS", NULL);
    const uint8_t *laya = rpakSec(pak, pakSz, "LAYA", NULL);
    const uint8_t *layb = rpakSec(pak, pakSz, "LAYB", NULL);
    const uint8_t *colh = rpakSec(pak, pakSz, "COLH", NULL);
    const uint8_t *colw = rpakSec(pak, pakSz, "COLW", NULL);
    const uint8_t *cola = rpakSec(pak, pakSz, "COLA", NULL);
    const uint8_t *colx = rpakSec(pak, pakSz, "COLX", NULL);

    rlvl_header_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.magic = RLVL_MAGIC; hdr.version = RLVL_VERSION; hdr.header_size = sizeof(hdr);
    hdr.stage = info[0]; hdr.zone = info[1]; hdr.act = info[2]; hdr.flags = info[3];
    hdr.width_blocks = le16(info + 4); hdr.height_blocks = le16(info + 6);
    hdr.num_blocks = le16(info + 8); hdr.num_chars = le16(info + 10);
    hdr.region_cols = le16(info + 12); hdr.region_rows = le16(info + 14);

    rlvl_map_t map;
    memset(&map, 0, sizeof(map));
    map.hdr = &hdr;
    map.blocks = (const uint16_t *)blks;
    map.layer[0] = (const uint16_t *)(laya + 4);
    map.layer[1] = (const uint16_t *)(layb + 4);
    map.height = (const int8_t *)colh;
    map.width = (const int8_t *)colw;
    map.angle = cola;
    map.attr = colx;
    map.right = (int32_t)hdr.width_blocks * RLVL_BLOCK_PX;
    map.bottom = (int32_t)hdr.height_blocks * RLVL_BLOCK_PX;

    dcp_bind_map(&map);
    memset(&g_dcp_world, 0, sizeof(g_dcp_world));
    g_dcp_world.zone = hdr.zone; g_dcp_world.act = hdr.act;
    g_dcp_world.flags = 1 | 0x20; g_dcp_world.objmgr = 0x18;
    g_dcp_world.map_right = map.right; g_dcp_world.death_y = map.bottom;
    g_dcp_world.timescale = 0x100;

    int32_t sx = 128, sy = 768;
    const uint8_t *objs = rpakSec(pak, pakSz, "OBJS", &objLen);
    if (objs) {
        for (uint32_t i = 0; i < objLen / 12u; i++) {
            const uint8_t *o = objs + i * 12u;
            if (le16(o + 4) == 0x72u) { sx = le16(o + 0); sy = le16(o + 2); break; }
        }
    }
    g_dcp_world.check_x = sx; g_dcp_world.check_y = sy;
    DcPlayer p;
    dcp_player_create(&p, chara, 0, sx, sy);
    p.rings = 10;

    uint32_t crc = 0xffffffffu;
    uint16_t prev = 0;
    for (uint32_t tick = 0; tick < 600; tick++) {
        uint16_t k = scriptedKeys(tick);
        uint16_t pr = (uint16_t)(k & (uint16_t)~prev);
        uint16_t rl = (uint16_t)(prev & (uint16_t)~k);
        prev = k;
        dcp_player_frame(&p, k, pr, rl);
        crc = crc32Update(crc, tick);
        crc = crc32Update(crc, (uint32_t)p.x);
        crc = crc32Update(crc, (uint32_t)p.y);
        crc = crc32Update(crc, (uint32_t)(int32_t)p.vel_x);
        crc = crc32Update(crc, (uint32_t)(int32_t)p.vel_y);
        crc = crc32Update(crc, (uint32_t)(int32_t)p.gnd_vel);
        crc = crc32Update(crc, (uint32_t)p.angle);
        crc = crc32Update(crc, p.pf);
        crc = crc32Update(crc, g_dcp_world.rand_seed);
    }
    printf("HOST  core600: crc %08x pos (%d,%d) vel (%d,%d)\n",
           ~crc, (int)(p.x >> 8), (int)(p.y >> 8), (int)p.vel_x, (int)p.vel_y);
    free(trigBuf); free(physBuf); free(pak);
    return 0;
}
