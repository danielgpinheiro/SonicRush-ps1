#!/bin/bash
# Build the Sonic Rush PlayStation disc from your own ROM dump, in one command.
#
#   tools/ps1/build_disc.sh [--clean-data]
#
# Environment (each optional; the defaults are what a checkout inside the author's workspace has):
#   SR_ROM      your Sonic Rush (Europe) .nds (default ../SonicRush_ROM, beside this repository)
#   NUGGET      a nugget checkout, psyqo's home (default ../SonicRush_nugget, then ../nugget)
#   MKPSXISO    the mkpsxiso binary (default: mkpsxiso on PATH)
#   PSXAVENC    the psxavenc binary (default: psxavenc on PATH)
#   SR_LICENSE  a PlayStation licence file of your own (e.g. the PsyQ SDK's LICENSEA.DAT): written to the disc's licence
#               sectors, which a real console's cold boot checks; without it the disc is unlicensed
#   SR_LOADGIF  an animated GIF for the loading picture (optional; without it a load shows no picture)
# Steps: the prerequisites, the ROM check, the extraction (extract/eur), the Dreamcast port's converters
# (build/dreamcast), the PlayStation converter (build/ps1/packs, build/ps1/audio), the game and the disc (mkdisc.sh).
# The converted data is kept for the next build; --clean-data converts it all again (after an update of the converters).
# Result: build/ps1/disc/SonicRush.bin + .cue. Guide: docs/ps1/build.md.
set -uo pipefail
cd "$(dirname "$0")/../.."
ROOT=$(pwd)
CLEAN=0
while [ $# -gt 0 ]; do
    case "$1" in
    --clean-data) CLEAN=1; shift ;;
    -h|--help) sed -n '2,19p' "$0"; exit 0 ;;
    *) echo "build_disc.sh: unknown option $1 (see --help)" >&2; exit 4 ;;
    esac
done

abspath() { case "$1" in /*) echo "$1" ;; *) echo "$ROOT/$1" ;; esac; }
SR_ROM=$(abspath "${SR_ROM:-../SonicRush_ROM}")
if [ -z "${NUGGET:-}" ]; then NUGGET=../nugget; [ -d ../SonicRush_nugget ] && NUGGET=../SonicRush_nugget; fi
NUGGET=$(abspath "$NUGGET")
export SR_ROM NUGGET
say() { echo "build_disc: $*"; }
miss=0
need() {  # need WHAT HINT TEST...
    local what=$1 hint=$2; shift 2
    if ! "$@" >/dev/null 2>&1; then echo "build_disc: MISSING $what - $hint" >&2; miss=1; fi
}
tool() {  # tool VARIABLE NAME WORKSPACE_COPY
    local v=${!1:-}
    if [ -z "$v" ]; then if [ -x "$3" ]; then v=$3; else v=$(command -v "$2" || true); fi; fi
    [ -n "$v" ] && case "$v" in */*) v=$(abspath "$v") ;; esac
    export "$1=$v"
    need "$2" "install it and put it on PATH, or set $1 to the binary" test -x "$v"
}

# 1. prerequisites
need "the MIPS toolchain (mipsel-none-elf-gcc)" "install it as psyqo's documentation says, and put it on PATH" \
    command -v mipsel-none-elf-gcc
need "nugget at $NUGGET" "git clone https://github.com/pcsx-redux/nugget.git beside this repository, or set NUGGET" \
    test -f "$NUGGET/psyqo/psyqo.mk"
tool MKPSXISO mkpsxiso ../mkpsxiso-2.30-Darwin/bin/mkpsxiso
tool PSXAVENC psxavenc ../../third_party/psxavenc/build/psxavenc
need "python3 (3.9 or newer)" "install Python 3" python3 -c 'import sys; sys.exit(sys.version_info < (3, 9))'
need "NumPy and Pillow for python3" "python3 -m pip install numpy pillow" python3 -I -c 'import numpy, PIL'
for t in cc gcc make git; do need "$t" "install a host C compiler, make and git" command -v $t; done
need "your Sonic Rush ROM at $SR_ROM" "set SR_ROM to your .nds file" test -f "$SR_ROM"
[ $miss = 0 ] || { echo "build_disc: fix the lines above, then run this again (docs/ps1/build.md)" >&2; exit 2; }
if [ -n "${SR_LICENSE:-}" ]; then
    SR_LICENSE=$(abspath "$SR_LICENSE"); export SR_LICENSE
    [ -f "$SR_LICENSE" ] || { echo "build_disc: SR_LICENSE: no file $SR_LICENSE" >&2; exit 2; }
