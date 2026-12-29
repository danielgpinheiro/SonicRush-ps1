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
playz11|playz12|playblz|playz21|playz22|playz31|playz32|playz41|playz42|playz51|playz52|playz61|playz62|playz71|playz72|playz81|playz82|playz91|playz92|playz13|playz23|playz33|playz43|playz53|playz63|playz73|playzf3|playbex|playmenu)
    FLAGS="CORE=1 MODEL_BENCH=1 STAGE_ASM=1 AUDIO=1" ;;
playz11dbg|playz12dbg|playblzdbg|playz21dbg|playz22dbg|playz31dbg|playz32dbg|playz41dbg|playz42dbg|playz51dbg|playz52dbg|playz61dbg|playz62dbg|playz71dbg|playz72dbg|playz81dbg|playz82dbg|playz91dbg|playz92dbg|playz13dbg|playz23dbg|playz33dbg|playz43dbg|playz53dbg|playz63dbg|playz73dbg|playzf3dbg|playbexdbg|playmenudbg|menusoak)
    FLAGS="CORE=1 MODEL_BENCH=1 STAGE_ASM=1 AUDIO=1 DEBUG_OVERLAY=1" ;;
audt) FLAGS="CORE=1 MODEL_BENCH=1 STAGE_ASM=1 AUDIO=1 AUDIO_TEST=1 DEBUG_OVERLAY=1" ;;
benchc) FLAGS="STAGE_BENCH=1 STAGE_ASM=0" ;;
perfdbg) FLAGS="PERF=1 DEBUG_OVERLAY=1" ;;
*) echo "mkdisc.sh: unknown kind $KIND" >&2; exit 4 ;;
esac

OUT=build/ps1/$KIND
BIN_KIND=$KIND
case "$KIND" in
corez12|coreblz|coreblz12) BIN_KIND=core ;;
playz12|playblz|playz21|playz22|playz31|playz32|playz41|playz42|playz51|playz52|playz61|playz62|playz71|playz72|playz81|playz82|playz91|playz92|playz13|playz23|playz33|playz43|playz53|playz63|playz73|playzf3|playbex|playmenu)
    BIN_KIND=playz11 ;;
playz12dbg|playblzdbg|playz21dbg|playz22dbg|playz31dbg|playz32dbg|playz41dbg|playz42dbg|playz51dbg|playz52dbg|playz61dbg|playz62dbg|playz71dbg|playz72dbg|playz81dbg|playz82dbg|playz91dbg|playz92dbg|playz13dbg|playz23dbg|playz33dbg|playz43dbg|playz53dbg|playz63dbg|playz73dbg|playzf3dbg|playbexdbg|playmenudbg|menusoak)
    BIN_KIND=playz11dbg ;;
esac
BIN_OUT=build/ps1/$BIN_KIND
ISO=$OUT/iso
mkdir -p "$ISO"

if ! make -s -j8 --no-print-directory -C ps1 $FLAGS LIMB_ASM="${LIMB_ASM:-1}" >"$OUT/make.log" 2>&1; then
    echo "mkdisc.sh: build failed:" >&2
    grep -E 'error|Error' -A4 "$OUT/make.log" | head -40 >&2
    exit 1
fi

EXE=$BIN_OUT/srush.ps-exe
OVL=$BIN_OUT/Overlay.testovl
[ -f "$EXE" ] && [ -f "$OVL" ] || { echo "mkdisc.sh: $EXE or $OVL missing" >&2; exit 1; }
if [ "$BIN_OUT" != "$OUT" ]; then
    cp "$BIN_OUT/srush.elf" "$OUT/srush.elf"
    cp "$BIN_OUT/srush.map" "$OUT/srush.map"
    cp "$BIN_OUT/srush.ps-exe" "$OUT/srush.ps-exe"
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
# a pack is made again when one of its converters is newer (REG-178): fresh PACK CONVERTER...
fresh() { local out=$1; shift; [ -f "$out" ] && [ -z "$(find "$@" -newer "$out" 2>/dev/null | head -1)" ]; }
BOSS_TOOLS="tools/ps1/pack_boss.py tools/ps1/rushconv/model.py tools/ps1/sp_matbake.c"
IS_CORE=0; IS_PLAY=0; IS_BOSS=0; IS_MENU=0; PLAY_BLZ=0; STG_ID=z11
case "$KIND" in
playmenu|playmenudbg|menusoak) IS_MENU=1 ;;
core) IS_CORE=1; STG_ID=z11 ;;
corez12) IS_CORE=1; STG_ID=z12 ;;
coreblz) IS_CORE=1; PLAY_BLZ=1; STG_ID=z11 ;;
coreblz12) IS_CORE=1; PLAY_BLZ=1; STG_ID=z12 ;;
playblz|playblzdbg) IS_CORE=1; IS_PLAY=1; PLAY_BLZ=1; STG_ID=z11 ;;
audt) IS_CORE=1; IS_PLAY=1; STG_ID=z11 ;;
playbex|playbexdbg) IS_CORE=1; IS_PLAY=1; IS_BOSS=1; STG_ID=bex ;;
playz13|playz13dbg|playz23|playz23dbg|playz33|playz33dbg|playz43|playz43dbg|playz53|playz53dbg|playz63|playz63dbg|playz73|playz73dbg|playzf3|playzf3dbg)
    IS_CORE=1; IS_PLAY=1; IS_BOSS=1; STG_ID=$(echo "$KIND" | sed 's/^play//; s/dbg$//') ;;
playz*) IS_CORE=1; IS_PLAY=1; STG_ID=$(echo "$KIND" | sed 's/^play//; s/dbg$//') ;;
esac

