#!/bin/bash
# Run after tools/ps1/mkdisc.sh playblzdbg. Compare the live SPU mix against
# the decoded Dreamcast renders with music playing throughout each capture.
set -euo pipefail
cd "$(dirname "$0")/../.."
ws=$(cd ../.. && pwd)
host="$ws/emu/duckstation-gh3-headless/duckstation-regtest"
cue="$PWD/build/ps1/playblzdbg/game.cue"
source_audio="$PWD/build/dreamcast/audio"
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT

capture() {
    local name=$1
    shift
    if pgrep -x DuckStation >/dev/null || pgrep -x duckstation-regtest >/dev/null; then
        echo "DuckStation is busy" >&2
        exit 2
    fi
    mkdir "$out/$name"
    /usr/bin/timeout 90 "$host" -frames 2200 -dumpdir "$out/$name" -renderer Software \
        -capture "$out/$name.wav" -setting Main/EmulationSpeed=0 \
        -setting "BIOS/SearchDirectory=$ws/data/bios" -setting BIOS/PathNTSCU=SCPH101.BIN \
        -input 500:1:Down:1 -input 1300:1:Down:0 "$@" "$cue" >"$out/$name.log" 2>&1 || {
        tail -20 "$out/$name.log" >&2
        exit 1
    }
}

capture idle
check_effect() {
    local name=$1 button=$2 release=$3 wav=$4
    capture "$name" -input "1850:1:$button:1" -input "$release:1:$button:0"
    "$source_audio/bin/sseqrender" aicadec "$source_audio/sfx/z1b/Game_SE/$wav" "$out/reference.wav"
    echo "$name"
    python3 tools/ps1/check_sfx_mix.py "$out/$name.wav" "$out/idle.wav" "$out/reference.wav"
}
check_effect jump Cross 1870 019_SE_Accel_jump.wav
check_effect boost Square 1890 023_SE_B_Superboast.wav
