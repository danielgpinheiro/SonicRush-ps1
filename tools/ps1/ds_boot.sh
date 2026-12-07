#!/bin/bash
# Second opinion (P03 WP5): boot the disc through the retail SCPH-101 BIOS in DuckStation, with no window.
#
#   tools/ps1/ds_boot.sh [--kind release|test|perf|dbg|...] [--frames N] [--no-build] [--fastboot] [--keep]
#
# Runs the workspace's windowless DuckStation host (emu/duckstation-gh3-headless/duckstation-regtest: stock emulation
# core, software renderer, null audio, no window) — never the DuckStation application, and never while either is
# already running (another session's run). Evidence: the host's RAM export at the end (the boot words and the counter
# block, read through nm) and frame dumps (PNG); the frontmost application is sampled every second.
# Checks: boot done, every P03 test passed (pass 0x7f, fail 0), 1 vertical blank a frame after the boot, stack guard
# clear and the TEST.OVL call's return word.
set -uo pipefail
cd "$(dirname "$0")/../.."
ROOT=$(pwd)
WS=$(cd ../.. && pwd)
KIND=release; FRAMES=1200; NOBUILD=0; FAST=false; KEEP=0; EXPECT=0x7f
while [ $# -gt 0 ]; do
    case "$1" in
    --kind) KIND=${2:?}; shift 2 ;;
    --frames) FRAMES=${2:?}; shift 2 ;;
    --no-build) NOBUILD=1; shift ;;
    --fastboot) FAST=true; shift ;;
    --keep) KEEP=1; shift ;;
    *) echo "ds_boot.sh: unknown option $1" >&2; exit 4 ;;
    esac
done
HOST=$WS/emu/duckstation-gh3-headless/duckstation-regtest
BIOSDIR=$WS/data/bios
[ -x "$HOST" ] || { echo "ds_boot.sh: no $HOST" >&2; exit 2; }
[ -f "$BIOSDIR/SCPH101.BIN" ] || { echo "ds_boot.sh: no $BIOSDIR/SCPH101.BIN" >&2; exit 2; }
for name in DuckStation duckstation-regtest; do
    if pgrep -x "$name" >/dev/null 2>&1; then echo "ds_boot.sh: $name is running (another session); NOT RUN" >&2; exit 2; fi
done
BUILD=build/ps1/$KIND
[ "$KIND" = pakt ] && EXPECT=0xff
if [ "$NOBUILD" -eq 0 ]; then tools/ps1/mkdisc.sh "$KIND" >/dev/null || exit 2; fi
OUT=$ROOT/$BUILD/ds
[ -d "$OUT" ] && rm -r "$OUT"
mkdir -p "$OUT"

frontmost() { /usr/bin/osascript -l JavaScript -e 'ObjC.import("AppKit"); ObjC.unwrap($.NSWorkspace.sharedWorkspace.frontmostApplication.localizedName)' 2>/dev/null || echo unknown; }
echo "before $(frontmost)" >"$OUT/focus.log"
/usr/bin/timeout $((FRAMES / 20 > 120 ? FRAMES / 20 : 120)) "$HOST" -frames "$FRAMES" -dumpdir "$OUT" -dumpinterval $((FRAMES - 2)) -renderer Software \
    -console -log Info -setting Main/EmulationSpeed=0 -setting GPU/UseThread=false \
    -setting "BIOS/SearchDirectory=$BIOSDIR" -setting BIOS/PathNTSCU=SCPH101.BIN -setting "BIOS/PatchFastBoot=$FAST" \
    -setting BIOS/TTYLogging=true -setting "MemoryCards/Card1Type=None" -setting "MemoryCards/Card2Type=None" \
    ${DS_SETTINGS:-} "$ROOT/$BUILD/game.cue" >"$OUT/run.log" 2>&1 &
PID=$!
trap 'kill "$PID" 2>/dev/null' INT TERM
ticks=0
while kill -0 "$PID" 2>/dev/null; do
    sleep 0.25
    ticks=$((ticks + 1))
    [ $((ticks % 4)) -eq 0 ] && echo "during $(frontmost)" >>"$OUT/focus.log"