if [ "$IS_MENU" = 1 ]; then
    [ build/ps1/packs/MNDATA.PAK -nt tools/ps1/pack_menus.py ] && [ -f build/ps1/packs/MN3D.PAK ] && [ build/ps1/packs/MN3D.PAK -nt tools/ps1/rushconv/light.py ] && [ -f build/ps1/audio/srb/SYS.SRB ] || \
        python3 -I tools/ps1/pack_menus.py >/dev/null
    [ -f "$BIN_OUT/Overlay.menusovl" ] || { echo "mkdisc.sh: Overlay.menusovl missing" >&2; exit 1; }
    [ -f "$BIN_OUT/Overlay.zonesovl" ] || { echo "mkdisc.sh: Overlay.zonesovl missing" >&2; exit 1; }
    cp build/dreamcast/player/trig.bin "$ISO/TRIG.BIN"
    cp build/dreamcast/player/physics.bin "$ISO/PHYS.BIN"
    cp "$BIN_OUT/Overlay.menusovl" "$ISO/MENUS.OVL"
    cp "$BIN_OUT/Overlay.zonesovl" "$ISO/ZONES.OVL"
    cp build/ps1/packs/MNDATA.PAK "$ISO/MNDATA.PAK"
    cp build/ps1/packs/MN3D.PAK "$ISO/MN3D.PAK"
    cp build/ps1/packs/z11.PAK "$ISO/Z11.PAK"
    [ -f build/ps1/packs/Z1SPR.PAK ] || python3 -I tools/ps1/pack_zone_spr.py build/ps1/packs/Z1SPR.PAK --zone 1 >/dev/null
    [ -f build/ps1/packs/Z1GMK.PAK ] || python3 -I tools/ps1/pack_zone_gmk.py build/ps1/packs/MODELS.PAK build/ps1/packs/Z1GMK.PAK --zone 1 >/dev/null
    cp build/ps1/packs/Z1SPR.PAK "$ISO/Z1SPR.PAK"
    cp build/ps1/packs/Z1GMK.PAK "$ISO/Z1GMK.PAK"
    python3 -I tools/ps1/pack_player.py build/ps1/packs/MODELS.PAK "$ISO/M06.PAK" --chara son --stride 3 >/dev/null
    cp build/ps1/audio/MUSIC.TBL "$ISO/MUSIC.TBL"
    cp build/dreamcast/audio/disc_music/streams.txt "$ISO/STREAMS.TXT"
    cp build/ps1/audio/srb/CORE.SRB "$ISO/CORE.SRB"
    cp build/ps1/audio/srb/JINGLE.SRB "$ISO/JINGLE.SRB"
    cp build/ps1/audio/srb/SYS.SRB "$ISO/SYS.SRB"
    cp build/ps1/audio/srb/Z_Z1S.SRB "$ISO/Z_Z1S.SRB"
    PAK_LINE="<file name=\"TRIG.BIN\" type=\"data\" source=\"$ROOT/$ISO/TRIG.BIN\" date=\"$DATE\"/>
<file name=\"PHYS.BIN\" type=\"data\" source=\"$ROOT/$ISO/PHYS.BIN\" date=\"$DATE\"/>
<file name=\"MENUS.OVL\" type=\"data\" source=\"$ROOT/$ISO/MENUS.OVL\" date=\"$DATE\"/>
<file name=\"ZONES.OVL\" type=\"data\" source=\"$ROOT/$ISO/ZONES.OVL\" date=\"$DATE\"/>
<file name=\"MNDATA.PAK\" type=\"data\" source=\"$ROOT/$ISO/MNDATA.PAK\" date=\"$DATE\"/>
<file name=\"MN3D.PAK\" type=\"data\" source=\"$ROOT/$ISO/MN3D.PAK\" date=\"$DATE\"/>
<file name=\"Z11.PAK\" type=\"data\" source=\"$ROOT/$ISO/Z11.PAK\" date=\"$DATE\"/>
<file name=\"Z1SPR.PAK\" type=\"data\" source=\"$ROOT/$ISO/Z1SPR.PAK\" date=\"$DATE\"/>
<file name=\"Z1GMK.PAK\" type=\"data\" source=\"$ROOT/$ISO/Z1GMK.PAK\" date=\"$DATE\"/>
<file name=\"M06.PAK\" type=\"data\" source=\"$ROOT/$ISO/M06.PAK\" date=\"$DATE\"/>
<file name=\"MUSIC.TBL\" type=\"data\" source=\"$ROOT/$ISO/MUSIC.TBL\" date=\"$DATE\"/>
<file name=\"STREAMS.TXT\" type=\"data\" source=\"$ROOT/$ISO/STREAMS.TXT\" date=\"$DATE\"/>
<file name=\"CORE.SRB\" type=\"data\" source=\"$ROOT/$ISO/CORE.SRB\" date=\"$DATE\"/>
<file name=\"JINGLE.SRB\" type=\"data\" source=\"$ROOT/$ISO/JINGLE.SRB\" date=\"$DATE\"/>
<file name=\"SYS.SRB\" type=\"data\" source=\"$ROOT/$ISO/SYS.SRB\" date=\"$DATE\"/>
<file name=\"Z_Z1S.SRB\" type=\"data\" source=\"$ROOT/$ISO/Z_Z1S.SRB\" date=\"$DATE\"/>"
    if [ "$KIND" = menusoak ]; then
        printf 'SOAK' >"$ISO/SOAK.TAG"
        PAK_LINE="$PAK_LINE
<file name=\"SOAK.TAG\" type=\"data\" source=\"$ROOT/$ISO/SOAK.TAG\" date=\"$DATE\"/>
<file name=\"MUSIC05.XA\" type=\"mixed\" source=\"$ROOT/build/ps1/audio/MUSIC05.XA\" date=\"$DATE\"/>
<file name=\"MUSIC07.XA\" type=\"mixed\" source=\"$ROOT/build/ps1/audio/MUSIC07.XA\" date=\"$DATE\"/>
<file name=\"MUSIC08.XA\" type=\"mixed\" source=\"$ROOT/build/ps1/audio/MUSIC08.XA\" date=\"$DATE\"/>"
    elif [ "$KIND" = playmenupart ]; then   # (zone 1 only; playmenudbg is the full disc + debug overlay)
        cp build/ps1/packs/z12.PAK "$ISO/Z12.PAK"
        cp build/ps1/packs/z13.PAK "$ISO/Z13.PAK"
        cp "$BIN_OUT/Overlay.boss1ovl" "$ISO/BOSS1.OVL"
        [ -f build/ps1/packs/B1.PAK ] || python3 -I tools/ps1/pack_boss.py --boss z13 --out build/ps1/packs/B1.PAK >/dev/null
        [ -f build/ps1/packs/BSPR.PAK ] || python3 -I tools/ps1/pack_zone_spr.py build/ps1/packs/BSPR.PAK --zone boss >/dev/null
        cp build/ps1/packs/B1.PAK "$ISO/B1.PAK"
        cp build/ps1/packs/BSPR.PAK "$ISO/BSPR.PAK"
        python3 -I tools/ps1/pack_player.py build/ps1/packs/MODELS.PAK "$ISO/BLZ.PAK" --chara blz --stride 3 >/dev/null
        cp build/ps1/audio/srb/SYS_A06.SRB "$ISO/SYS_A06.SRB"
        cp build/ps1/audio/srb/SYS_A07.SRB "$ISO/SYS_A07.SRB"
        cp build/ps1/audio/srb/Z_Z1B.SRB "$ISO/Z_Z1B.SRB"
        cp build/ps1/audio/srb/Z_Z1ES.SRB "$ISO/Z_Z1ES.SRB"
        PAK_LINE="$PAK_LINE
