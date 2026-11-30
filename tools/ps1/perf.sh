#!/bin/bash
# P03 WP2/WP5: the PERF_SPLIT counters over a windowless PCSX-Redux run.
#
#   tools/ps1/perf.sh [--frames N] [--kind K]
#
# Runs headless.sh --perf and prints the post-boot medians of g_srPerf (one row a vertical blank): vertical blanks a
# frame, build lines, the GPU tail, primitives and chain words, stack free and the fiber resumes. 1 vblank a frame and
# no GPU tail is the 60 fps target; the raw rows stay in the run directory's perf.csv.
set -eu
cd "$(dirname "$0")/../.."
FRAMES=520
KIND=release
while [ $# -gt 0 ]; do
    case "$1" in
    --frames) FRAMES=$2; shift 2 ;;
    --kind) KIND=$2; shift 2 ;;
    *) echo "perf.sh: unknown option $1" >&2; exit 4 ;;
    esac
done
OUT=build/ps1/hl/perf-$$
tools/ps1/headless.sh --kind "$KIND" --frames "$FRAMES" --perf --out "$OUT" >/dev/null
python3 - "$OUT/perf.csv" <<'PY'
import csv, statistics, sys
rows = [r for r in csv.DictReader(open(sys.argv[1])) if int(r['frames']) > 0]
if not rows:
    print('perf: no post-boot rows'); sys.exit(1)
def med(k): return statistics.median(int(r[k]) for r in rows)
last = rows[-1]
print(f'perf: {len(rows)} post-boot rows, {last["frames"]} frames; vertical blanks a frame median {med("vsyncs")} '
      f'(max {max(int(r["vsyncs"]) for r in rows)}), build lines {med("build_lines")}, GPU tail {med("gpu_tail")}, '
      f'primitives {med("prims")}, chain words {med("chain_words")}, stack free {last["stack_free"]} of 8192, '
      f'fiber resumes {last["fiber_resumes"]}')
PY
rm -rf "$OUT"
