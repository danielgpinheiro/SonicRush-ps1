#!/bin/bash
# P03 WP5: one windowless PCSX-Redux run that leaves a decoded PNG of a frame.
#
#   tools/ps1/shot.sh [--kind K] [--frames N] [--capture V] [--input FILE] [--out DIR]
#
# A thin wrapper around tools/ps1/headless.sh (the whole runner: portable instance, muted SPU, scripted pads, focus
# check). The raw 320x240 16-bpp frame the emulator hands over is converted by tools/ps1/rawshot.py.
set -eu
cd "$(dirname "$0")/../.."
ARGS=(--capture "${CAPTURE:-420}" --frames "${FRAMES:-460}")
while [ $# -gt 0 ]; do
    case "$1" in
    --kind) ARGS+=(--kind "$2"); shift 2 ;;
    --frames) ARGS+=(--frames "$2"); shift 2 ;;
    --capture) ARGS+=(--capture "$2"); shift 2 ;;
    --input) ARGS+=(--input "$2"); shift 2 ;;
    --out) ARGS+=(--out "$2"); shift 2 ;;
    *) echo "shot.sh: unknown option $1" >&2; exit 4 ;;
    esac
done
OUTIDX=${#ARGS[@]}
CAP=${ARGS[$((OUTIDX - 1))]}
OUT=""
for ((i = 0; i < ${#ARGS[@]}; i++)); do [ "${ARGS[$i]}" = "--out" ] && OUT=${ARGS[$((i + 1))]}; done
[ -n "$OUT" ] || { OUT=build/ps1/hl/shot-$$; ARGS+=(--out "$OUT"); }
exec tools/ps1/headless.sh "${ARGS[@]}" >/dev/null
