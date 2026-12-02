#!/bin/bash
# P03 WP3: master the PCSX-Redux/DuckStation disc for one build kind.
#
#   tools/ps1/mkdisc.sh [release|test|perf|testperf|dbg|testdbg|perfdbg|pakt]
#
# The disc: SYSTEM.CNF (boots SRUSH.EXE; there is no PSX.EXE), FILES.TBL, SRUSH.EXE, TEST.OVL and PAD.BIN.
# FILES.TBL is a fixed 16 KiB file table {FNV-1a path hash, LBA, size} (tools/ps1/filetable.py): a zero placeholder
# goes in the first mkpsxiso pass, the table of the built image replaces it in the second, and a third build must
# carry the same table (nothing moved). PAD.BIN is 1,024 sectors (2 MiB) mastered last: the data track's lead-out is
# that far from TEST.OVL, so a read near the end cannot run past the data track into the lead-out.
#
# Reproducible: fixed dates, no host paths or times inside the image. The EXE's build stamp must match
# build/ps1/<kind>/srbuild.h.
set -eu
cd "$(dirname "$0")/../.."
ROOT=$(pwd)

KIND=${1:-release}
case "$KIND" in
release) FLAGS="" ;;
test) FLAGS="TEST=1" ;;
perf) FLAGS="PERF=1" ;;
testperf) FLAGS="TEST=1 PERF=1" ;;
dbg) FLAGS="DEBUG_OVERLAY=1" ;;
testdbg) FLAGS="TEST=1 DEBUG_OVERLAY=1" ;;
pakt) FLAGS="TEST=1 PAK=1" ;;
bench) FLAGS="STAGE_BENCH=1 STAGE_ASM=1" ;;
model) FLAGS="MODEL_BENCH=1" ;;
modeltest) FLAGS="MODEL_BENCH=1 TEST=1" ;;
boss1) FLAGS="MODEL_BENCH=1 BOSS=1" ;;
bossf) FLAGS="MODEL_BENCH=1 BOSSF=1" ;;
z11m) FLAGS="STAGE_BENCH=1 STAGE_ASM=1 MODEL_BENCH=1 Z11M=1" ;;
z11mlod) FLAGS="STAGE_BENCH=1 STAGE_ASM=1 MODEL_BENCH=1 Z11MLOD=1" ;;
core|corez12|coreblz|coreblz12) FLAGS="CORE=1 TEST=1 STAGE_ASM=1" ;;
playz11|playz12|playblz) FLAGS="CORE=1 MODEL_BENCH=1 STAGE_ASM=1 AUDIO=1" ;;
playz11dbg|playz12dbg|playblzdbg) FLAGS="CORE=1 MODEL_BENCH=1 STAGE_ASM=1 AUDIO=1 DEBUG_OVERLAY=1" ;;
audt) FLAGS="CORE=1 MODEL_BENCH=1 STAGE_ASM=1 AUDIO=1 AUDIO_TEST=1 DEBUG_OVERLAY=1" ;;
benchc) FLAGS="STAGE_BENCH=1 STAGE_ASM=0" ;;
perfdbg) FLAGS="PERF=1 DEBUG_OVERLAY=1" ;;
*) echo "mkdisc.sh: unknown kind $KIND" >&2; exit 4 ;;
esac

OUT=build/ps1/$KIND
BIN_KIND=$KIND
case "$KIND" in
corez12|coreblz|coreblz12) BIN_KIND=core ;;
playz12|playblz) BIN_KIND=playz11 ;;
playz12dbg|playblzdbg) BIN_KIND=playz11dbg ;;
esac
BIN_OUT=build/ps1/$BIN_KIND
ISO=$OUT/iso
mkdir -p "$ISO"

if ! make -s --no-print-directory -C ps1 $FLAGS LIMB_ASM="${LIMB_ASM:-1}" >"$OUT/make.log" 2>&1; then
    echo "mkdisc.sh: build failed:" >&2
    grep -E 'error|Error' -A4 "$OUT/make.log" | head -40 >&2
    exit 1
fi

EXE=$BIN_OUT/srush.ps-exe
OVL=$BIN_OUT/Overlay.testovl
[ -f "$EXE" ] && [ -f "$OVL" ] || { echo "mkdisc.sh: $EXE or $OVL missing" >&2; exit 1; }
if [ "$BIN_OUT" != "$OUT" ]; then
    cp "$BIN_OUT/srush.elf" "$OUT/srush.elf"
    cp "$BIN_OUT/srbuild.h" "$OUT/srbuild.h"
fi

