#!/bin/bash
# Scripted-input frame capture on the windowless retail-BIOS DuckStation host (SCPH-101).
#
#   tools/ps1/ds_play.sh --kind playz11dbg [--frames 1800] [--every 60] [--no-build] [--out DIR]
#                        [--input "F:Binding:V" ...] [--script FILE] [--card IMAGE] [--card2 IMAGE] [--analog]
#                        [--cue DISC (instead of the kind's, no build)]
#
# --input / --script lines are "frame:Binding:value" for pad 1 or "frame:pad:Binding:value"
# (Binding = Up Down Left Right Cross Circle Square Triangle L1 R1 L2 R2 Start Select; value 0 or 1).
# --card / --card2: 128 KiB card images (rushcard.py), written by the run; --analog: a DualShock in analog mode.
# --pad2: a digital pad in port 2 (the host has none by default).
# A script file holds one input per line ('#' comments). Frames land in DIR (default build/ps1/<kind>/shots);
# delete them once read (workspace disk-hygiene rule). Never runs while another DuckStation runs.
set -uo pipefail
cd "$(dirname "$0")/../.."
ROOT=$(pwd)
WS=$(cd ../.. && pwd)
KIND=playz11dbg; FRAMES=1800; EVERY=60; NOBUILD=0; OUTDIR=""; INPUTS=()
CUE=""; CARDSET2=(); CARDS=("" ""); PAD=DigitalController
add_input() {
    local s=$1 n
    n=$(awk -F: '{print NF}' <<<"$s")
    if [ "$n" -eq 3 ]; then s="${s%%:*}:1:${s#*:}"; fi
    INPUTS+=(-input "$s")
}
while [ $# -gt 0 ]; do
    case "$1" in
    --kind) KIND=${2:?}; shift 2 ;;
    --frames) FRAMES=${2:?}; shift 2 ;;
    --every) EVERY=${2:?}; shift 2 ;;
    --no-build) NOBUILD=1; shift ;;
    --cue) CUE=$(cd "$(dirname "${2:?}")" && pwd)/$(basename "$2"); NOBUILD=1; shift 2 ;;
    --out) OUTDIR=${2:?}; shift 2 ;;
    --card) CARDS[0]=$(cd "$(dirname "${2:?}")" && pwd)/$(basename "$2"); shift 2 ;;
    --card2) CARDS[1]=$(cd "$(dirname "${2:?}")" && pwd)/$(basename "$2"); shift 2 ;;
    --analog) PAD=AnalogController; shift ;;
    --pad2) CARDSET2=(-setting Pad2/Type=DigitalController); shift ;;
    --input) add_input "${2:?}"; shift 2 ;;
    --script) while IFS= read -r l; do l=${l%%#*}; l=$(tr -d ' \t' <<<"$l"); [ -n "$l" ] && add_input "$l"; done <"${2:?}"; shift 2 ;;
    *) echo "ds_play.sh: unknown option $1" >&2; exit 4 ;;
    esac
done
HOST=$WS/emu/duckstation-gh3-headless/duckstation-regtest
BIOSDIR=$WS/data/bios
for name in DuckStation duckstation-regtest; do
    if pgrep -x "$name" >/dev/null 2>&1; then echo "ds_play.sh: $name is running (another session); NOT RUN" >&2; exit 2; fi
done
BUILD=build/ps1/$KIND
if [ "$NOBUILD" -eq 0 ]; then tools/ps1/mkdisc.sh "$KIND" >/dev/null || exit 2; fi
[ -n "$OUTDIR" ] || OUTDIR=$ROOT/$BUILD/shots
rm -rf "$OUTDIR"; mkdir -p "$OUTDIR"
CARDSET=()
for i in 0 1; do
    if [ -n "${CARDS[$i]}" ]; then
        CARDSET+=(-setting "MemoryCards/Card$((i + 1))Type=Shared" -setting "MemoryCards/Card$((i + 1))Path=${CARDS[$i]}")
    else CARDSET+=(-setting "MemoryCards/Card$((i + 1))Type=None"); fi
done
[ "$PAD" = AnalogController ] && CARDSET+=(-setting Pad1/ForceAnalogOnReset=true)
/usr/bin/timeout $((FRAMES / 20 > 120 ? FRAMES / 20 : 120)) "$HOST" -frames "$FRAMES" -dumpdir "$OUTDIR" \
    -dumpinterval "$EVERY" -renderer Software -console -log Info -setting Main/EmulationSpeed=0 \
    -setting GPU/UseThread=false -setting "BIOS/SearchDirectory=$BIOSDIR" -setting BIOS/PathNTSCU=SCPH101.BIN \
    -setting BIOS/PatchFastBoot=true -setting BIOS/TTYLogging=true "${CARDSET[@]}" \
    -setting "Pad1/Type=$PAD" -setting Display/CropMode=None ${CARDSET2[@]+"${CARDSET2[@]}"} ${INPUTS[@]+"${INPUTS[@]}"} \
    ${DS_SETTINGS:-} "${CUE:-$ROOT/$BUILD/game.cue}" >"$OUTDIR/run.log" 2>&1
ST=$?
grep -a 'I/TTY: SRUSH' "$OUTDIR/run.log" | sed 's/.*I\/TTY: //' | sort | uniq -c | sort -rn | head -25
mv "$OUTDIR"/*/*.png "$OUTDIR"/ 2>/dev/null
echo "ds_play $KIND: exit $ST, $(ls "$OUTDIR"/*.png 2>/dev/null | wc -l | tr -d ' ') frames in $OUTDIR"
[ "$ST" -eq 124 ] && { echo "ds_play.sh: watchdog" >&2; exit 3; }
exit 0
