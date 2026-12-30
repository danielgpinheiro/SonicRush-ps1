"""How to put each old bug back, for tools/ps1/prove.py. Each edit undoes the fix, or breaks the same condition again:
{test, bug, edits: [(file, text, text with the bug)], data: (built file, function on its bytes), tier: host|build|emu}."""
import struct
from pathlib import Path

SPR, STG, PM1, BOSS = "ps1/render/ps1_spr.cpp", "ps1/render/stage.cpp", "ps1/render/pm1.cpp", "ps1/render/boss_ps1.cpp"
LIMB = "ps1/render/limb_hot.S"
CORE = "ps1/game/core.cpp"
PACKS = "build/ps1/playmenu/iso/"
ISO = Path(__file__).resolve().parents[2] / PACKS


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


def bigger(n):
    """the part that stays in memory is n bytes longer"""
    def f(b):
        b = bytearray(b)
        for tag in (b"MTPG", b"MTPL"):
            at, off, _n = section(b, tag)
            struct.pack_into("<I", b, at + 4, off + n)
        return bytes(b)
    return f


def every(tag, size, at, new):
    """the same bytes in each entry of a table"""
    def f(b):
        b = bytearray(b)
        _at, off, n = section(b, tag)
        for o in range(off + at, off + n, size):
            b[o:o + len(new)] = new
        return bytes(b)
    return f


def long_edge(b):
    """one face reaches past the next corner, over the edge of its neighbour"""
    b = bytearray(b)
    lim, vtx, fac = (section(b, t) for t in (b"MLIM", b"MVTX", b"MFAC"))
    at = section(b, b"MDLH")[1]
    while b"_sky" not in bytes(b[at + 4:at + 20]):
        at += 64
    fl, fv, ff = struct.unpack_from("<3I", b, at + 52)
    for li in range(struct.unpack_from("<H", b, at + 30)[0]):
        _pi, v0, nv, f0, nf = struct.unpack_from("<5H", b, lim[1] + (fl + li) * 16)
        p = [struct.unpack_from("<3h", b, vtx[1] + (fv + v0 + i) * 12) for i in range(nv)]
        for f in range(nf):
            o = fac[1] + (ff + f0 + f) * 8 + 4
            for c in (1, 2):
                i, j = b[o], b[o + c]
                for k in range(nv):
                    if p[i] != p[j] and all(abs(2 * m - x - y) <= 2 for x, m, y in zip(p[i], p[j], p[k])):
                        b[o + c] = k
                        return bytes(b)
    raise ValueError("no row of faces")


def sonic_colours(b):
    """each entry of the boss palettes shows the colours of the model's first one"""
    b = bytearray(b)
    _at, off, n = section(b, b"MPLS")
    first = {}
    for at in range(off, off + n, 12):
        key = bytes(b[at:at + 7])
        b[at + 10:at + 12] = first.setdefault(key, bytes(b[at + 10:at + 12]))
    return bytes(b)


def E(test, bug, *edits, **k):
    return dict(test=test, bug=bug, edits=list(edits), **k)