WANT=$(sed -n 's/^#define SR_STAMP "\(.*\)"$/\1/p' "$OUT/srbuild.h")
if ! LC_ALL=C grep -a -q -F "$WANT" "$EXE"; then
    echo "mkdisc.sh: $EXE does not carry the stamp '$WANT' of $OUT/srbuild.h; refusing" >&2
    exit 1
fi

DATE=20261130000000
printf 'BOOT = cdrom:\\SRUSH.EXE;1\r\nTCB = 4\r\nEVENT = 10\r\nSTACK = 801FFF00\r\n' >"$ISO/SYSTEM.CNF"
cp "$EXE" "$ISO/SRUSH.EXE"
cp "$OVL" "$ISO/TEST.OVL"
PAK_LINE=""
if [ "$KIND" = pakt ]; then
    [ -f build/ps1/packs/z11.PAK ] || {
        echo "mkdisc.sh: build/ps1/packs/z11.PAK is missing; run tools/ps1/rushconv/cli.py all" >&2; exit 1; }
    cp build/ps1/packs/z11.PAK "$ISO/Z11.PAK"
    PAK_LINE="<file name=\"Z11.PAK\" type=\"data\" source=\"$ROOT/$ISO/Z11.PAK\" date=\"$DATE\"/>"
fi
if [ "$KIND" = bench ] || [ "$KIND" = benchc ] || [ "$KIND" = z11m ] || [ "$KIND" = z11mlod ]; then
    [ -f build/ps1/packs/BAC.PAK ] || {
        echo "mkdisc.sh: build/ps1/packs/BAC.PAK is missing; run tools/ps1/rushconv/cli.py all" >&2; exit 1; }
    python3 -I tools/ps1/bench_poses.py "$ISO/POSES.BIN"
    BPFLAG=""; [ "$KIND" = z11m ] || [ "$KIND" = z11mlod ] && BPFLAG="--z11-only"
    python3 -I tools/ps1/bench_pack.py $BPFLAG build/ps1/packs build/ps1/packs/BAC.PAK "$ISO/BENCH.PAK" "$ISO/POSES.BIN" >/dev/null
    PAK_LINE="<file name=\"BENCH.PAK\" type=\"data\" source=\"$ROOT/$ISO/BENCH.PAK\" date=\"$DATE\"/>"
fi
if [ "$KIND" = z11m ] || [ "$KIND" = z11mlod ]; then
    [ -f build/ps1/packs/MODELS.PAK ] || { echo "mkdisc.sh: MODELS.PAK missing" >&2; exit 1; }
    ZMOD=son; [ "$KIND" = z11mlod ] && ZMOD=son_lod
    python3 -I tools/ps1/p06_pack.py build/ps1/packs/MODELS.PAK "$ISO/M06.PAK" --model "$ZMOD" \
        --anim "$ROOT/build/dreamcast/models/narc__player_lz7__son.dca:com_walk1:$ZMOD" >/dev/null
    PAK_LINE="$PAK_LINE
<file name=\"M06.PAK\" type=\"data\" source=\"$ROOT/$ISO/M06.PAK\" date=\"$DATE\"/>"
fi
if [ "$KIND" = boss1 ] || [ "$KIND" = bossf ]; then
    [ -f build/ps1/packs/MODELS.PAK ] || { echo "mkdisc.sh: MODELS.PAK missing" >&2; exit 1; }
    if [ "$KIND" = boss1 ]; then
        MODELS="--model son --model bs1_base --model bs1_neck --model bs1_hammer --model bs1_sky"
    else
        MODELS="--model son_lod --model bsf_base --model bsf_body --model bsf_ball --model bsf_sky"
    fi
    python3 -I tools/ps1/p06_pack.py build/ps1/packs/MODELS.PAK "$ISO/M06.PAK" $MODELS >/dev/null
    PAK_LINE="<file name=\"M06.PAK\" type=\"data\" source=\"$ROOT/$ISO/M06.PAK\" date=\"$DATE\"/>"
fi
if [ "$KIND" = core ] || [ "$KIND" = corez12 ] || [ "$KIND" = coreblz ] || [ "$KIND" = coreblz12 ] ||
   [ "$KIND" = playz11 ] || [ "$KIND" = playz12 ] || [ "$KIND" = playblz ] ||
   [ "$KIND" = playz11dbg ] || [ "$KIND" = playz12dbg ] || [ "$KIND" = playblzdbg ] ||
   [ "$KIND" = audt ]; then
    STG_SRC=build/ps1/packs/z11.PAK; STG_NAME=Z11.PAK
    if [ "$KIND" = corez12 ] || [ "$KIND" = coreblz12 ] || [ "$KIND" = playz12 ] || [ "$KIND" = playz12dbg ]; then
        STG_SRC=build/ps1/packs/z12.PAK; STG_NAME=Z12.PAK
    fi
    [ -f "$STG_SRC" ] || { echo "mkdisc.sh: $STG_SRC missing" >&2; exit 1; }
    cp build/dreamcast/player/trig.bin "$ISO/TRIG.BIN"
    cp build/dreamcast/player/physics.bin "$ISO/PHYS.BIN"
    cp "$STG_SRC" "$ISO/$STG_NAME"
    PAK_LINE="<file name=\"TRIG.BIN\" type=\"data\" source=\"$ROOT/$ISO/TRIG.BIN\" date=\"$DATE\"/>
