"""How to put each old bug back, for tools/ps1/prove.py. Each edit undoes the fix, or breaks the same condition again:
{test, bug, edits: [(file, text, text with the bug)], data: (built file, function on its bytes), tier: host|build|emu}."""
import struct

SPR, STG, PM1, BOSS = "ps1/render/ps1_spr.cpp", "ps1/render/stage.cpp", "ps1/render/pm1.cpp", "ps1/render/boss_ps1.cpp"
LIMB = "ps1/render/limb_hot.S"
CORE = "ps1/game/core.cpp"
PACKS = "build/ps1/playmenu/iso/"


def section(b, tag):
    for i in range(struct.unpack_from("<H", b, 6)[0]):
        t, off, n = struct.unpack_from("<4sII", b, 32 + 16 * i)
        if t.rstrip(b"\0") == tag:
            return 32 + 16 * i, off, n
    raise KeyError(tag)


def without(tag):
    def f(b):
        b = bytearray(b)
        b[section(b, tag)[0]] ^= 0x20
        return bytes(b)
    return f


def poke(tag, at, new):
    def f(b):
        b = bytearray(b)
        o = section(b, tag)[1] + at
        b[o:o + len(new)] = new
        return bytes(b)
    return f


def E(test, bug, *edits, **k):
    return dict(test=test, bug=bug, edits=list(edits), **k)