<file name=\"Z12.PAK\" type=\"data\" source=\"$ROOT/$ISO/Z12.PAK\" date=\"$DATE\"/>
<file name=\"Z13.PAK\" type=\"data\" source=\"$ROOT/$ISO/Z13.PAK\" date=\"$DATE\"/>
<file name=\"BOSS1.OVL\" type=\"data\" source=\"$ROOT/$ISO/BOSS1.OVL\" date=\"$DATE\"/>
<file name=\"B1.PAK\" type=\"data\" source=\"$ROOT/$ISO/B1.PAK\" date=\"$DATE\"/>
<file name=\"BSPR.PAK\" type=\"data\" source=\"$ROOT/$ISO/BSPR.PAK\" date=\"$DATE\"/>
<file name=\"BLZ.PAK\" type=\"data\" source=\"$ROOT/$ISO/BLZ.PAK\" date=\"$DATE\"/>
<file name=\"SYS_A06.SRB\" type=\"data\" source=\"$ROOT/$ISO/SYS_A06.SRB\" date=\"$DATE\"/>
<file name=\"SYS_A07.SRB\" type=\"data\" source=\"$ROOT/$ISO/SYS_A07.SRB\" date=\"$DATE\"/>
<file name=\"Z_Z1B.SRB\" type=\"data\" source=\"$ROOT/$ISO/Z_Z1B.SRB\" date=\"$DATE\"/>
<file name=\"Z_Z1ES.SRB\" type=\"data\" source=\"$ROOT/$ISO/Z_Z1ES.SRB\" date=\"$DATE\"/>
<file name=\"MUSIC02.XA\" type=\"mixed\" source=\"$ROOT/build/ps1/audio/MUSIC02.XA\" date=\"$DATE\"/>
<file name=\"MUSIC05.XA\" type=\"mixed\" source=\"$ROOT/build/ps1/audio/MUSIC05.XA\" date=\"$DATE\"/>
<file name=\"MUSIC06.XA\" type=\"mixed\" source=\"$ROOT/build/ps1/audio/MUSIC06.XA\" date=\"$DATE\"/>
<file name=\"MUSIC07.XA\" type=\"mixed\" source=\"$ROOT/build/ps1/audio/MUSIC07.XA\" date=\"$DATE\"/>
<file name=\"MUSIC08.XA\" type=\"mixed\" source=\"$ROOT/build/ps1/audio/MUSIC08.XA\" date=\"$DATE\"/>
<file name=\"MUSIC09.XA\" type=\"mixed\" source=\"$ROOT/build/ps1/audio/MUSIC09.XA\" date=\"$DATE\"/>
<file name=\"MUSIC10.XA\" type=\"mixed\" source=\"$ROOT/build/ps1/audio/MUSIC10.XA\" date=\"$DATE\"/>"
    else
        # playmenu: complete all-zones + all-bosses + all-12-XA front-end disc!
        python3 -I tools/ps1/pack_player.py build/ps1/packs/MODELS.PAK "$ISO/BLZ.PAK" --chara blz --stride 3 >/dev/null
        PAK_LINE="$PAK_LINE
<file name=\"BLZ.PAK\" type=\"data\" source=\"$ROOT/$ISO/BLZ.PAK\" date=\"$DATE\"/>"
        # bosses 7 and F: the same player packs their own discs use (all animations / fewer key frames);
        # the final boss needs about 41 KiB of Pack room after the packs, which Blaze leaves only at stride 5
        for PP in "SON7:son:--all-anims --stride 4" "BLZ7:blz:--all-anims --stride 4" "SONF:son:--stride 4" "BLZF:blz:--stride 5"; do
            IFS=: read -r P_NAME P_CHR P_OPT <<<"$PP"
            python3 -I tools/ps1/pack_player.py build/ps1/packs/MODELS.PAK "$ISO/$P_NAME.PAK" --chara "$P_CHR" $P_OPT >/dev/null
            PAK_LINE="$PAK_LINE