<file name=\"PHYS.BIN\" type=\"data\" source=\"$ROOT/$ISO/PHYS.BIN\" date=\"$DATE\"/>
<file name=\"$STG_NAME\" type=\"data\" source=\"$ROOT/$ISO/$STG_NAME\" date=\"$DATE\"/>"
    if [ "$KIND" = coreblz ] || [ "$KIND" = coreblz12 ]; then
        printf 'BLZ1' >"$ISO/BLZ.TAG"
        PAK_LINE="$PAK_LINE
<file name=\"BLZ.TAG\" type=\"data\" source=\"$ROOT/$ISO/BLZ.TAG\" date=\"$DATE\"/>"
    fi
    if [ "$KIND" = playz11 ] || [ "$KIND" = playz12 ] || [ "$KIND" = playblz ] ||
       [ "$KIND" = playz11dbg ] || [ "$KIND" = playz12dbg ] || [ "$KIND" = playblzdbg ] ||
       [ "$KIND" = audt ]; then
        python3 -I tools/ps1/pack_leafstorm_spr.py "$ISO/LSSPR.PAK" >/dev/null
        PAK_LINE="$PAK_LINE
<file name=\"LSSPR.PAK\" type=\"data\" source=\"$ROOT/$ISO/LSSPR.PAK\" date=\"$DATE\"/>"
    fi
    if [ "$KIND" = playz11 ] || [ "$KIND" = playz12 ] || [ "$KIND" = playz11dbg ] || [ "$KIND" = playz12dbg ] || [ "$KIND" = audt ]; then
        python3 -I tools/ps1/pack_player.py build/ps1/packs/MODELS.PAK "$ISO/M06.PAK" --chara son >/dev/null
        PAK_LINE="$PAK_LINE
<file name=\"M06.PAK\" type=\"data\" source=\"$ROOT/$ISO/M06.PAK\" date=\"$DATE\"/>"
    fi
    if [ "$KIND" = playblz ] || [ "$KIND" = playblzdbg ]; then
        python3 -I tools/ps1/pack_player.py build/ps1/packs/MODELS.PAK "$ISO/BLZ.PAK" --chara blz >/dev/null
        PAK_LINE="$PAK_LINE
<file name=\"BLZ.PAK\" type=\"data\" source=\"$ROOT/$ISO/BLZ.PAK\" date=\"$DATE\"/>"
    fi
    if [ "$KIND" = playz11 ] || [ "$KIND" = playz12 ] || [ "$KIND" = playblz ] ||
       [ "$KIND" = playz11dbg ] || [ "$KIND" = playz12dbg ] || [ "$KIND" = playblzdbg ] ||
       [ "$KIND" = audt ]; then
        cp build/ps1/audio/MUSIC.TBL "$ISO/MUSIC.TBL"
        cp build/dreamcast/audio/disc_music/streams.txt "$ISO/STREAMS.TXT"
        cp build/ps1/audio/srb/CORE.SRB "$ISO/CORE.SRB"
        cp build/ps1/audio/srb/JINGLE.SRB "$ISO/JINGLE.SRB"
        PAK_LINE="$PAK_LINE
<file name=\"MUSIC.TBL\" type=\"data\" source=\"$ROOT/$ISO/MUSIC.TBL\" date=\"$DATE\"/>
<file name=\"STREAMS.TXT\" type=\"data\" source=\"$ROOT/$ISO/STREAMS.TXT\" date=\"$DATE\"/>
<file name=\"CORE.SRB\" type=\"data\" source=\"$ROOT/$ISO/CORE.SRB\" date=\"$DATE\"/>
<file name=\"JINGLE.SRB\" type=\"data\" source=\"$ROOT/$ISO/JINGLE.SRB\" date=\"$DATE\"/>"
        if [ "$KIND" = playblz ] || [ "$KIND" = playblzdbg ]; then
            cp build/ps1/audio/srb/Z_Z1B.SRB "$ISO/Z_Z1B.SRB"
            PAK_LINE="$PAK_LINE