BREAKS = [
    # ---- 2D renderer
    E("REG_016_every_pixel_of_a_sprite", "a mirrored sprite starts at its far edge", (SPR, "        a = end - 1u;\n        b = start ? start - 1u : start;", "        a = end;\n        b = start;")),
    E("REG_016_backdrop_tiles", "a mirrored tile starts at its far edge", (STG, "u0 = u + 7u; u1 = u ? u - 1u : u;", "u0 = u + 8u; u1 = u;")),
    E("REG_016_packer", "no guard column", ("tools/ps1/pack_zone_spr.py", "(fx == 0 or fx + pw <= PAGE - 2)", "True")),
    E("REG_035_sprite_orders", "two orders share a bucket", (SPR, "(kObjPrioZ[prio] + order)", "(kObjPrioZ[prio] + (order >> 1))")),
    E("REG_042_far_objects", "16-bit positions", (SPR, "int32_t sx = s->screen ? px : (px - camX);", "int32_t sx = s->screen ? px : ((int16_t)px - camX);")),
    E("REG_045_trail", "the faint end is added light", (SPR, "const int d = (f[k] - 0xA0) * a / 31;", "const int d = f[k] * a / 31;")),
    E("REG_045_trail", "its fading is ignored", (SPR, "const int a = tq[i].alpha & 0x1f;", "const int a = (tq[i].alpha & 0x1f) ? 31 : 0;"), fails="REG-045"),
    E("REG_047_master_brightness", "every step is a half-transparent grey", (SPR, "true, br > 0 ? 1u : 2u);", "true, 0u);")),
    E("REG_048_water_line", "a sprite is tinted as a whole", (SPR, "if (y0 + (int)h <= waterSy) {", "if (y0 < waterSy) {")),
    E("REG_048_water_surface", "the surface moves with the world", (SPR, "drawObjSprAt(&s_waterSpr, camX + x, wy", "drawObjSprAt(&s_waterSpr, (camX & ~63) + x, wy")),
    E("REG_049_rotated_corners", "the fourth corner is rounded on its own", (SPR, "            if (k == 2) continue;\n", ""), (SPR, "        xs[2] = xs[1] + xs[3] - xs[0];\n        ys[2] = ys[1] + ys[3] - ys[0];\n", "")),
    E("REG_021_block_pixels", "a mirrored packed quad is drawn as one plain sprite", (STG, "                if (b0 & 0xC00) {", "                if (false) {")),
    E("REG_037_backdrop_rows", "rows above the backdrop wrap to its bottom", (STG, "return t < 0 ? t & 7 : t & (int)(bgH - 1u);", "return t & (int)(bgH - 1u);")),
    E("REG_053_short_waves", "strips are cut to the wrong height", (STG, "const int h = (syEnd - sy) > 8 ? 8 : (syEnd - sy);", "const int h = (syEnd - sy) > 7 ? 7 : (syEnd - sy);")),
    E("REG_038_no_seam", "a colour jump at the backdrop's edge", data=(PACKS + "Z31.PAK", lambda b: poke("BGPL".encode(), 0, struct.pack("<256H", *[(i * 7919) & 0x7FFF for i in range(256)]))(b))),
    E("REG_027_panels", "a panel at 1.5", ("dreamcast/game/menus/mn_internal.h", "#define MN_PS1_PANEL MNF(2.0f)", "#define MN_PS1_PANEL MNF(1.5f)")),
    # ---- models
    E("REG_064_every_form", "positions read at half their size", (PM1, "        t[0] = (int32_t)p[0] << tShift;", "        t[0] = (int32_t)p[0] << (tShift - 1u);")),
    E("REG_065_matrix_channels", "matrix channels not read", (PM1, "for (int k = 0; k < 9; k++) r[k] = p0[k];", "for (int k = 0; k < 9; k++) r[k] = (k % 4) ? 0 : 4096;")),
    E("REG_066_last_frame", "the last frame is blended", (PM1, "if ((unsigned)f == nf - 1u || ns == 1u) {", "if (ns == 1u) {")),
    E("REG_085_pose_after_a_blend", "a blended pose stays in the cache", (PM1, "return plBlending() ? s_poseSerial == s_pl.serial : s_poseSerial == 0;", "return true;")),
    E("REG_070_primitives", "a quad's points exchanged", ("tools/ps1/rushconv/model.py", "poly.append((first + i, first + i + 1, first + i + 2, first + i + 3, 4))", "poly.append((first + i, first + i + 1, first + i + 3, first + i + 2, 4))")),
    E("REG_071_folded_quad", "only the first triangle is tested", (LIMB, "    li $v1, 4\n    bne $t9, $v1, .Lfnext       /* tri failed cullBack */", "    b .Lfnext")),
    E("REG_072_mixed_bones", "a mixed face uses one bone", (PM1, "const bool mixedPal = (le[13] & 1u) != 0;", "const bool mixedPal = false;")),
    E("REG_073_visible_parts", "all parts are shown", (PM1, "if (vis < s_h.nj && !s_visBits[vis]) continue;", ""), (PM1, "if (!le[12]) continue;", "")),
    E("REG_074_assembly_equals_cpp", "the assembly uses another depth", (LIMB, "    addiu $t3, $t3, 160\n", "    addiu $t3, $t3, 150\n")),
    E("REG_076_size_check", "polygons over 512 pixels are dropped", (LIMB, "    sltiu $v0, $v0, 1020\n", "    sltiu $v0, $v0, 512\n")),
    E("REG_079_facing", "the quarter turn is made in the round arenas too", (PM1, "        if (bossArenaIsCircular()) {", "        if (false) {")),
    E("REG_084_depth_with_the_cache", "the cached pose is drawn nearer", (PM1, "emitCurrentModel(sx, sy, kStageH, zShift, cz, nullptr, useCachedGte);", "emitCurrentModel(sx, sy, kStageH, zShift, useCachedGte ? cz - 300 : cz, nullptr, useCachedGte);")),
    E("REG_075_precision", "a fixed scale leaves four bits of rotation", (BOSS, "return rShift >= 0 ? (v >> rShift) : (v << -rShift);", "return rShift >= 0 ? ((v >> 8 >> rShift) << 8) : ((v >> 8 << 8) << -rShift);")),
    E("REG_078_joints_of_two_models", "the shared table is not calculated again", (BOSS, "if (s_w && mi < s_nmdls && s_w->worldOwner != m) {", "if (false) {")),
    E("REG_083_depth_steps", "arena depth steps in the small scene", ("ps1/render/cs3d_ps1.cpp", "while (s_depthFine < 7", "while (s_depthFine < 7 && false")),
    # ---- converters and converted data
    E("REG_017_red_green_blue", "red and blue exchanged for sprites", ("tools/ps1/pack_zone_spr.py", "return 0x8000 | (b << 10) | (g << 5) | r", "return 0x8000 | (r << 10) | (g << 5) | b")),
    E("REG_017_card_icon", "red and blue exchanged in the icon", ("tools/ps1/pack_menus.py", "((r >> 3) << 10 | (g >> 3) << 5 | (b >> 3))", "((b >> 3) << 10 | (g >> 3) << 5 | (r >> 3))")),
    E("REG_018_opaque", "opaque black becomes index 0", ("tools/ps1/rushconv/model.py", "out = [0 if not _alpha(p, fmt) else index[_rgb555(p, fmt)] for p in pixels]", "out = [0 if not _alpha(p, fmt) else index[_rgb555(p, fmt)] - 1 for p in pixels]")),
    E("REG_020_tiles", "a tile is copied without its row step", ("tools/ps1/rushconv/stage.py", "new_page[(dy + row) * 256 + dx:(dy + row) * 256 + dx + 8]", "new_page[dy * 256 + dx + row * 8:dy * 256 + dx + row * 8 + 8]")),
    E("REG_023_untwiddle", "rows and columns exchanged", ("tools/ps1/pack_menus.py", "                my |= 1 << (2 * b)\n                mx |= 1 << (2 * b + 1)", "                mx |= 1 << (2 * b)\n                my |= 1 << (2 * b + 1)")),
    E("REG_067_large_positions", "positions cut at 16 units", ("tools/ps1/pack_player.py", "while t_shift < 12 and max_t * (4096 >> t_shift) > 32700.0:", "while False:")),
    E("REG_077_full_width_faces", "the far edge wraps to 0", ("tools/ps1/pack_boss.py", "t = int(round(u * (size - 1)))", "t = int(round(u * size)) % size")),
    E("REG_101_noise", "noise read as unsigned", ("dreamcast/game/sound/snd_drv.c", "if (h->type == 2) v = v * 5 / 2;", "")),
    E("REG_012_stage_sections", "a boss without its colours", data=(PACKS + "Z73.PAK", without(b"CLUT"))),
    E("REG_015_acts", "the gimmick colours on the stage's row", (PM1, "s_gmk.clutY = ", "s_gmk.clutY = 497; //")),
    E("REG_015_bosses", "a boss page over the sprites", (BOSS, "kBossPageX[", "kBossPageX_[")),
    E("REG_015_menus", "the models' base inside the picture area", (CORE, "pm1SetVramBase(832,", "pm1SetVramBase(832, 0 +"), fails="REG-015|Error"),
    E("REG_016_sprite_rectangles", "a picture ends at column 255", data=(PACKS + "Z1SPR.PAK", lambda b: poke(b"STBL", 28 + 12 * struct.unpack_from("<I", b, section(b, b"STBL")[1])[0] + 1, bytes([240]))(b))),
    E("REG_026_semi", "colours without the transparency bit", data=(PACKS + "Z1SPR.PAK", poke(b"SPCL", 2, struct.pack("<H", 0x1234)))),
    E("REG_040_section_headers", "the size is read as data", (CORE, "reinterpret_cast<const uint16_t *>(laya + 4)", "reinterpret_cast<const uint16_t *>(laya)")),
    E("REG_040_converted_maps", "a map without its size", data=(PACKS + "Z11.PAK", poke(b"LAYA", 0, b"\1\0\1\0"))),
    E("REG_068_animations", "a missing animation", data=(PACKS + "SONF.PAK", poke(b"DANI", 4 + 4 * 10, bytes(4)))),
    E("REG_087_limb_size", "a limb of 70 points", data=(PACKS + "B1.PAK", poke(b"MLIM", 4, struct.pack("<H", 70)))),
    E("REG_052_boss_panel", "the panel is not in the pack", data=(PACKS + "BSPR.PAK", lambda b: b.replace(struct.pack("<I", fnv("navi_t_eng")), bytes(4)))),
    E("REG_043_player_effects", "the aura is not in the pack", data=(PACKS + "Z3SPR.PAK", lambda b: b.replace(struct.pack("<I", fnv("act__ac_eff_boost")), bytes(4)))),
    E("REG_100_music_table", "a track past its file", data=(PACKS + "MUSIC.TBL", lambda b: b[:72 + 36] + struct.pack("<I", 1 << 20) + b[72 + 40:])),
    E("REG_103_sound_memory", "the zone bank over the loading picture", ("ps1/audio/spu.hh", "#define PS1_SPU_ZONE_CAP", "#define PS1_SPU_ZONE_CAP 0x70000 //")),
    E("REG_130_record_size", "records of 12 bytes", (STG, "off + 16 <= vram->size; off += 16", "off + 12 <= vram->size; off += 12")),
    E("REG_123_polls", "the second port every frame", ("ps1/platform/pad.cpp", "(++m_p2Probe & 31) == 0", "true")),
    # ---- sources
    E("REG_006_boss_work", "no room kept beside the overlay", ("ps1/heapcap.ld", "2K + 32K", "2K")),
    E("REG_019_scratchpad", "a table in the scratchpad", (STG, "s_bgRunMap = nullptr; /* a", "*(volatile int *)0x1F800000 = 0; s_bgRunMap = nullptr; /* a")),
    E("REG_032_uploads", "an upload beside the list", (STG, "sr::gpuUploadVram(tmp,", "g_ps1GPU->uploadToVRAM(tmp,")),
    E("REG_032_uploads", "no wait before an upload", ("ps1/gpu_chain.cpp", "    chainWait();\n    g_ps1GPU->uploadToVRAM(data, rect);", "    g_ps1GPU->uploadToVRAM(data, rect);")),
    E("REG_102_hooks", "the results voice is not connected", ("ps1/audio/audio.cpp", "g_ui_hooks.", "g_ui_hooks_.")),
    E("REG_128_bad_capture", "the list is not checked", ("tools/ps1/headless.sh", "bad --capture", "odd --capture")),
    E("REG_129_limb_switch", "the switch is ignored", ("tools/ps1/mkdisc.sh", 'LIMB_ASM="${LIMB_ASM:-1}"', "LIMB_ASM=1")),
]


def fnv(s):
    h = 2166136261
    for c in s.encode():
        h = (h ^ c) * 16777619 & 0xFFFFFFFF
    return h