done
wait "$PID"; ST=$?
echo "after $(frontmost)" >>"$OUT/focus.log"
trap - INT TERM
FOCUS_BAD=$(grep -c -i -E 'duckstation' "$OUT/focus.log" || true)
grep -a -E 'SRUSH' "$OUT/run.log" "$OUT"/game/*.log 2>/dev/null | sed 's/^[^:]*://' | sort -u | head -12
echo "--- ds_boot $KIND: exit $ST, $FRAMES frames, focus samples $(wc -l <"$OUT/focus.log" | tr -d ' '), DuckStation frontmost in $FOCUS_BAD"
[ "$FOCUS_BAD" -gt 0 ] && { echo "ds_boot.sh: THE EMULATOR TOOK FOCUS" >&2; exit 5; }
[ "$ST" -eq 124 ] && { echo "ds_boot.sh: watchdog" >&2; exit 3; }
[ -f "$OUT/game/ram.bin" ] || { echo "ds_boot.sh: no RAM export (host exit $ST; see $OUT/run.log)" >&2; exit 2; }
python3 - "$OUT/game/ram.bin" "$BUILD/srush.elf" "$EXPECT" "$KIND" <<'PY'
import struct, subprocess, sys
ram = open(sys.argv[1], 'rb').read()
sym = {}
for line in subprocess.check_output(['mipsel-none-elf-nm', sys.argv[2]], text=True).splitlines():
    f = line.split()
    if len(f) == 3: sym[f[2]] = int(f[0], 16)
def u32(name, i=0):
    return struct.unpack_from('<I', ram, (sym[name] & 0x1FFFFF) + 4 * i)[0] if name in sym else 0
perf = [u32('g_srPerf', i) for i in range(18)]
expect = int(sys.argv[3], 16)
frame, done, ok, fail, ovl, seeks = (u32(n) for n in ('g_srFrame', 'g_srBootDone', 'g_srPass', 'g_srFail',
                                                     'g_srOvlResult', 'g_srDirSeeks'))
pak = [u32(n) for n in ('g_srPakBytes', 'g_srPakSections', 'g_srPakCrc', 'g_srPakVramCrc', 'g_srPakClutCrc',
                        'g_srPakBgCrc', 'g_srPakMismatch')]
print('ds_boot: frames %d, boot done %d, pass %02x fail %02x, ovl %08x, dir seeks %d, vblanks a frame %d, slow %d, '
      'build lines %d, GPU tail %d, stack free %d, guard %d'
      % (frame, done, ok, fail, ovl, seeks, perf[1], perf[2], perf[3], perf[6], perf[9], perf[10]))
bad = []
if done != 1: bad.append('boot not done')
if ok != expect or fail: bad.append('boot tests')
if expect == 0xff and (pak[0] == 0 or pak[3] == 0 or pak[6] != 0): bad.append('P04 pack probe')
if expect == 0xff:
    print('ds_boot: pak %d B, sections %d, crc %08x, vram %08x, clut %08x, bg %08x, mism %d'
          % (pak[0], pak[1], pak[2], pak[3], pak[4], pak[5], pak[6]))
if ovl != 0x48ca01d4 or seeks != 1: bad.append('overlay / FILES.TBL')
if frame < 30: bad.append('frame counter')
kind = sys.argv[4]
is_boss = kind.startswith('playbex') or (kind.startswith('playz') and kind[5:].replace('dbg', '').endswith('3'))
max_vb = 2 if is_boss else 1
if perf[1] < 1 or perf[1] > max_vb: bad.append('frame is not <= %d vertical blank(s)' % max_vb)
if perf[10]: bad.append('stack guard')
print('ds_boot: ' + ('FAIL: ' + '; '.join(bad) if bad else 'PASS'))
sys.exit(1 if bad else 0)
PY
R=$?
ls "$OUT"/game/*.png 2>/dev/null | tail -1
[ "$KEEP" -eq 0 ] && [ $R -eq 0 ] && { mkdir -p "$BUILD/ds_last"; cp "$(ls "$OUT"/game/*.png | tail -1)" "$BUILD/ds_last/frame.png" 2>/dev/null; rm -r "$OUT"; }
exit $R