<file name=\"$P_NAME.PAK\" type=\"data\" source=\"$ROOT/$ISO/$P_NAME.PAK\" date=\"$DATE\"/>"
        done
        for OVL_PAIR in boss1ovl:BOSS1.OVL boss2ovl:BOSS2.OVL boss3ovl:BOSS3.OVL boss4ovl:BOSS4.OVL boss6ovl:BOSS6.OVL boss7ovl:BOSS7.OVL bossfovl:BOSSF.OVL bossexovl:BOSSEX.OVL; do
            SRC_OVL=${OVL_PAIR%%:*}; DST_OVL=${OVL_PAIR#*:}
            cp "$BIN_OUT/Overlay.$SRC_OVL" "$ISO/$DST_OVL"
            PAK_LINE="$PAK_LINE
<file name=\"$DST_OVL\" type=\"data\" source=\"$ROOT/$ISO/$DST_OVL\" date=\"$DATE\"/>"
        done
        for ZN in 2 3 4 5 6 7; do
            [ -f "build/ps1/packs/Z${ZN}SPR.PAK" ] || python3 -I tools/ps1/pack_zone_spr.py "build/ps1/packs/Z${ZN}SPR.PAK" --zone "$ZN" >/dev/null
            [ -f "build/ps1/packs/Z${ZN}GMK.PAK" ] || python3 -I tools/ps1/pack_zone_gmk.py build/ps1/packs/MODELS.PAK "build/ps1/packs/Z${ZN}GMK.PAK" --zone "$ZN" >/dev/null
            cp "build/ps1/packs/Z${ZN}SPR.PAK" "$ISO/Z${ZN}SPR.PAK"
            cp "build/ps1/packs/Z${ZN}GMK.PAK" "$ISO/Z${ZN}GMK.PAK"
            PAK_LINE="$PAK_LINE
<file name=\"Z${ZN}SPR.PAK\" type=\"data\" source=\"$ROOT/$ISO/Z${ZN}SPR.PAK\" date=\"$DATE\"/>
<file name=\"Z${ZN}GMK.PAK\" type=\"data\" source=\"$ROOT/$ISO/Z${ZN}GMK.PAK\" date=\"$DATE\"/>"
        done
        [ -f build/ps1/packs/BSPR.PAK ] || python3 -I tools/ps1/pack_zone_spr.py build/ps1/packs/BSPR.PAK --zone boss >/dev/null
        cp build/ps1/packs/BSPR.PAK "$ISO/BSPR.PAK"
        PAK_LINE="$PAK_LINE
<file name=\"BSPR.PAK\" type=\"data\" source=\"$ROOT/$ISO/BSPR.PAK\" date=\"$DATE\"/>"
        for C in t c; do        # the navigator of the boss fights
            N=NAVI_$(echo $C | tr 'a-z' 'A-Z').PAK
            [ -f "build/ps1/packs/$N" ] || python3 -I tools/ps1/pack_navi.py "build/ps1/packs/$N" --chara $C >/dev/null
            cp "build/ps1/packs/$N" "$ISO/$N"
            PAK_LINE="$PAK_LINE
<file name=\"$N\" type=\"data\" source=\"$ROOT/$ISO/$N\" date=\"$DATE\"/>"
        done
        for STG in z12 z13 z21 z22 z23 z31 z32 z33 z41 z42 z43 z51 z52 z53 z61 z62 z63 z71 z72 z73 z81 z82 zf3 z91 z92; do
            UP=$(echo "${STG}.PAK" | tr 'a-z' 'A-Z')
            cp "build/ps1/packs/${STG}.PAK" "$ISO/$UP"
            PAK_LINE="$PAK_LINE
<file name=\"$UP\" type=\"data\" source=\"$ROOT/$ISO/$UP\" date=\"$DATE\"/>"
        done
        for BPAIR in z13:B1.PAK z23:B2.PAK z33:B3.PAK z43:B4.PAK z53:B5.PAK z63:B6.PAK z73:B7.PAK zf3:BF.PAK bex:BEX.PAK; do
            BID=${BPAIR%%:*}; BPAK=${BPAIR#*:}
            fresh "build/ps1/packs/$BPAK" $BOSS_TOOLS || python3 -I tools/ps1/pack_boss.py --boss "$BID" --out "build/ps1/packs/$BPAK" >/dev/null
            cp "build/ps1/packs/$BPAK" "$ISO/$BPAK"
            PAK_LINE="$PAK_LINE
<file name=\"$BPAK\" type=\"data\" source=\"$ROOT/$ISO/$BPAK\" date=\"$DATE\"/>"
        done
        # (made here too: the list below takes the banks that exist, and the first build of a clone has none yet)
        [ -f build/ps1/audio/srb/SYS_SS.SRB ] || python3 -I tools/ps1/sp_bank.py build/ps1/audio/srb/SYS_SS.SRB >/dev/null
        for SRB in build/ps1/audio/srb/*.SRB; do
            BN=$(basename "$SRB")
            case "$BN" in CORE.SRB|JINGLE.SRB|SYS.SRB|Z_Z1S.SRB) continue ;; esac
            cp "$SRB" "$ISO/$BN"
            PAK_LINE="$PAK_LINE
<file name=\"$BN\" type=\"data\" source=\"$ROOT/$ISO/$BN\" date=\"$DATE\"/>"
        done
        for XA in MUSIC01.XA MUSIC02.XA MUSIC03.XA MUSIC04.XA MUSIC05.XA MUSIC06.XA MUSIC07.XA MUSIC08.XA MUSIC09.XA MUSIC10.XA MUSIC11.XA MUSIC12.XA; do
            PAK_LINE="$PAK_LINE
<file name=\"$XA\" type=\"mixed\" source=\"$ROOT/build/ps1/audio/$XA\" date=\"$DATE\"/>"
        done
        # P17 Battle Play: both characters in one pack, the battle's sprites per zone, the Vs CPU's racing lines
        python3 -I tools/ps1/pack_player.py build/ps1/packs/MODELS.PAK "$ISO/BATTLE.PAK" --chara vs --stride 4 >/dev/null
        PAK_LINE="$PAK_LINE
<file name=\"BATTLE.PAK\" type=\"data\" source=\"$ROOT/$ISO/BATTLE.PAK\" date=\"$DATE\"/>"
        for ZN in 1 2 3 4 5 6 7; do
            [ -f "build/ps1/packs/V${ZN}SPR.PAK" ] || python3 -I tools/ps1/pack_zone_spr.py "build/ps1/packs/V${ZN}SPR.PAK" --zone "$ZN" --vs >/dev/null
            cp "build/ps1/packs/V${ZN}SPR.PAK" "$ISO/V${ZN}SPR.PAK"
            PAK_LINE="$PAK_LINE
<file name=\"V${ZN}SPR.PAK\" type=\"data\" source=\"$ROOT/$ISO/V${ZN}SPR.PAK\" date=\"$DATE\"/>"
        done
        fresh build/ps1/packs/routes/Z72_1.RTP tools/ps1/pack_vsroute.py dreamcast/game/vs/routes || python3 -I tools/ps1/pack_vsroute.py dreamcast/game/vs/routes build/ps1/packs/routes >/dev/null
        python3 -I tools/ps1/pack_vsroute.py --tag build/dreamcast/menus/font8.bin build/ps1/packs/routes/CPU.TAG
        for RT in build/ps1/packs/routes/*.RTP; do
            RN=$(basename "$RT")
            cat "$RT" build/ps1/packs/routes/CPU.TAG > "$ISO/$RN"
            PAK_LINE="$PAK_LINE
<file name=\"$RN\" type=\"data\" source=\"$ROOT/$ISO/$RN\" date=\"$DATE\"/>"
        done
        # attract demos (dreamcast/game/demo): the DS table and its recorded key files (core.cpp ps1_file_load)
        cp build/dreamcast/demo/demotab.bin "$ISO/DEMOTAB.BIN"
        PAK_LINE="$PAK_LINE
<file name=\"DEMOTAB.BIN\" type=\"data\" source=\"$ROOT/$ISO/DEMOTAB.BIN\" date=\"$DATE\"/>"
        for K in build/dreamcast/demo/key/key*.bin; do
            KN=$(basename "$K" | tr 'a-z' 'A-Z')
            cp "$K" "$ISO/$KN"
            PAK_LINE="$PAK_LINE
<file name=\"$KN\" type=\"data\" source=\"$ROOT/$ISO/$KN\" date=\"$DATE\"/>"
        done
        # Keep root ISO directory <= 1 sector (<= 6 entries) so retail SCPH-101 BIOS always finds SYSTEM.CNF!
        PAK_LINE="<dir name=\"DATA\">
$PAK_LINE
</dir>"
    fi
fi

if [ "$IS_CORE" = 1 ] && [ "$IS_BOSS" = 1 ]; then
    cp build/dreamcast/player/trig.bin "$ISO/TRIG.BIN"
    cp build/dreamcast/player/physics.bin "$ISO/PHYS.BIN"
    PAK_LINE="<file name=\"TRIG.BIN\" type=\"data\" source=\"$ROOT/$ISO/TRIG.BIN\" date=\"$DATE\"/>
<file name=\"PHYS.BIN\" type=\"data\" source=\"$ROOT/$ISO/PHYS.BIN\" date=\"$DATE\"/>"

    case "$STG_ID" in
    z13) B_OVL=boss1ovl; B_OVL_NAME=BOSS1.OVL; B_PAK=B1.PAK; B_SRB=Z_Z1ES.SRB; XA1=MUSIC02.XA; XA2=MUSIC06.XA ;;
    z23) B_OVL=boss2ovl; B_OVL_NAME=BOSS2.OVL; B_PAK=B2.PAK; B_SRB=Z_Z2ES.SRB; XA1=MUSIC02.XA; XA2=MUSIC06.XA ;;
    z33) B_OVL=boss3ovl; B_OVL_NAME=BOSS3.OVL; B_PAK=B3.PAK; B_SRB=Z_Z3ES.SRB; XA1=MUSIC03.XA; XA2=MUSIC07.XA ;;
    z43) B_OVL=boss4ovl; B_OVL_NAME=BOSS4.OVL; B_PAK=B4.PAK; B_SRB=Z_Z4ES.SRB; XA1=MUSIC03.XA; XA2=MUSIC07.XA ;;
    z53) B_OVL=boss1ovl; B_OVL_NAME=BOSS1.OVL; B_PAK=B5.PAK; B_SRB=Z_Z5ES.SRB; XA1=MUSIC03.XA; XA2=MUSIC07.XA ;;
    z63) B_OVL=boss6ovl; B_OVL_NAME=BOSS6.OVL; B_PAK=B6.PAK; B_SRB=Z_Z6ES.SRB; XA1=MUSIC03.XA; XA2=MUSIC07.XA ;;
    z73) B_OVL=boss7ovl; B_OVL_NAME=BOSS7.OVL; B_PAK=B7.PAK; B_SRB=Z_Z7ES.SRB; XA1=MUSIC04.XA; XA2=MUSIC08.XA ;;
    zf3) B_OVL=bossfovl; B_OVL_NAME=BOSSF.OVL; B_PAK=BF.PAK; B_SRB=Z_ZFES.SRB; XA1=MUSIC01.XA; XA2=MUSIC06.XA ;;
    bex) B_OVL=bossexovl; B_OVL_NAME=BOSSEX.OVL; B_PAK=BEX.PAK; B_SRB=Z_ZE.SRB; XA1=MUSIC03.XA; XA2=MUSIC06.XA ;;
    esac

    [ -f "$BIN_OUT/Overlay.$B_OVL" ] || { echo "mkdisc.sh: Overlay.$B_OVL missing" >&2; exit 1; }
    fresh "build/ps1/packs/$B_PAK" $BOSS_TOOLS || python3 -I tools/ps1/pack_boss.py --boss "$STG_ID" --out "build/ps1/packs/$B_PAK" >/dev/null
    [ -f "build/ps1/packs/BSPR.PAK" ] || python3 -I tools/ps1/pack_zone_spr.py build/ps1/packs/BSPR.PAK --zone boss >/dev/null

    cp "$BIN_OUT/Overlay.$B_OVL" "$ISO/$B_OVL_NAME"
    cp "build/ps1/packs/$B_PAK" "$ISO/$B_PAK"
    cp "build/ps1/packs/BSPR.PAK" "$ISO/BSPR.PAK"
    PAK_LINE="$PAK_LINE
<file name=\"$B_OVL_NAME\" type=\"data\" source=\"$ROOT/$ISO/$B_OVL_NAME\" date=\"$DATE\"/>
<file name=\"$B_PAK\" type=\"data\" source=\"$ROOT/$ISO/$B_PAK\" date=\"$DATE\"/>
<file name=\"BSPR.PAK\" type=\"data\" source=\"$ROOT/$ISO/BSPR.PAK\" date=\"$DATE\"/>"

    if [ "$STG_ID" != bex ]; then
        STG_NAME=$(echo "${STG_ID}.PAK" | tr 'a-z' 'A-Z')
        cp "build/ps1/packs/${STG_ID}.PAK" "$ISO/$STG_NAME"
        if [ "$STG_ID" = z73 ]; then
            python3 -I tools/ps1/pack_player.py build/ps1/packs/MODELS.PAK "$ISO/M06.PAK" --chara son --all-anims --stride 4 >/dev/null
        elif [ "$STG_ID" = zf3 ]; then
            python3 -I tools/ps1/pack_player.py build/ps1/packs/MODELS.PAK "$ISO/M06.PAK" --chara son --stride 4 >/dev/null
        else
            python3 -I tools/ps1/pack_player.py build/ps1/packs/MODELS.PAK "$ISO/M06.PAK" --chara son --stride 3 >/dev/null
        fi
        PAK_LINE="$PAK_LINE
<file name=\"$STG_NAME\" type=\"data\" source=\"$ROOT/$ISO/$STG_NAME\" date=\"$DATE\"/>
<file name=\"M06.PAK\" type=\"data\" source=\"$ROOT/$ISO/M06.PAK\" date=\"$DATE\"/>"
    fi

    cp build/ps1/audio/MUSIC.TBL "$ISO/MUSIC.TBL"
    cp build/dreamcast/audio/disc_music/streams.txt "$ISO/STREAMS.TXT"
    cp build/ps1/audio/srb/CORE.SRB "$ISO/CORE.SRB"
    cp build/ps1/audio/srb/JINGLE.SRB "$ISO/JINGLE.SRB"
    cp "build/ps1/audio/srb/$B_SRB" "$ISO/$B_SRB"
    PAK_LINE="$PAK_LINE
<file name=\"MUSIC.TBL\" type=\"data\" source=\"$ROOT/$ISO/MUSIC.TBL\" date=\"$DATE\"/>
<file name=\"STREAMS.TXT\" type=\"data\" source=\"$ROOT/$ISO/STREAMS.TXT\" date=\"$DATE\"/>
<file name=\"CORE.SRB\" type=\"data\" source=\"$ROOT/$ISO/CORE.SRB\" date=\"$DATE\"/>
<file name=\"JINGLE.SRB\" type=\"data\" source=\"$ROOT/$ISO/JINGLE.SRB\" date=\"$DATE\"/>
<file name=\"$B_SRB\" type=\"data\" source=\"$ROOT/$ISO/$B_SRB\" date=\"$DATE\"/>
<file name=\"$XA1\" type=\"mixed\" source=\"$ROOT/build/ps1/audio/$XA1\" date=\"$DATE\"/>
<file name=\"$XA2\" type=\"mixed\" source=\"$ROOT/build/ps1/audio/$XA2\" date=\"$DATE\"/>"
fi

if [ "$IS_CORE" = 1 ] && [ "$IS_BOSS" = 0 ]; then
    STG_SRC="build/ps1/packs/${STG_ID}.PAK"
    STG_NAME=$(echo "${STG_ID}.PAK" | tr 'a-z' 'A-Z')
    [ -f "$STG_SRC" ] || { echo "mkdisc.sh: $STG_SRC missing" >&2; exit 1; }
    cp build/dreamcast/player/trig.bin "$ISO/TRIG.BIN"
    cp build/dreamcast/player/physics.bin "$ISO/PHYS.BIN"
    cp "$STG_SRC" "$ISO/$STG_NAME"
    PAK_LINE="<file name=\"TRIG.BIN\" type=\"data\" source=\"$ROOT/$ISO/TRIG.BIN\" date=\"$DATE\"/>
<file name=\"PHYS.BIN\" type=\"data\" source=\"$ROOT/$ISO/PHYS.BIN\" date=\"$DATE\"/>
<file name=\"$STG_NAME\" type=\"data\" source=\"$ROOT/$ISO/$STG_NAME\" date=\"$DATE\"/>"
    if [ "$IS_PLAY" = 0 ] && [ "$PLAY_BLZ" = 1 ]; then
        printf 'BLZ1' >"$ISO/BLZ.TAG"
        PAK_LINE="$PAK_LINE
<file name=\"BLZ.TAG\" type=\"data\" source=\"$ROOT/$ISO/BLZ.TAG\" date=\"$DATE\"/>"
    fi
    if [ "$IS_PLAY" = 1 ]; then
        ZOVL=$BIN_OUT/Overlay.zonesovl
        [ -f "$ZOVL" ] || { echo "mkdisc.sh: $ZOVL missing" >&2; exit 1; }
        cp "$ZOVL" "$ISO/ZONES.OVL"
        PAK_LINE="$PAK_LINE
<file name=\"ZONES.OVL\" type=\"data\" source=\"$ROOT/$ISO/ZONES.OVL\" date=\"$DATE\"/>"

        # Map stage id -> logical zone asset index (1..7)
        case "$STG_ID" in
        z11|z12|z81) ZN=1 ;;
        z21|z22)     ZN=2 ;;
        z31|z32|z82) ZN=3 ;;
        z41|z42|z91) ZN=4 ;;
        z51|z52|z92) ZN=5 ;;
        z61|z62)     ZN=6 ;;
        z71|z72)     ZN=7 ;;
        *) ZN=1 ;;
        esac

        SPR_PAK="build/ps1/packs/Z${ZN}SPR.PAK"
        GMK_PAK="build/ps1/packs/Z${ZN}GMK.PAK"
        [ -f "$SPR_PAK" ] || python3 -I tools/ps1/pack_zone_spr.py "$SPR_PAK" --zone "$ZN" >/dev/null
        [ -f "$GMK_PAK" ] || python3 -I tools/ps1/pack_zone_gmk.py build/ps1/packs/MODELS.PAK "$GMK_PAK" --zone "$ZN" >/dev/null
        cp "$SPR_PAK" "$ISO/Z${ZN}SPR.PAK"
        cp "$GMK_PAK" "$ISO/Z${ZN}GMK.PAK"
        PAK_LINE="$PAK_LINE
<file name=\"Z${ZN}SPR.PAK\" type=\"data\" source=\"$ROOT/$ISO/Z${ZN}SPR.PAK\" date=\"$DATE\"/>
<file name=\"Z${ZN}GMK.PAK\" type=\"data\" source=\"$ROOT/$ISO/Z${ZN}GMK.PAK\" date=\"$DATE\"/>"

        if [ "$PLAY_BLZ" = 1 ]; then
            python3 -I tools/ps1/pack_player.py build/ps1/packs/MODELS.PAK "$ISO/BLZ.PAK" --chara blz --stride 3 >/dev/null
            PAK_LINE="$PAK_LINE
<file name=\"BLZ.PAK\" type=\"data\" source=\"$ROOT/$ISO/BLZ.PAK\" date=\"$DATE\"/>"
        else
            python3 -I tools/ps1/pack_player.py build/ps1/packs/MODELS.PAK "$ISO/M06.PAK" --chara son --stride 3 >/dev/null
            PAK_LINE="$PAK_LINE
<file name=\"M06.PAK\" type=\"data\" source=\"$ROOT/$ISO/M06.PAK\" date=\"$DATE\"/>"
        fi

        cp build/ps1/audio/MUSIC.TBL "$ISO/MUSIC.TBL"
        cp build/dreamcast/audio/disc_music/streams.txt "$ISO/STREAMS.TXT"
        cp build/ps1/audio/srb/CORE.SRB "$ISO/CORE.SRB"
        cp build/ps1/audio/srb/JINGLE.SRB "$ISO/JINGLE.SRB"
        PAK_LINE="$PAK_LINE
<file name=\"MUSIC.TBL\" type=\"data\" source=\"$ROOT/$ISO/MUSIC.TBL\" date=\"$DATE\"/>
<file name=\"STREAMS.TXT\" type=\"data\" source=\"$ROOT/$ISO/STREAMS.TXT\" date=\"$DATE\"/>
<file name=\"CORE.SRB\" type=\"data\" source=\"$ROOT/$ISO/CORE.SRB\" date=\"$DATE\"/>
<file name=\"JINGLE.SRB\" type=\"data\" source=\"$ROOT/$ISO/JINGLE.SRB\" date=\"$DATE\"/>"

        CHAR_TAG=S; [ "$PLAY_BLZ" = 1 ] && CHAR_TAG=B
        SRB_NAME="Z_Z${ZN}${CHAR_TAG}.SRB"
        cp "build/ps1/audio/srb/$SRB_NAME" "$ISO/$SRB_NAME"
        case "${ZN}${CHAR_TAG}" in
        1S|6S|6B) XA_FILE=MUSIC05.XA ;;
        1B|4S|4B|5S|5B|7S) XA_FILE=MUSIC04.XA ;;
        2S) XA_FILE=MUSIC02.XA ;;
        2B|3S|3B) XA_FILE=MUSIC01.XA ;;
        7B) XA_FILE=MUSIC03.XA ;;
        *) XA_FILE=MUSIC05.XA ;;
        esac
        PAK_LINE="$PAK_LINE
<file name=\"$SRB_NAME\" type=\"data\" source=\"$ROOT/$ISO/$SRB_NAME\" date=\"$DATE\"/>
<file name=\"$XA_FILE\" type=\"mixed\" source=\"$ROOT/build/ps1/audio/$XA_FILE\" date=\"$DATE\"/>"
        if [ "$KIND" = audt ] && [ "$XA_FILE" != MUSIC02.XA ]; then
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
# Test aid: SRDEBUG="autoclear=600" tools/ps1/mkdisc.sh <kind> puts SRDEBUG.TXT on a debug/test disc (core.cpp)
if [ -n "${SRDEBUG:-}" ]; then
    case "$KIND" in *dbg|test|core*|menusoak) ;; *) echo "mkdisc.sh: SRDEBUG is for debug/test kinds" >&2; exit 4 ;; esac
    printf '%s\n' $SRDEBUG >"$ISO/SRDEBUG.TXT"
    DBG_LINE="<file name=\"SRDEBUG.TXT\" type=\"data\" source=\"$ROOT/$ISO/SRDEBUG.TXT\" date=\"$DATE\"/>"
    case "$PAK_LINE" in
    "<dir name=\"DATA\">"*) PAK_LINE="${PAK_LINE%</dir>}$DBG_LINE
</dir>" ;;
    *) PAK_LINE="$PAK_LINE
$DBG_LINE" ;;
    esac
fi
# Title-card / results backgrounds (DC ui/ui_bg.c), loaded when the card or the tally starts (ps1_spr.cpp)
if [ "$IS_CORE" = 1 ] || [ "$IS_MENU" = 1 ]; then
    [ -f build/ps1/packs/UIBG.BIN ] || python3 -I tools/ps1/pack_uibg.py build/ps1/packs/UIBG.BIN >/dev/null
    cp build/ps1/packs/UIBG.BIN "$ISO/UIBG.BIN"
    UIBG_LINE="<file name=\"UIBG.BIN\" type=\"data\" source=\"$ROOT/$ISO/UIBG.BIN\" date=\"$DATE\"/>"
    case "$PAK_LINE" in
    "<dir name=\"DATA\">"*) PAK_LINE="${PAK_LINE%</dir>}$UIBG_LINE
</dir>" ;;
    *) PAK_LINE="$PAK_LINE
$UIBG_LINE" ;;
    esac
fi
# P15 story cutscenes: CUTSCENE.OVL + CS.PAK (tools/ps1/pack_vfs.py: cutscene data + the cutscene sprites as PS1 pages)
if [ "$IS_MENU" = 1 ]; then
    [ -f "$BIN_OUT/Overlay.cutsceneovl" ] || { echo "mkdisc.sh: Overlay.cutsceneovl missing" >&2; exit 1; }
    [ build/ps1/packs/CS.PAK -nt tools/ps1/pack_vfs.py ] || python3 -I tools/ps1/pack_vfs.py build/ps1/packs/CS.PAK \
        --dir build/dreamcast/cutscene cutscene --exclude preview \
        --sprites build/dreamcast/cutscene/sprites.txt build/dreamcast/sprites/bac cssp \
        --music build/dreamcast/audio/disc_music/streams.txt >/dev/null
    cp "$BIN_OUT/Overlay.cutsceneovl" "$ISO/CUTSCENE.OVL"
    cp build/ps1/packs/CS.PAK "$ISO/CS.PAK"
    CS_LINE="<file name=\"CUTSCENE.OVL\" type=\"data\" source=\"$ROOT/$ISO/CUTSCENE.OVL\" date=\"$DATE\"/>
<file name=\"CS.PAK\" type=\"data\" source=\"$ROOT/$ISO/CS.PAK\" date=\"$DATE\"/>"
    # the 3D scenes' packs in one file (tools/ps1/pack_cs3d.py: PlayerDemo PD<NN>_<S>.PAK, TransformDemo TR<N>.PAK)
    fresh build/ps1/packs/cs3d/CS3D.BIN tools/ps1/pack_cs3d.py $BOSS_TOOLS || python3 -I tools/ps1/pack_cs3d.py build/ps1/packs/cs3d >/dev/null
    cp build/ps1/packs/cs3d/CS3D.BIN "$ISO/CS3D.BIN"
    CS_LINE="$CS_LINE
<file name=\"CS3D.BIN\" type=\"data\" source=\"$ROOT/$ISO/CS3D.BIN\" date=\"$DATE\"/>"
    # the cutscenes' own sound banks (cs_snd_bank: sys_aNN; SYS_A06/07 are listed only on the zone-1 disc)
    for B in A02 A03 A04 A06 A07 A08 A09 A10 A11 A12 A13 A14 A15; do
        [ -f "build/ps1/audio/srb/SYS_$B.SRB" ] || continue
        grep -q "name=\"SYS_$B.SRB\"" <<<"$PAK_LINE" && continue
        cp "build/ps1/audio/srb/SYS_$B.SRB" "$ISO/SYS_$B.SRB"
        CS_LINE="$CS_LINE
<file name=\"SYS_$B.SRB\" type=\"data\" source=\"$ROOT/$ISO/SYS_$B.SRB\" date=\"$DATE\"/>"
    done
    # P13 Special Stages: SPECIAL.OVL, SP.PAK (tools/ps1/pack_special.py), their sound bank
    [ -f "$BIN_OUT/Overlay.specialovl" ] || { echo "mkdisc.sh: Overlay.specialovl missing" >&2; exit 1; }
    fresh build/ps1/special/SP.PAK tools/ps1/pack_special.py $BOSS_TOOLS || python3 -I tools/ps1/pack_special.py build/ps1/special >/dev/null
    [ -f build/ps1/audio/srb/SYS_SS.SRB ] || python3 -I tools/ps1/sp_bank.py build/ps1/audio/srb/SYS_SS.SRB >/dev/null
    cp "$BIN_OUT/Overlay.specialovl" "$ISO/SPECIAL.OVL"
    cp build/ps1/special/SP.PAK "$ISO/SP.PAK"
    for F in SPECIAL.OVL SP.PAK; do
        CS_LINE="$CS_LINE
<file name=\"$F\" type=\"data\" source=\"$ROOT/$ISO/$F\" date=\"$DATE\"/>"
    done
    case "$PAK_LINE" in
    "<dir name=\"DATA\">"*) PAK_LINE="${PAK_LINE%</dir>}$CS_LINE
</dir>" ;;
    *) PAK_LINE="$PAK_LINE
$CS_LINE" ;;
    esac
fi
# P16b / P16c: the loading picture (the user's GIF, outside the repository) and the build stamp
if [ "$IS_CORE" = 1 ] || [ "$IS_MENU" = 1 ] || [ "$IS_BOSS" = 1 ]; then
    python3 -I tools/ps1/gen_version.py "$ISO/VERSION.TXT" "$ROOT" >/dev/null
    AID_LINE="<file name=\"VERSION.TXT\" type=\"data\" source=\"$ROOT/$ISO/VERSION.TXT\" date=\"$DATE\"/>"
    LOADGIF=${SR_LOADGIF:-"$ROOT/../../data/media/Memcard icons/sonic-rush-loading.gif"}
    if [ "${SR_LOADICON:-1}" = 0 ]; then : # test aid: a disc without the picture, to compare load times
    elif [ -f "$LOADGIF" ]; then
        python3 -I tools/ps1/pack_loadicon.py "$LOADGIF" "$ISO/LOADICON.BIN" >/dev/null
        AID_LINE="$AID_LINE
<file name=\"LOADICON.BIN\" type=\"data\" source=\"$ROOT/$ISO/LOADICON.BIN\" date=\"$DATE\"/>"
    else echo "mkdisc.sh: $LOADGIF missing: no loading picture on this disc" >&2; fi
    case "$PAK_LINE" in
    "<dir name=\"DATA\">"*) PAK_LINE="${PAK_LINE%</dir>}$AID_LINE
</dir>" ;;
    *) PAK_LINE="$PAK_LINE
$AID_LINE" ;;
    esac
fi
# The 3D boss runtime (overlay.ld's shared region): boss acts, 3D cutscenes, Special Stages
if [ "$IS_BOSS" = 1 ] || [ "$IS_MENU" = 1 ]; then
    [ -s "$BIN_OUT/Overlay.bossrtovl" ] || { echo "mkdisc.sh: Overlay.bossrtovl missing" >&2; exit 1; }
    cp "$BIN_OUT/Overlay.bossrtovl" "$ISO/BOSSRT.OVL"
    RT_LINE="<file name=\"BOSSRT.OVL\" type=\"data\" source=\"$ROOT/$ISO/BOSSRT.OVL\" date=\"$DATE\"/>"
    case "$PAK_LINE" in
    "<dir name=\"DATA\">"*) PAK_LINE="${PAK_LINE%</dir>}$RT_LINE
</dir>" ;;
    *) PAK_LINE="$PAK_LINE
$RT_LINE" ;;
    esac
fi
python3 -I tools/ps1/filetable.py blank "$ISO/FILES.TBL"
python3 - "$ISO/PAD.BIN" <<'PY'
import sys
# 1,024 sectors of a fixed sequence: the data track's lead-out padding
open(sys.argv[1], 'wb').write(bytes(((i * 37 + 11) & 0xFF) for i in range(2048)) * 1024)
PY

LIC_LINE=""     # a licence file of the owner's, for a console's cold boot (never in the repository)
[ -z "${SR_LICENSE:-}" ] || LIC_LINE="<license file=\"$SR_LICENSE\"/>
		"
cat >"$OUT/disc.xml" <<XML
<?xml version="1.0" encoding="UTF-8"?>
<iso_project image_name="$ROOT/$OUT/game.bin" cue_sheet="$ROOT/$OUT/game.cue">
	<track type="data">
		<identifiers system="PLAYSTATION" application="PLAYSTATION" volume="SONICRUSH" volume_set="SONICRUSH" publisher="SRUSHPS1" data_preparer="MKPSXISO" creation_date="2026113000000000" modification_date="2026113000000000"/>
		$LIC_LINE<directory_tree>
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

# a folder without a date gets the clock of the build (REG-131)
sed "s/<dir name=\"DATA\">/<dir name=\"DATA\" date=\"$DATE\">/" "$OUT/disc.xml" >"$OUT/disc.xml.tmp" && mv "$OUT/disc.xml.tmp" "$OUT/disc.xml"

# The order of the files is their place on the disc, and a seek across the music (190,000 sectors) costs 40 vblanks: what
# every start reads comes first, what the cutscenes read is together, the music (type "mixed", played but never loaded) last (REG-173)
python3 - "$OUT/disc.xml" <<'PY'
import re, sys
p = sys.argv[1]
xml = open(p).read()
m = re.search(r'(<dir name="DATA"[^>]*>\n?)(.*?)(</dir>)', xml, re.S)
if m:
    lines = [x for x in m[2].split("\n") if x.strip()]
    first = ("VERSION.TXT", "LOADICON.BIN", "SRDEBUG.TXT", "UIBG.BIN")
    scenes = ("CUTSCENE.OVL", "SYS_A", "CS3D.BIN", "CS.PAK")    # (CS.PAK is 60 MB: what a scene reads is at its start)

    def rank(x):
        name = re.search('name="([^"]+)"', x)[1]
        if name in first:
            return 0
        if 'type="mixed"' in x:
            return 9
        return next((2 + i for i, f in enumerate(scenes) if name.startswith(f)), 1)
    open(p, "w").write(xml[:m.start(2)] + "\n".join(sorted(lines, key=rank)) + "\n" + xml[m.start(3):])
PY

MK=${MKPSXISO:-../mkpsxiso-2.30-Darwin/bin/mkpsxiso}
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

echo "mkdisc.sh: $KIND '$WANT', $(wc -c <"$OUT/game.bin" | tr -d ' ') bytes, sha256 $({ shasum -a 256 "$OUT/game.bin" 2>/dev/null || sha256sum "$OUT/game.bin"; } | cut -d' ' -f1)"