<file name=\"Z_Z1B.SRB\" type=\"data\" source=\"$ROOT/$ISO/Z_Z1B.SRB\" date=\"$DATE\"/>
<file name=\"MUSIC04.XA\" type=\"mixed\" source=\"$ROOT/build/ps1/audio/MUSIC04.XA\" date=\"$DATE\"/>"
        else
            cp build/ps1/audio/srb/Z_Z1S.SRB "$ISO/Z_Z1S.SRB"
            PAK_LINE="$PAK_LINE
<file name=\"Z_Z1S.SRB\" type=\"data\" source=\"$ROOT/$ISO/Z_Z1S.SRB\" date=\"$DATE\"/>
<file name=\"MUSIC05.XA\" type=\"mixed\" source=\"$ROOT/build/ps1/audio/MUSIC05.XA\" date=\"$DATE\"/>"
        fi
        if [ "$KIND" = audt ]; then
            PAK_LINE="$PAK_LINE
<file name=\"MUSIC02.XA\" type=\"mixed\" source=\"$ROOT/build/ps1/audio/MUSIC02.XA\" date=\"$DATE\"/>"
        fi
    fi
fi
if [ "$KIND" = model ]; then
    [ -f build/ps1/packs/MODELS.PAK ] || { echo "mkdisc.sh: MODELS.PAK missing" >&2; exit 1; }
    python3 -I tools/ps1/p06_pack.py build/ps1/packs/MODELS.PAK "$ISO/M06.PAK" --model son \
        --anim "$ROOT/build/dreamcast/models/narc__player_lz7__son.dca:com_walk1:son" >/dev/null
    PAK_LINE="<file name=\"M06.PAK\" type=\"data\" source=\"$ROOT/$ISO/M06.PAK\" date=\"$DATE\"/>"
fi
python3 -I tools/ps1/filetable.py blank "$ISO/FILES.TBL"
python3 - "$ISO/PAD.BIN" <<'PY'
import sys
# 1,024 sectors of a fixed sequence: the data track's lead-out padding
open(sys.argv[1], 'wb').write(bytes(((i * 37 + 11) & 0xFF) for i in range(2048)) * 1024)
PY

cat >"$OUT/disc.xml" <<XML
<?xml version="1.0" encoding="UTF-8"?>
<iso_project image_name="$ROOT/$OUT/game.bin" cue_sheet="$ROOT/$OUT/game.cue">
	<track type="data">
		<identifiers system="PLAYSTATION" application="PLAYSTATION" volume="SONICRUSH" volume_set="SONICRUSH" publisher="SRUSHPS1" data_preparer="MKPSXISO" creation_date="2026113000000000" modification_date="2026113000000000"/>
		<directory_tree>
			<file name="SYSTEM.CNF" type="data" source="$ROOT/$ISO/SYSTEM.CNF" date="$DATE"/>
			<file name="FILES.TBL" type="data" source="$ROOT/$ISO/FILES.TBL" date="$DATE"/>
			<file name="SRUSH.EXE" type="data" source="$ROOT/$ISO/SRUSH.EXE" date="$DATE"/>
			<file name="TEST.OVL" type="data" source="$ROOT/$ISO/TEST.OVL" date="$DATE"/>
			$PAK_LINE
			<file name="PAD.BIN" type="data" source="$ROOT/$ISO/PAD.BIN" date="$DATE"/>
		</directory_tree>
	</track>
</iso_project>
XML

MK=../mkpsxiso-2.30-Darwin/bin/mkpsxiso
"$MK" -y "$OUT/disc.xml" >"$OUT/mkpsxiso.log" 2>&1 || {
    echo "mkdisc.sh: mkpsxiso failed:" >&2; cat "$OUT/mkpsxiso.log" >&2; exit 1; }

# the table of that image, then the image again; the table of the new image must be the one it carries
python3 -I tools/ps1/filetable.py write "$OUT/game.bin" "$ISO/FILES.TBL" 2>"$OUT/filetable.log" || {
    cat "$OUT/filetable.log" >&2; exit 1; }
"$MK" -y "$OUT/disc.xml" >"$OUT/mkpsxiso.log" 2>&1 || {
    echo "mkdisc.sh: mkpsxiso failed:" >&2; cat "$OUT/mkpsxiso.log" >&2; exit 1; }
python3 -I tools/ps1/filetable.py write "$OUT/game.bin" "$OUT/files_check.tbl" 2>/dev/null &&
    cmp -s "$ISO/FILES.TBL" "$OUT/files_check.tbl" || { echo "mkdisc.sh: FILES.TBL moved between passes" >&2; exit 1; }
rm -f "$OUT/files_check.tbl"

echo "mkdisc.sh: $KIND '$WANT', $(stat -f %z "$OUT/game.bin") bytes, sha256 $(shasum -a 256 "$OUT/game.bin" | cut -d' ' -f1)"