fi

LOGS=build/ps1/logs
mkdir -p "$LOGS"
run() {  # run NAME COMMAND...: the output in a log, its end on a failure
    local log=$LOGS/$1.log; shift
    "$@" >"$log" 2>&1 || { echo "build_disc: failed: $* ($log):" >&2; tail -15 "$log" >&2; exit 5; }
}

# 2. the ROM
say "checking the ROM"
tools/ps1/check_rom.sh "$SR_ROM" >"$LOGS/check_rom.log" 2>&1 || {
    echo "build_disc: this is not the ROM the port expects (Sonic Rush, Europe, ASCP rev 0):" >&2
    tail -5 "$LOGS/check_rom.log" >&2; exit 3; }
[ -f extract/eur/extract.json ] || run extract python3 tools/ps1/extract_rom.py "$SR_ROM" --force

# 3. the data. A stamp is written after each part, so a build that stopped goes on where it was.
STAMPS=build/ps1/stamps
if [ $CLEAN = 1 ]; then
    rm -f "$STAMPS"/*
    rm -rf build/ps1/packs build/ps1/special build/ps1/audio
fi
mkdir -p "$STAMPS"
part() {  # part NAME TEXT COMMAND...
    local name=$1 text=$2; shift 2
    [ -f "$STAMPS/$name" ] && return
    say "$text"
    run "$name" "$@"
    : >"$STAMPS/$name"
}
sounds() {
    mkdir -p build/host && cc -O2 -std=c99 -o build/host/sseqrender tools/dreamcast/audio/sseqrender.c -lm &&
        python3 tools/dreamcast/audio/sdat2dc.py --wav2adpcm "$ROOT/tools/ps1/wav2adpcm" &&
        python3 tools/dreamcast/audio/sfxbank.py && PATH="$ROOT/tools/ps1:$PATH" python3 tools/dreamcast/audio/musictab.py
}
scene_list() {  # the host build of the cutscene code: it names the models of each scene (pack_cs3d.py)
    local undef=""
    [ "$(uname)" = Darwin ] && undef=-Wl,-undefined,dynamic_lookup   # weak symbols that are absent here
    (cd dreamcast/game/cutscene && cc -std=c99 -O2 -w -fwrapv -DCS_HOST $undef -o "$ROOT/build/dreamcast/cutscene/test_cutscene" \
        cs_*.c ../model/model.c test/test_cutscene.c -lm)
}
part sounds "converting the music and the sounds (several minutes)" sounds
part data "converting the stages, sprites, models and tables (a few minutes)" tools/ps1/build_oracle_data.sh
part extra "converting the extra boss" python3 dreamcast/game/boss/tools/bossexdata.py --out "$ROOT/build/dreamcast/boss/extra"
part scenes "listing the 3D scenes" scene_list
part packs "making the PlayStation files (a few minutes)" python3 tools/ps1/rushconv/cli.py all

# 4. the game and the disc
say "compiling the game and mastering the disc (a few minutes the first time)"
run mkdisc tools/ps1/mkdisc.sh playmenu
D=build/ps1/disc
mkdir -p "$D"
rm -f "$D/SonicRush.bin" "$D/SonicRush.cue"
ln build/ps1/playmenu/game.bin "$D/SonicRush.bin" 2>/dev/null || cp build/ps1/playmenu/game.bin "$D/SonicRush.bin"  # a hard link: no second copy
sed 's/"game\.bin"/"SonicRush.bin"/' build/ps1/playmenu/game.cue >"$D/SonicRush.cue"
say "done: $D/SonicRush.bin + SonicRush.cue ($([ -n "${SR_LICENSE:-}" ] && echo licensed || echo "unlicensed: SR_LICENSE is not set"))"
say "$(tail -1 "$LOGS/mkdisc.log" | sed 's/^mkdisc.sh: //')"