BREAKS = [
    # ---- 2D renderer
    E("REG_016_every_pixel_of_a_sprite", "a mirrored sprite starts at its far edge", (SPR, "        a = end - 1u;\n        b = start ? start - 1u : start;", "        a = end;\n        b = start;")),
    E("REG_016_backdrop_tiles", "a mirrored tile starts at its far edge", (STG, "{ u0 = u1 - 1u; u1 = u ? u - 1u : 0u; }", "{ u0 = u1; u1 = u; }")),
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
    E("REG_037_backdrop_rows", "rows above the backdrop wrap to its bottom", (STG, "t = t < 0 ? t & 7 : t & (int)(bgH - 1u);", "t &= (int)(bgH - 1u);")),
    E("REG_053_short_waves", "strips are cut to the wrong height", (STG, "bgUsed, q, h, t >> 3, t & 7, x0,", "bgUsed, q, h > 7 ? 7 : h, t >> 3, t & 7, x0,")),
    E("REG_038_no_seam", "a colour jump at the backdrop's edge", data=(PACKS + "Z31.PAK", lambda b: (ISO / "Z21.PAK").read_bytes())),
    E("REG_027_panels", "a panel at 1.5", ("dreamcast/game/menus/mn_internal.h", "#define MN_PS1_PANEL MNF(2.0f)", "#define MN_PS1_PANEL MNF(1.5f)")),
    # ---- models
    E("REG_064_every_form", "positions read at half their size", (PM1, "        t[0] = (int32_t)p[0] << tShift;", "        t[0] = (int32_t)p[0] << (tShift - 1u);")),
    E("REG_065_matrix_channels", "matrix channels not read", (PM1, "for (int k = 0; k < 9; k++) r[k] = p0[k];", "for (int k = 0; k < 9; k++) r[k] = (k % 4) ? 0 : 4096;")),
    E("REG_066_last_frame", "the last frame is blended", (PM1, "if ((unsigned)f == nf - 1u || ns == 1u) {", "if (ns == 1u) {")),
    E("REG_085_pose_after_a_blend", "a blended pose stays in the cache", (PM1, "return plBlending() ? s_poseSerial == s_pl.serial : s_poseSerial == 0;", "return true;")),
    E("REG_070_primitives", "a quad's points exchanged", ("tools/ps1/rushconv/model.py", "poly.append((first + i, first + i + 1, first + i + 2, first + i + 3, 4))", "poly.append((first + i, first + i + 1, first + i + 3, first + i + 2, 4))")),
    E("REG_071_folded_quad", "only the first triangle is tested", (LIMB, ".LsecondA:\n    bltz $t8, .LnA\n", ".LsecondA:\n    b .LnA\n"), (LIMB, ".LsecondB:\n    bltz $t8, .LnB\n", ".LsecondB:\n    b .LnB\n")),
    E("REG_072_mixed_bones", "a mixed face uses one bone", (PM1, "const bool mixedPal = (le[13] & 1u) != 0;", "const bool mixedPal = false;")),
    E("REG_073_visible_parts", "all parts are shown", (PM1, "if (vis < s_h.nj && !s_visBits[vis]) continue;", ""), (PM1, "if (!le[12]) continue;", "")),
    E("REG_074_assembly_equals_cpp", "the assembly uses another depth", (LIMB, "    addiu $t4, $t4, 160\n", "    addiu $t4, $t4, 150\n")),
    E("REG_076_size_check", "polygons over 512 pixels are dropped", (LIMB, "    sltiu $v0, $v0, 1020\n", "    sltiu $v0, $v0, 512\n")),
    E("REG_079_facing", "the drawing code leaves its quarter turn out", (PM1, "        mul3x3(rot, ry, br);\n        trans[0]", "        memcpy(rot, br, sizeof(rot));\n        trans[0]")),
    E("REG_079_facing", "a boss makes the quarter turn too", ("dreamcast/game/boss/boss3.c", "            r = 0x8000;\n        else\n            r = 0;", "            r = 0xc000;\n        else\n            r = 0x4000;")),
    E("REG_084_depth_with_the_cache", "the cached pose is drawn nearer", (PM1, "(cf.ot - otBias)", "(cf.ot - (useCachedGtePal ? 6 : 0))")),
    E("REG_075_precision", "a fixed scale leaves four bits of rotation", (BOSS, "return rShift >= 0 ? (v >> rShift) : (v << -rShift);", "return rShift >= 0 ? ((v >> 8 >> rShift) << 8) : ((v >> 8 << 8) << -rShift);")),
    E("REG_078_joints_of_two_models", "the shared table is not calculated again", (BOSS, "if (s_w && mi < s_nmdls && s_w->worldOwner != m) {", "if (false) {")),
    E("REG_082_near_plane", "faces past the camera's plane are dropped", (BOSS, "if (da.near && da.left) splitNear();", "")),
    E("REG_152_hidden_faces", "every face near the camera is clipped", (BOSS, "        if (c0 & c1 & c2 & c3 & (kSides | kBehind)) continue;\n", ""), (BOSS, "            if (out) continue;\n", "")),
    E("REG_150_sky_ramp", "the ramp has 16 colours", data=(PACKS + "BF.PAK", every(b"MTPL", 32, 2, bytes(30)))),
    E("REG_150_eight_bit", "the page is always 4 bits", (BOSS, "blend | (te[1] & 16u) << 3) << 16;", "blend) << 16;")),
    E("REG_151_sky_corners", "a face of the sky is as long as two of its neighbours", data=(PACKS + "B3.PAK", long_edge)),
    E("REG_151_sky_seams", "an edge is cut on one side only", (BOSS, "const unsigned cut = (skyLong(a, b) ? 1u : 0u) | (skyLong(b, c) ? 2u : 0u) | (skyLong(c, a) ? 4u : 0u);", "const unsigned cut = skyLong(a, b) || skyLong(b, c) || skyLong(c, a) ? 7u : 0u;")),
    E("REG_083_depth_steps", "arena depth steps in the small scene", ("ps1/render/cs3d_ps1.cpp", "while (s_depthFine < 7", "while (s_depthFine < 7 && false")),
    # ---- converters and converted data
    E("REG_017_red_green_blue", "red and blue exchanged for sprites", ("tools/ps1/pack_zone_spr.py", "return 0x8000 | (b << 10) | (g << 5) | r", "return 0x8000 | (r << 10) | (g << 5) | b")),
    E("REG_017_card_icon", "red and blue exchanged in the icon", ("tools/ps1/pack_menus.py", "((r >> 3) << 10 | (g >> 3) << 5 | (b >> 3))", "((b >> 3) << 10 | (g >> 3) << 5 | (r >> 3))")),
    E("REG_018_opaque", "opaque black becomes index 0", ("tools/ps1/rushconv/model.py", "out = [0 if not _alpha(p, fmt) else index[_rgb555(p, fmt)] for p in pixels]", "out = [0 if not _alpha(p, fmt) else index[_rgb555(p, fmt)] - 1 for p in pixels]")),
    E("REG_020_tiles", "a tile is copied without its row step", ("tools/ps1/rushconv/stage.py", "new_page[(dy + row) * 256 + dx:(dy + row) * 256 + dx + 8]", "new_page[dy * 256 + dx + row * 8:dy * 256 + dx + row * 8 + 8]")),
    E("REG_023_untwiddle", "rows and columns exchanged", ("tools/ps1/pack_menus.py", "                my |= 1 << (2 * b)\n                mx |= 1 << (2 * b + 1)", "                mx |= 1 << (2 * b)\n                my |= 1 << (2 * b + 1)")),
    E("REG_067_large_positions", "positions cut at 16 units", ("tools/ps1/pack_player.py", "while t_shift < 12 and max_t * (4096 >> t_shift) > 32700.0:", "while False:")),
    E("REG_077_full_width_faces", "the far edge wraps to 0", ("tools/ps1/pack_boss.py", "t = int(round(u * (size - 1)))", "t = int(round(u * size)) % size")),
    E("REG_140_notes", "only the new voice is written", ("ps1/audio/spu.cpp", "(uint16_t)(now - s_keyOnLine[v]) >= 2", "true")),
    E("REG_101_noise", "noise read as unsigned", ("dreamcast/game/sound/snd_drv.c", "if (h->type == 2) v = v * 5 / 2;", "")),
    E("REG_012_stage_sections", "a boss without its colours", data=(PACKS + "Z73.PAK", without(b"CLUT"))),
    E("REG_015_acts", "the gimmick colours on the stage's row", (PM1, "s_gmk.clutY = 506;", "s_gmk.clutY = 497;")),
    E("REG_015_bosses", "a boss page over the sprites", (BOSS, "    448, 768, 832, 448, 512,", "    384, 768, 832, 448, 512,")),
    E("REG_015_menus", "the models' base inside the picture area", (CORE, "pm1SetVramBase(832, 0, 3, 240)", "pm1SetVramBase(832, 0, 3, 250)")),
    E("REG_016_sprite_rectangles", "a picture ends at column 255", data=(PACKS + "Z1SPR.PAK", lambda b: poke(b"STBL", 28 + 12 * struct.unpack_from("<I", b, section(b, b"STBL")[1])[0] + 1, bytes([240]))(b))),
    E("REG_026_semi", "colours without the transparency bit", data=(PACKS + "Z1SPR.PAK", poke(b"SPCL", 2, struct.pack("<H", 0x1234)))),
    E("REG_040_section_headers", "the size is read as data", (CORE, "reinterpret_cast<const uint16_t *>(laya + 4)", "reinterpret_cast<const uint16_t *>(laya)")),
    E("REG_040_converted_maps", "a map without its size", data=(PACKS + "Z11.PAK", poke(b"LAYA", 0, b"\1\0\1\0"))),
    E("REG_068_animations", "a missing animation", data=(PACKS + "SONF.PAK", poke(b"DANI", 4 + 4 * 10, bytes(4)))),
    E("REG_069_missing", "nothing is said", (PM1, "    g_srAnimMissing = g_srAnimMissing + 1;\n", "")),
    E("REG_069_missing", "the bind pose is drawn", (PM1, "    return there(last) ? last : 0;", "    return animId;")),
    E("REG_087_limb_size", "a limb of 70 points", data=(PACKS + "B1.PAK", poke(b"MLIM", 4, struct.pack("<H", 70)))),
    E("REG_087_visibility_data", "a file without the visibility", data=(PACKS + "SONF.PAK", without(b"DVIS"))),
    E("REG_087_cache", "the cache is kept", (PM1, "    invalidatePlayerCache(); /* the joints, the matrices", "    /* the joints, the matrices")),
    E("REG_147_colour", "the animated alpha is not used", (BOSS, "? st->alpha : s_w->modelAlpha", "? 31u : s_w->modelAlpha")),
    E("REG_147_colour", "the animated picture is not used", (BOSS, "st && (st->what & 2u) ? st->tex :", "false ? st->tex :")),
    E("REG_147_scroll", "the texture stands still", (BOSS, "e = st->e;", "")),
    E("REG_147_scroll", "a face over the edge is not cut", (BOSS, "if (over[i]) { cut = true; continue; }", "over[i] = false;")),
    E("REG_121_moving_repeats", "the window repeats twice the texture", (BOSS, "0xe2000000u | (-w & 255u) >> 3", "0xe2000000u | (-w * 2u & 255u) >> 3")),
    E("REG_121_moving_repeats", "the limb's place in the repeat is not asked", (BOSS, "(le16(le + 14) + move.shift)", "(move.shift + 0u)")),
    E("REG_121_limb_run", "the assembly forgets how far a texture has moved", (LIMB, "    sw $t1, 72($a0)\n", "")),
    E("REG_121_moving_repeats", "a face over the edge is not cut", (BOSS, "if (over[i]) { cut = true; continue; }", "over[i] = false;")),
    E("REG_121_moving_repeats", "the window is not taken back", (LIMB, "#define SPENT lui $v0, 0xe200", "#define SPENT move $v0, $ra")),
    E("REG_147_scroll_stored", "the copies are not in the pack", data=(PACKS + "B2.PAK", every(b"MTEX", 12, 1, b"\0"))),
    E("REG_147_scroll_speed", "the runtime does not know the copies", (BOSS, "u1 - 2 >= s * us.size + us.held", "u1 - 2 >= s * us.size + us.size"),
      (BOSS, "v1 - 2 >= t * vs.size + vs.held", "v1 - 2 >= t * vs.size + vs.size"), (BOSS, "        if (moving && (lflags & kLimbTexels)) {", "        if (false) {"), tier="emu", only="z23"),
    E("REG_054_navigator_face", "the face quad is skipped", (SPR, "        if (q->tex >= UI_RES_COUNT) continue;", "        if (q->tex == UI_TEX_FACE || q->tex >= UI_RES_COUNT) continue;")),
    E("REG_054_navigator_pictures", "no palettes for the faces", data=(PACKS + "NAVI_T.PAK", lambda b: b[:2049] + b"\xff" + b[2050:])),
    E("REG_054_navigator_in", "the pictures are never loaded", (CORE, "if (!ps1NaviFromCd(", "if (free > 99 && !ps1NaviFromCd("), tier="emu"),
    E("REG_055_languages", "the Japanese title card is not in the pack", data=(PACKS + "Z5SPR.PAK", lambda b: b.replace(struct.pack("<I", fnv("act__dm_stdm_jpn")), bytes(4)))),
    E("REG_114_boss_talks", "the fights never ask for their talks", ("ps1/game/core.cpp", "boss7_set_talk_hook(bossTalkHook, nullptr);", "")),
    E("REG_114_talk_part", "the talk calls code that is not in memory", ("dreamcast/game/cutscene/cs_talk.c", "    if (mode >= 6 && mode <= 0xf && ps && pm) {", "    cs_anim_free(NULL);\n    if (mode >= 6 && mode <= 0xf && ps && pm) {"), tier="build"),
    E("REG_114_talk_in_a_fight", "the fights never ask for their talks", ("ps1/game/core.cpp", "    if (s_bt.want) bossTalkStart();", "    if (s_bt.want) s_bt.want = 0;"), tier="emu"),
    E("REG_114_talk_in", "what the fight had changed is not put back", ("ps1/game/core.cpp", "    memcpy(b.vars, b.keep, b.keepBytes);\n", ""), tier="emu"),
    E("REG_147_material_sets", "a pack without the animations", data=(PACKS + "B3.PAK", without(b"MANM"))),
    E("REG_148_repeated", "the faces do not cross the repeats", data=(PACKS + "B7.PAK", every(b"MVTX", 12, 8, b"\0"))),
    E("REG_149_own", "a material without light is white", (BOSS, "const uint32_t own = tint15(dif15);\n            if", "const uint32_t own = 0x808080u;\n            if")),
    E("REG_149_own", "the painted colours are not used", (BOSS, "s_paint = (lflags & 2u) != 0 && blink == 0;", "s_paint = false;")),
    E("REG_149_painted", "no limb is marked as painted", data=(PACKS + "B4.PAK", every(b"MLIM", 16, 13, b"\0"))),
    E("REG_028_two", "the two screens of Battle Play small again", ("dreamcast/game/menus/mn_psel.c", "x + MNI(12), MNI(354), MN_PS1_PANEL, 0xf, 0);", "x + MNI(12), MNI(354), MNF(1.25f), 0xf, 0);")),
    E("REG_028_two", "the message box small", ("dreamcast/game/menus/mn_timeselect.c", "MNI(96), MNI(240), MN_PS1_PANEL,", "MNI(96), MNI(240), MNF(1.25f),")),
    E("REG_052_boss_panel", "the panel is not in the pack", data=(PACKS + "BSPR.PAK", lambda b: b.replace(struct.pack("<I", fnv("navi_t_eng")), bytes(4)))),
    E("REG_043_player_effects", "the aura is not in the pack", data=(PACKS + "Z3SPR.PAK", lambda b: b.replace(struct.pack("<I", fnv("act__ac_eff_boost")), bytes(4)))),
    E("REG_100_music_table", "a track past its file", data=(PACKS + "MUSIC.TBL", lambda b: b[:72 + 36] + struct.pack("<I", 1 << 20) + b[72 + 40:])),
    E("REG_103_sound_memory", "the zone bank over the loading picture", ("ps1/audio/spu.hh", "(PS1_SPU_ICON_BASE - PS1_SPU_ZONE_BASE)", "(PS1_SPU_ICON_BASE - PS1_SPU_ZONE_BASE + 0x1000u)")),
    E("REG_130_record_size", "records of 12 bytes", (STG, "off + 16 <= vram->size; off += 16", "off + 12 <= vram->size; off += 12")),
    E("REG_123_polls", "the second port every frame", ("ps1/platform/pad.cpp", "(++m_p2Probe & 31) == 0", "true")),
    # ---- sources
    E("REG_006_boss_work", "no room kept beside the overlay", ("ps1/heapcap.ld", "2K + 32K", "2K")),
    E("REG_019_scratchpad", "a table in the scratchpad", (STG, "s_bgW = 0; /* no", "*(volatile int *)0x1F800000 = 0; s_bgW = 0; /* no")),
    E("REG_032_uploads", "an upload beside the list", (STG, "sr::gpuUploadVram(tmp,", "g_ps1GPU->uploadToVRAM(tmp,")),
    E("REG_032_uploads", "no wait before an upload", ("ps1/gpu_chain.cpp", "    chainWait();\n    g_ps1GPU->uploadToVRAM(data, rect);", "    g_ps1GPU->uploadToVRAM(data, rect);")),
    E("REG_102_hooks", "the interface has no voices", (CORE, "g_ui_hooks.sfx = ", "g_ui_hooks_.sfx = ")),
    E("REG_128_bad_capture", "the list is not checked", ("tools/ps1/headless.sh", "bad --capture", "odd --capture")),
    E("REG_129_limb_switch", "the switch is ignored", ("tools/ps1/mkdisc.sh", 'LIMB_ASM="${LIMB_ASM:-1}"', "LIMB_ASM=1")),
    # ---- the tests that were there before this suite
    E("test_hud_margin", "a margin of 12 lines", (CORE, "kHudY0 = 20,", "kHudY0 = 12,"), fails="REG-039"),
    E("test_same_as_reference", "the solid top is not skipped", ("dreamcast/game/player/dcp_probe.c", "if ((flags & RLVL_Q_SKIP_TOP) && (m->attr[id] & 1)) return 0;", ""), fails="REG-041"),
    E("test_one_texel_a_pixel", "a cut piece takes the whole length", ("ps1/render/ovl2d.hh", "q0 = flip ? hi - end : cur - lo", "q0 = flip ? hi - end : cur - lo + 256"), fails="REG-118"),
    E("test_spu_stream", "the rest of a block is lost between two reads", ("ps1/audio/snd_out_ps1.cpp", "    s.left -= n;\n    if (s.have) {", "    s.left -= n;\n    if (false) {"), fails="REG-090"),
    E("REG_105_note_pitch", "8 samples a period", ("ps1/audio/spu.hh", "PS1_SPU_PSG_OVER     4u", "PS1_SPU_PSG_OVER     1u")),
    E("REG_105_jingle", "a key-off before the key-on", ("ps1/audio/audio_ps1.cpp", "    PS1SpuVoicePlay(voice, j.spuAddr", "    PS1SpuVoiceStop(1u << voice);\n    PS1SpuVoicePlay(voice, j.spuAddr")),
    E("REG_096_position", "the drive's place is not used", ("ps1/audio/xa_music.cpp", "    s_xa.posBase = row;\n", "")),
    E("REG_104_sequencer", "nothing is made up for", ("ps1/audio/snd_out_ps1.cpp", "for (; s_late > 263 + 82; s_late -= 82) n++;", "")),
    E("REG_177_banks", "the bank is made after the list", ("tools/ps1/mkdisc.sh", "        [ -f build/ps1/audio/srb/SYS_SS.SRB ] || python3 -I tools/ps1/sp_bank.py build/ps1/audio/srb/SYS_SS.SRB >/dev/null\n        for SRB", "        for SRB")),
    E("REG_178_packs", "the Special Stages' pack is made only when it is missing", ("tools/ps1/mkdisc.sh", "fresh build/ps1/special/SP.PAK tools/ps1/pack_special.py $BOSS_TOOLS ||", "[ -f build/ps1/special/SP.PAK ] ||")),
    E("REG_131_folder", "the folder has no date", ("tools/ps1/mkdisc.sh", 'date=\\"$DATE\\">/" "$OUT/disc.xml"', '>/" "$OUT/disc.xml"'), tier="build"),
    E("test_music_clock", "the music clock runs too fast", ("ps1/audio/xa_music.cpp", "/ 4u * 100u / 20979u", "/ 4u * 100u / 9000u"), fails="REG-095"),
    E("test_menu_music_is_not", "the menus pause the music themselves", ("ps1/render/mn_ps1.cpp", '#include "render/mn_ps1.hh"', '#include "render/mn_ps1.hh"\nvoid PS1XaPause();'), fails="REG-098"),
    E("test_results_voice", "the results have no voice", (CORE, "g_ui_hooks.voice = uiVoiceHook;", ""), fails="REG-102"),
    E("test_same_pose", "a compact offset is read as bytes", (BOSS, "ro = (uint32_t)le16(ch + 4) << 1;", "ro = (uint32_t)le16(ch + 4);"), fails="REG-064"),
    # ---- sources and tools whose test had no entry yet
    E("REG_033_no_command", "the upload loop waits for the wrong bit", ("ps1/render/loading.cpp", "while (!(stat() & 0x10000000u)) {", "while (!(stat() & (1u << 26))) {")),
    E("REG_089_audio_waits", "a wait without a limit", ("ps1/audio/spu.cpp", "for (uint32_t i = 0; (DMA_CTRL[DMA_SPU].CHCR & (1u << 24)) && i < 0x100000u; i++) {", "while (DMA_CTRL[DMA_SPU].CHCR & (1u << 24)) {")),
    E("REG_093_tables", "one entry of the file table is lost", data=(PACKS + "FILES.TBL", lambda b: b[:4] + struct.pack("<I", struct.unpack_from("<I", b, 4)[0] - 1) + b[8:])),
    E("REG_125_release_holds", "the object engine is not linked", data=("build/ps1/playmenu/srush.elf", lambda b: b.replace(b"\0objects_update\0", b"\0objects_updatX\0"))),
    E("REG_127_old_results", "the old run's files stay", ("tests/ps1/emu/emulib.py", "    shutil.rmtree(folder, ignore_errors=True)\n    folder.mkdir(parents=True)", "    folder.mkdir(parents=True, exist_ok=True)")),
    E("REG_154_cut", "the whole line is dropped", ("tests/ps1/emu/emulib.py", 'l, maxsplit=1) if l.startswith("[PERF]") else [l])]', 'l, maxsplit=1) if False else [l])]')),
    E("REG_170_one_program", "the folder is not taken", ("tests/ps1/emu/emulib.py", "    own_folder()\n    if not os.environ.get(\"REGRESS_NO_BUILD\"):\n        env", "    if not os.environ.get(\"REGRESS_NO_BUILD\"):\n        env")),
    E("REG_127_no_emulator", "a missing emulator is ignored", ("tests/ps1/emu/emulib.py", "    if not HOST.exists():\n        not_run(", "    if not HOST.exists():\n        print(")),
    E("REG_127_known", "an open bug that passes is not reported", ("tests/ps1/reglib.py", "            raise AssertionError(f\"REG-{n:03d} passes now", "            return; raise AssertionError(f\"REG-{n:03d} passes now")),
    # ---- the linked program and the disc (each one builds the release disc)
    E("REG_009_story_state", "the story state lives in the menus' overlay", ("ps1/overlay.ld", "            *pm1.o(.text.menusovl)\n", "            *pm1.o(.text.menusovl)\n            *mn_resident.o(.data .data.* .sdata .sdata.* .bss .bss.* .sbss .sbss.* COMMON)\n"), tier="build"),
    E("REG_010_memory", "16 KiB more in the program", (CORE, "static uint32_t s_demoTicks = 0;", "static uint32_t s_demoTicks = 0; volatile uint8_t g_fill[16384] = {1};"), tier="build"),
    E("REG_011_reviewed", "the core calls a cutscene function", (CORE, "    if (s_isExtraBoss) {\n        if (s_exPauseOpen) {", "    if (s_isExtraBoss) {\n        extern void ps1_cs_release_3d_vram(void) asm(\"ps1_cs_release_3d_vram\"); ps1_cs_release_3d_vram();\n        if (s_exPauseOpen) {"), tier="build"),
    E("REG_050_draw_functions", "the background loader is a stub", (SPR, "    if (idx == s_uiBgCur) return true;\n", "    if (idx >= -1000) return false;\n"), tier="build"),
    E("REG_080_palette", "the colour change is a stub", (BOSS, "void boss_model_set_colors(const BossModelRes *res, u16 diff, u16 amb, u16 emi) {", "void boss_model_set_colors(const BossModelRes *res, u16 diff, u16 amb, u16 emi) {\n    if (amb != 0x12345) return;"), tier="build"),
    E("REG_106_no_input_script", "the release is a measuring build", ("ps1/Makefile", "#define SR_PERF $(PERF)", "#define SR_PERF 1"), tier="build"),
    E("REG_111_named_files", "Blaze's pack for the final boss is not made", ("tools/ps1/mkdisc.sh", ' "BLZF:blz:--stride 5"', ""), tier="build"),
    E("REG_124_no_floating", "a float in the core", (CORE, "    s_camX = sx - 120;", "    s_camX = (int)((float)sx * 0.999f) - 120;"), tier="build"),
    E("REG_125_file_count", "an overlay is not put on the disc", ("tools/ps1/mkdisc.sh", "boss4ovl:BOSS4.OVL ", ""), tier="build"),
    E("REG_126_no_bench", "the bench draws in the release", (CORE, "static void drawPlayerModel(bool boss) {", "__attribute__((noinline)) void benchDraw() { s_camX = s_camX + 1; }\nstatic void drawPlayerModel(bool boss) {\n    benchDraw();"), tier="build"),
    E("REG_131_file_dates", "files carry the time of the build", ("tools/ps1/mkdisc.sh", "DATE=20261130000000", "DATE=$(date +%Y%m%d%H%M%S)"), tier="build"),
    # ---- the running game
    E("REG_001_music", "no memory for the track table", ("dreamcast/game/sound/bgm.c", "    txt = (char *)ps1AudioReadTemp(path, &sz, &mark);", "    txt = 0;"), tier="emu", only="z11/son"),
    E("REG_002_everything", "a full heap refuses", ("ps1/libc.cpp", "    s_spill = on != 0;", "    s_spill = false;"), tier="emu", only="z62/blz"),
    E("REG_003_zone_sounds", "the zone's bank is not sent", ("ps1/audio/snd_out_ps1.cpp", "    const bool ok = sr_cdStream(", "    const bool ok = false && sr_cdStream("), tier="emu", only="z11/son"),
    E("REG_004_soak", "less memory than the pictures need", ("ps1/render/mn_ps1.cpp", "    mnHeapInit(heapBase, heapBytes);", "    mnHeapInit(heapBase, 48u * 1024u);"), tier="emu", build=["playmenudbg", "menusoak"]),
    E("REG_005_113", "the 3D pack stays for the staff roll", ("ps1/render/cs3d_ps1.cpp", "    if (!s_res && !s_pack[0]) return;", "    return;"), tier="emu"),
    E("REG_007_two_3d", "a new work block for each pack", ("ps1/render/cs3d_ps1.cpp", "sr::bossPakResetKeepWork()", "sr::bossPakReset()"), tier="emu"),
    E("REG_013_all_races", "a race has no room beside its arenas", ("ps1/libc.cpp", "    s_spill = on != 0;", "    s_spill = false;"), tier="emu", only="z11"),
    E("REG_014_free_memory", "16 KiB more for each stage", (CORE, "    dcp_set_trig(trig, trig + 8192);", "    g_arena[kArPack].alloc(16384, 64); dcp_set_trig(trig, trig + 8192);"), tier="emu", only="z11/son"),
    E("REG_008_transform", "the sine table still points into the memory of the last scene", (CORE, "        dcp_set_trig(trig, trig + 8192);\n    }\n    /* room()", "        dcp_set_trig(reinterpret_cast<const s16 *>(0x1FFFFFF1), reinterpret_cast<const s16 *>(0x1FFFFFF1));\n    }\n    /* room()"), tier="emu"),
    E("REG_116_same_as_host", "the split line is not there when the players are created", (CORE, "    camera_bind_split(s_hdr);", ""), tier="emu"),
    E("REG_014_special_stages", "each frame waits 100 lines more", (CORE, "    if (s_inSpecial && g_ps1SpecialOps) {\n        InputState in{};", "    if (s_inSpecial && g_ps1SpecialOps) {\n        for (volatile int w = 0; w < 24000; w++) {}\n        InputState in{};"), tier="emu"),
    E("REG_022_list", "a tile is sent as a longer command", (STG, "    p[0] = 0x2C808080u;", "    p[0] = 0x3C808080u;"), tier="emu", only="z11/son|z41/son"),
    E("REG_024_palettes", "the colours are attached before the call that clears them", (STG, "    zonefx_init(nullptr, zone, act);\n    if (lowSlotIsBoss()) s_zfxNumBgPals = 0;   /* a boss act: no 2D background */\n    zonefx_host_palettes(s_zfxMapPal, s_zfxNumBgPals > 0 ? s_zfxBgPals[0] : nullptr, s_zfxNumBgPals);", "    if (lowSlotIsBoss()) s_zfxNumBgPals = 0;   /* a boss act: no 2D background */\n    zonefx_host_palettes(s_zfxMapPal, s_zfxNumBgPals > 0 ? s_zfxBgPals[0] : nullptr, s_zfxNumBgPals);\n    zonefx_init(nullptr, zone, act);"), tier="emu", only="z31/son"),
    E("REG_029_nothing_dropped", "a list of 4,200 words", ("ps1/gpu_chain.cpp", "constexpr unsigned kArenaWords = 7936;", "constexpr unsigned kArenaWords = 4200;"), tier="emu", only="z11/son"),
    E("REG_031_008", "the list goes on in the old memory after a switch", ("ps1/gpu_chain.cpp", "frame's build or a buffer free can overwrite while DMA2 still reads them (DuckStation hung after cutscene\n     * scene changes and the stage load that follows a cutscene, both inside a frame). The frame restarts its list. */\n    chainBegin();", "*/"), ("ps1/gpu_chain.cpp", "    chainBegin();   /* as chainSetExternalArena", "    /* as chainSetExternalArena"), tier="emu"),
    E("REG_034_texture_pages", "the page word names a page of the picture buffers", (SPR, "    return (uint32_t)(x / 64u) | (y", "    return (uint32_t)(x / 64u & 3u) | (y"), tier="emu", only="z11/son"),
    E("REG_036_block_cache", "8 cells for 32", (STG, "s_texNext++ & (kVramSlots - 1)", "s_texNext++ & 7"), tier="emu", only="z11/son"),
    E("REG_044_shields", "the magnet shield is not drawn", (PM1, "    drawMagnet(p, camX, camY, advance);", ""), tier="emu"),
    E("REG_046_colours", "the colour change has no caller", (PM1, "    if (p) dcp_model_palette_shift(p, sh);", ""), tier="emu"),
    E("REG_050_backgrounds", "the background is not loaded", (SPR, "    if (idx == s_uiBgCur) return true;\n", "    if (idx >= -1000) return false;\n"), tier="emu"),
    E("REG_051_characters", "the results' model is not drawn", (CORE, "pm1PlayerDrawResults(pos, scale, ry, jnt, vis, frame, 13);", ""), tier="emu"),
    E("REG_051_characters", "the title card's model is not drawn", (CORE, "pm1PlayerDrawTitleCard(&s_player, eye, at, ax, ay, zoom, ui_titlecard_light_scale(), 13);", ""), tier="emu"),
    E("REG_081_boss_skies", "the sky's faces are not drawn", (BOSS, "    int drawn = 0;\n    const int zToBaseShift", "    if (isSky) return 0;\n    int drawn = 0;\n    const int zToBaseShift"), tier="emu", only="boss 1 son|boss 3 son|boss 5 son"),
    E("REG_094_missing", "the loaders go on without the file", ("ps1/platform/cdread.cpp", "    if (s_fullDisc) sr::discFileMissing(name);\n", ""), tier="emu"),
    E("REG_094_failed_read", "a read that failed three times is given back as failed", ("ps1/platform/cdread.cpp", "            cdFailed(r);\n            fails = 0;", "            return false;"), tier="emu"),
    E("REG_088_lost_answer", "a failed read is not tried again", ("ps1/platform/cdread.cpp", "        slow = true;\n", "        if (r <= 0) return false;\n"), tier="emu"),
    E("REG_179_packets", "runs of 240 words", ("ps1/gpu_chain.hh", "kNodeWords = 16;", "kNodeWords = 240;"), tier="emu", only="z11/son"),
    E("REG_179_extra", "the sky in packets of 253 words", ("ps1/render/bossex_ps1.cpp", "uint32_t w[13];", "uint32_t w[253];"), tier="emu"),
    E("REG_180_skipped", "the place of a sector is not looked at", ("ps1/platform/cdread.cpp", "        if (ahead == 0) {", "        if (true) {"), tier="emu"),
    E("REG_182_damaged", "a damaged sector is counted and kept", ("ps1/platform/cdread.cpp", "            if (crc == want) {", "            if (crc != want) g_srCdBad = g_srCdBad + 1;\n            if (true) {"), tier="emu"),
    E("REG_180_one", "the start reads with the SDK", ("ps1/main.cpp", "    printf(\"SRUSH %s\\n\", SR_STAMP);\n", "    printf(\"SRUSH %s\\n\", SR_STAMP);\n    static uint32_t raw[512];\n    m_cdrom.readSectorsBlocking(16, 1, raw, gpu());\n"), tier="build"),
    E("REG_171_special_stages_played", "the loop over the limbs and the limb's own code share cache lines again", ("ps1/overlay.ld", "            *sp_math.o(.text* .rodata* .data* .sdata*)\n            *sp_limb.o(.text*)\n", "            *sp_limb.o(.text*)\n            *sp_math.o(.text* .rodata* .data* .sdata*)\n"), tier="emu"),
    E("REG_181_music", "nothing starts the music again", ("ps1/audio/xa_music.cpp", "++s_xa.lostWait == 30u", "s_xa.lostWait == 77u"), tier="emu"),
    E("REG_090_dialogue", "a new CD command for each 16 KiB", ("ps1/platform/cdread.cpp", "if (idx + 1 == m_count) pause", "if (idx + 1 == m_count || (idx & 7u) == 7u) pause"), ("ps1/platform/cdread.cpp", "if (s_read.m_got - s_read.m_freed >=", "if (s_read.m_ring && s_read.m_got - s_read.m_freed >="), tier="emu"),
    E("REG_091_load_times", "every read is made twice", ("ps1/platform/cdread.cpp", "        const int r = cdRun(lba, count, dst, slow, kCdWaitHbl * (fails + 1u), poll, ctx);", "        if (!from && !poll) {\n            cdRun(lba, count, dst, slow, kCdWaitHbl, poll, ctx);\n            s_read.m_got = 0;\n        }\n        const int r = cdRun(lba, count, dst, slow, kCdWaitHbl * (fails + 1u), poll, ctx);"), tier="emu", only="z11/son"),
    E("REG_030_boss_lists", "the boss list stays at its small size", (CORE, "if (words > 7424u)\n", "if (words > 99999u)\n"), tier="emu"),
    E("REG_135_black_sky", "the boss list stays at its small size", (CORE, "s_bt.words = words);", "s_bt.words = 2560u);"), tier="emu"),
    E("REG_134_debug_demos", "the table is not found", ("dreamcast/game/demo/demo.c", "\"%s/demotab.bin\"", "\"%s/demotax.bin\""), tier="emu"),
    E("REG_005_113", "a copy of each message", ("dreamcast/game/cutscene/cs_talk.c", "    bpp = tb32(5);\n", "    if (!(p->blob = malloc(128 * 56))) return -1;\n    bpp = tb32(5);\n"), tier="emu"),
    E("REG_136_altitude", "the path file is not found", ("ps1/game/vs_ps1.cpp", "Z11_0.RTP", "Z11_0.RTX"), tier="emu"),
    E("REG_095_results", "the music clock runs too fast", ("ps1/audio/xa_music.cpp", "/ 4u * 100u / 20979u", "/ 4u * 100u / 9000u"), tier="emu"),
    E("REG_096_loop", "the jump is silent for a second", ("ps1/audio/xa_music.cpp", "#define SEAM_HOLD_HBL 200u", "#define SEAM_HOLD_HBL 15734u"), tier="emu"),
    E("REG_097_music", "nothing starts the music again after a read", ("ps1/audio/xa_music.cpp", "        s_xa.resumeAfterRead = true;", ""), tier="emu"),
    E("REG_098_menu_music", "nothing starts the music again after a read", ("ps1/audio/xa_music.cpp", "        s_xa.resumeAfterRead = true;", ""), tier="emu"),
    E("REG_099_layer", "a delayed start keeps the old track's channel", ("ps1/audio/audio_ps1.cpp", "s_baseChannel = pair ? 0u : (uint8_t)channel;", "s_baseChannel = (uint8_t)g_srXaChannel;"), tier="emu"),
    E("REG_106_no_input", "the keys hold Right", (CORE, "        uint16_t pKeys = mute ? 0u : keys;", "        uint16_t pKeys = (uint16_t)(keys | 0x10u);"), tier="emu"),
    E("REG_107_held", "boss acts take no keys until a button", (CORE, "const bool mute = SR_TEST && s_isBoss && !s_userInputSeen;", "const bool mute = s_isBoss;"), tier="emu"),
    E("REG_172_demo_room", "the sound tables take the heap although they have a room of their own", ("ps1/audio/snd_out_ps1.cpp", "size > 4096u && size <= s_bankRoomBytes ? s_bankRoom : ", ""), tier="emu", build=["playmenu", "playmenudbg"]),
    E("REG_109_release_demos", "the recordings are not found", (CORE, "if (demo_start(req.demo, &s_demoInfo) != 0) {", "if (demo_start(req.demo, &s_demoInfo) != 0 || true) {"), tier="emu", build=["playmenu", "playmenudbg"]),
    E("REG_110_right_pack", "an act without a mapping loads Leaf Storm", (CORE, "if ((zone >= 0 && zone <= 6 && act >= 0", "if ((zone >= 0 && zone <= 5 && act >= 0"), tier="emu", only="z71/son"),
    E("REG_112_zone_one", "the menus drop the next stage", ("ps1/render/mn_ps1.cpp", "        s_exitReq = menus_stage_exit(", "        (void)menus_stage_exit("), tier="emu"),
    E("REG_115_extra", "the pause menu is not started", (CORE, "                    ui_extra_pause_open();\n                    s_exPauseOpen = true;", ""), tier="emu"),
    E("REG_121_limb_balls", "a limb's ball is half as large as the limb", (LIMB, "    srl $t4, $t4, 4\n    addiu $t4, $t4, 4           /* r */", "    srl $t4, $t4, 5\n    addiu $t4, $t4, 4           /* r */")),
    E("REG_121_limb_run", "faces near the camera take the painted corners of a limb drawn before", (BOSS, "        s_paint = false; /* (left by the last limb that was not srLimbRun's) */\n        s_before = before;\n", "")),
    E("REG_121_pose_put_off", "the drawing does not make the pose that was put off", (BOSS, "    boss_ps1_pose_now(m);\n\n", "")),
    E("REG_167_rival_blinks", "a hidden rival is drawn", ("dreamcast/game/boss/boss7.c", "if (!m->posed) /* hidden", "if (0) /* hidden")),
    E("REG_120_backdrop_table", "the table is too small for a stage", (STG, "kBgRuns = 2440;", "kBgRuns = 2400;")),
    E("REG_120_backdrop_runs", "the first run of a strip forgets where it begins", (STG, "tex = tex0 + ((tx - start) << 3);", "tex = tex0;")),
    E("REG_119_shield_parts", "clear parts lose their bit", (PM1, "semiTrans ? 0x02808080u : 0x00808080u", "0x00808080u")),
    E("REG_119_120", "each frame waits 100 lines more", (CORE, "        dcp_player_frame(&s_player, pKeys, pPr, pRl);", "        for (volatile int w = 0; w < 24000; w++) {}\n        dcp_player_frame(&s_player, pKeys, pPr, pRl);"), tier="emu", only="z11/son"),
    E("REG_122_speed", "each picture takes longer", ("ps1/game/vs_ps1.cpp", "static void drawPlayer(int view, int who, int camX, int camY) {", "static void drawPlayer(int view, int who, int camX, int camY) {\n    for (volatile int w = 0; w < 24000; w++) {}"), tier="emu", only="z11"),
    E("REG_137_zone_map_freeze", "the face is expanded without its memory", ("dreamcast/game/menus/mn_navi.c", "if (!ps1_mn_file_fits(p, (64u + 56u) * 1024u)) {", "if (0) {"), ("dreamcast/game/menus/mn_navi.c", "if (s_faces.blob && !(w->face.idx = (u8 *)calloc((size_t)s_faces.w * s_faces.h, 1))) {", "w->face.idx = NULL;   /* refused */\n    if (0) {"), ("dreamcast/game/menus/mn_navi.c", "    if (!w->face.idx)\n        w->face.idx = (u8 *)calloc((size_t)w->face.w * w->face.h, 1);\n", ""), ("dreamcast/game/menus/mn_navi.c", "!s_faces.blob || !w->face.idx || f < 0", "!s_faces.blob || f < 0"), tier="emu"),
    E("REG_138_restart", "Restart does not load the act", (CORE, "                restartStage();\n                return;\n", "                ui_stage_restart();\n"), tier="emu"),
    E("REG_139_blaze_layers", "Blaze's own channel is the base", ("ps1/audio/audio_ps1.cpp", "s_baseChannel = pair ? 0u : (uint8_t)channel;", "s_baseChannel = (uint8_t)channel;"), ("ps1/audio/audio_ps1.cpp", "vol1 > vol0 ? 1 : pair ? (channel & 1) : 0;", "vol1 > vol0 ? 1 : 0;"), ("ps1/audio/audio_ps1.cpp", "    if (pair && channel != s_activeLayer) PS1XaSetChannel((uint8_t)s_activeLayer);\n", ""), ("ps1/audio/audio_ps1.cpp", "t1 == t0 ? s_activeLayer : t1 > t0 ? 1 : 0;", "t1 > t0 ? 1 : 0;"), tier="emu"),
    E("REG_168_pack_room", "a pack 8 KiB bigger", data=(PACKS + "BF.PAK", bigger(8192))),
    E("REG_141_blaze", "Blaze's files name Sonic's colours", data=(PACKS + "B2.PAK", sonic_colours)),
    E("REG_056_afterimage", "the second image is drawn where it does not fit", (PM1, "        if (chainRoom() >= m.to - m.from + keep) {", "        if (true) {")),
    E("REG_056_afterimage", "the second image is not drawn", (PM1, "    if (dcp_model_afterimage(p, &ax, &ay, &az))", "    if (0)")),
    E("REG_086_light", "no water colour", (PM1, "    if (p->pf & 0x4000000) return pm1LitTint(water, kPlayerDiff, kPlayerAmb);", "")),
    E("REG_132_effects", "the effects are not drawn", (SPR, "        if (f.spr.res) drawSpr3d(&f.spr, f.x, f.y, f.z, 0);", "        (void)f;")),
    E("REG_132_boss", "the hook is not set", (CORE, "g_boss_hooks.fx3d = ps1SprFx3dSpawn;", "")),
    E("REG_146_final", "no white-out", (BOSS, "    if (mode == 2 && evy > 0) ps1SprMasterBright(100, (int16_t)evy);", "")),
    E("REG_142_defeat", "the lower half is not turned", (BOSS, "right ^ half ^ (unsigned)id", "right ^ (unsigned)id")),
    E("REG_142_defeat", "no flash", (BOSS, "    ps1SprMasterBright(1, (int16_t)boss_brightness());", "")),
    E("REG_143_no_white", "the dial with the white base", ("dreamcast/game/menus/mn_psel.c", "MNI(418), MNI(132), MNF(1.0f), 1 << 2, 0", "MNI(418), MNI(132), MNF(1.0f), 0, 0")),
    E("REG_036_shared_cells", "blocks do not share a cell", (STG, "    if (texGuestIn(pack, id, n)) return;\n", "    g_srBlockMisses++; return;\n")),
    E("REG_038_seam", "the sky repeats", (STG, "if (s_bgW == 32u && zonefx_sky_rows() > 0) {", "if (false) {")),
    E("REG_053_tall_waves", "a strip of the waves ends too early", (STG, "end = sy + (off <= 2 || off >= 6 ? 8 : 8 - off);", "end = sy + 9;"), (STG, "h = 8 - (t & 7);\n                if (q + h > end) h = end - q;", "h = end - q > 8 ? 8 : end - q;\n                if (end - sy == 9) end = sy + 8, q++;")),
    E("REG_058_haze", "the strips forget the row they start at", (STG, "if (off <= 2) dy -= off;", "if (off <= 7) dy -= off;")),
    E("REG_133_backdrop", "a far edge at 256", (STG, "    if (u + nu == 256u || v + nv == 256u) return bgQuadEdge", "    if (false) return bgQuadEdge"), (STG, "    if (u1 > 255u) u1 = 255u;\n    if (v1 > 255u) v1 = 255u;\n", "    u1 &= 255u; v1 &= 255u;\n")),
    E("REG_057_player_in_depth", "the player is drawn flat at his place", (PM1, "    const bool inDepth = !(p->disp_flags & 0x200);", "    const bool inDepth = false;")),
    E("REG_060_hook_parts", "the parts are not named", data=(PACKS + "Z4GMK.PAK", every(b"MLIM", 16, 14, bytes(2)))),
    E("REG_061_crane_parts", "the parts are not named", data=(PACKS + "Z5GMK.PAK", every(b"MLIM", 16, 14, bytes(2)))),
    E("REG_155_stuck", "the sequencer stands still while the disc is read", ("ps1/audio/xa_music.cpp", "    sr_cdSetWaitHook(ps1_sound_sequencer);", ""), tier="emu"),
    E("REG_156_one", "every region with BG0 draws the figure", ("ps1/render/mn_ps1.cpp", "return &g_mn_comp.r[i] == r;", "if (&g_mn_comp.r[i] == r) return true;")),
    E("REG_157_music", "nothing is kept for later", ("ps1/render/mn_ps1.cpp", "    if (!path) {\n        keptClear();", "    if (true) {\n        keptClear();"), tier="emu"),
    E("REG_158_rows", "the balloon as high as before", ("dreamcast/game/menus/mn_navi.c", "actsel == 1 ? 312", "actsel == 1 ? 250"), tier="emu"),
    E("REG_159_light", "no light", ("ps1/render/mn_ps1.cpp", "d.lit = in.nlights == 1;", "d.lit = false;"), tier="emu"),
    E("REG_159_normals", "the directions are not in the file", data=(PACKS + "MN3D.PAK", every(b"MVTX", 12, 10, bytes(2)))),
    E("REG_160_white", "the picture stays as it is", ("ps1/render/mn_ps1.cpp", "sr::loadingCover(0xffffffu);", ";"), tier="emu"),
    E("REG_161_pause", "the counters stay at the top", ("dreamcast/game/menus/mn_zonemap.c", "ZoneMapPause_IsClosed() ? 0 : 2", "0"), tier="emu"),
    E("REG_054_face", "the kept files split the heap", ("ps1/render/mn_ps1.cpp", "mnHeapAllocHigh(n << 11)", "mnHeapAlloc(n << 11)"), tier="emu"),
    E("REG_162_one", "each file is read by itself", ("ps1/render/mn_ps1.cpp", "if (n < kAheadSecs && sec - s_mnNext < 64u) {", "if (false) {"), ("tools/ps1/pack_menus.py", "for key in load_order([k for k, _d in entries]):", "for key in [k for _h, k, _d in hashed]:"), tier="emu"),
    E("REG_163_speed", "every quad is looked at for every list", ("dreamcast/game/menus/mn_core.c", "for (i = first[e][p][o]; i >= 0; i = next[i])", "for (i = MN_MAX_QUADS - 1; i >= 0; i--)\n                        if (i < s_nquads && s_quads[i].engine == e && s_quads[i].prio == p && s_quads[i].oam == o)"), tier="emu"),
    E("REG_164_two_figures", "the full models for two figures", ("ps1/render/mn_ps1.cpp", "(two ? 2 : 0)", "0"), tier="emu"),
    E("REG_164_light_figures", "every point may leave its joint", ("tools/ps1/rushconv/light.py", "or c[1] != tris[n][2][tris[n][1].index(i)][1]", "or False"), tier="build"),
    E("REG_176_music_after", "a read drops the track that waits", ("ps1/audio/xa_music.cpp", "    s_xa.pend = pend;\n}", "}"), tier="emu"),
    E("REG_175_boss_memory", "a block counts with the size of the model that has it, and the first that fits is taken", ("ps1/render/boss_ps1.cpp", "        if (!s->palette) s->palette = palTake(np);\n", "        if (!s->palette) s->palette = palTake(np);\n        if (s->palette) reinterpret_cast<u32 *>(s->palette)[-1] = np;\n"), ("ps1/render/boss_ps1.cpp", "(best == 48u || s_w->palFree[i].cap < s_w->palFree[best].cap)", "best == 48u"), tier="emu", only="z73"),
    E("REG_165_places", "the second pass is not cut where the texel is whole", ("ps1/render/ovl2d.hh", "cut[4] = {p, p, e, e}, off = 99999;", "cut[4] = {p, p, e, e}, off = 0;"), ("ps1/render/ovl2d.hh", "        off = 99999;\n        u = u0 + e * r - o16;", "        off = 0;\n        u = u0 + e * r - o16;")),
    E("REG_165_no_lines", "big pictures drawn once", ("ps1/render/ovl2d.hh", ">= 2048 && area.x1 > area.x0;", ">= 2048 && area.x1 > area.x0 && false;"), tier="emu"),
    E("REG_165_staff_roll_speed", "the staff roll's text drawn twice", ("ps1/render/cs_ps1.cpp", "once ? 0 : 32767", "once ? 32767 : 32767"), tier="emu"),
    E("REG_166_extra_boss_sky", "the sky is not drawn", ("ps1/render/bossex_ps1.cpp", "    drawSky(1000);\n", ""), tier="emu"),
    E("REG_166_extra_boss_vs", "the panel is not drawn", ("ps1/render/bossex_ps1.cpp", "    drawVs(14);\n", ""), tier="emu"),
    E("REG_169_included_assembly", "the build does not know the include", ("ps1/build.mk", "render/limb_win.o: $(ROOT)/ps1/render/limb_hot.S\n", "")),
    E("REG_173_music_last", "the files in the order of the script", ("tools/ps1/mkdisc.sh", "sorted(lines, key=rank)", "lines"), tier="build"),
    E("REG_173_parts", "the members in the order of their hashes", ("tools/ps1/pack_vfs.py", "key=lambda t: load_order(t[1])", "key=lambda t: t[0]"), tier="build"),
    E("REG_173_card", "one sector at a time", (SPR, "    if (!sr_cdStream(first, 16, sr::chainBorrow(16 * 2048), 16, uiBgSink, nullptr)) return false;\n", "    for (unsigned k = 0; k < 16; k++)\n        if (!sr_cdReadBlocking(first + k, 1, g_srSector2k) || !uiBgSink(nullptr, g_srSector2k, k, 1)) return false;\n"), tier="emu"),
    E("REG_174_card_whole", "the act drawn behind the title card", ("ps1/game/core.cpp", "g_srStageHidden = s_hasUi && ui_titlecard_covers();", "g_srStageHidden = false;"), tier="emu"),
    E("REG_144_overlay_parts", "the linker merges the strings", ("ps1/build.mk", "$(ZONES_OVL_OBJS): CPPFLAGS += -fno-merge-constants\n", ""), tier="build", build=["playmenu", "playmenudbg"]),
    E("REG_145_objects", "the places in the texture are not written", data=(PACKS + "Z3GMK.PAK", every(b"MVTX", 12, 8, bytes(2)))),
]


def fnv(s):
    h = 2166136261
    for c in s.encode():
        h = (h ^ c) * 16777619 & 0xFFFFFFFF
    return h
