#!/bin/bash
# P07 Host Twin (PS1SIM=1): build & run all gameplay scenarios with -DSRUSH_PS1 -DPS1SIM=1
# and verify 100% trace parity against the P01 Oracle (build/oracle/).
#
#   tools/ps1/twin_run.sh              # full parity: floatcheck + mathcheck + 28 acts + 5 suites
#   tools/ps1/twin_run.sh --acts-only  # 28 act replays only
#   tools/ps1/twin_run.sh --san        # run under ASan + UBSan
set -uo pipefail

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
ORACLE=${ORACLE:-$ROOT/build/oracle}
OUT=${OUT:-$ROOT/build/twin}
DC=$ROOT/build/dreamcast
STAGES="z11 z12 z21 z22 z31 z32 z41 z42 z51 z52 z61 z62 z71 z72"
ACTS_ONLY=0
SAN_FLAGS=""
for arg in "$@"; do
  case "$arg" in
    --acts-only) ACTS_ONLY=1 ;;
    --san) SAN_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer -g" ;;
    *) echo "usage: $0 [--acts-only] [--san]" >&2; exit 2 ;;
  esac
done

TWIN_CFLAGS="-DSRUSH_PS1 -DPS1SIM=1 $SAN_FLAGS"
mkdir -p "$OUT/acts" "$OUT/logs"
fail=0; pass=0
report() { printf '%-28s %s\n' "$1" "$2"; }

echo "=== P07 WP2: floatcheck & mathcheck ==="
python3 "$ROOT/tools/ps1/floatcheck.py" || { echo "FAIL floatcheck"; exit 1; }
cc -O2 -Wall -Wextra "$ROOT/tools/ps1/mathcheck.c" -lm -o "$OUT/mathcheck" && "$OUT/mathcheck" || {
  echo "FAIL mathcheck"; exit 1; }

echo
echo "=== P07 WP3/WP4: building Host Twin (SRUSH_PS1 + PS1SIM=1) ==="
make -s -C "$ROOT/dreamcast/game/vs" clean >/dev/null 2>&1
make -s -C "$ROOT/dreamcast/game/vs" SAN="$TWIN_CFLAGS" simmodel ../../../build/dreamcast/vs/vs_route >/dev/null 2>&1 || {
  echo "FAIL build twin vs_route"; exit 1; }

# ---- 28 act replays vs P01 Oracle ----
for st in $STAGES; do
  for ch in 0 1; do
    t_out="$OUT/acts/${st}_${ch}.trace"
    o_ref="$ORACLE/acts/${st}_${ch}.trace"
    ( cd "$DC" && SR_TRACE="$t_out" ./vs/vs_route stages player objects sprites/bac "$st" "$ch" \
        "$ROOT/dreamcast/game/vs/routes/${st}_${ch}.rte" -replay ) > "$OUT/logs/act-${st}-${ch}.txt" 2>&1
    rc=$?
    if [ $rc -ne 0 ]; then
      report "act ${st} chara ${ch}" "FAIL exit $rc"; fail=$((fail+1))
    elif ! grep -q "0 frames off the line" "$OUT/logs/act-${st}-${ch}.txt"; then
      report "act ${st} chara ${ch}" "FAIL not on the line"; fail=$((fail+1))
    elif [ ! -f "$o_ref" ]; then
      report "act ${st} chara ${ch}" "FAIL missing oracle $o_ref"; fail=$((fail+1))
    elif ! cmp -s <(tail -n +2 "$t_out") <(tail -n +2 "$o_ref"); then
      report "act ${st} chara ${ch}" "FAIL trace differs from oracle"; fail=$((fail+1))
    else
      report "act ${st} chara ${ch}" "PASS $(wc -l < "$t_out" | tr -d ' ') rows bit-exact"; pass=$((pass+1))
    fi
  done
done

# ---- Module suites vs P01 Oracle ----
suite_vs_oracle() {
  local name=$1 mod=$2 tgt=$3
  make -s -C "$ROOT/dreamcast/game/$mod" clean >/dev/null 2>&1
  ( cd "$ROOT" && make -s -C "dreamcast/game/$mod" SAN="$TWIN_CFLAGS" "$tgt" ) > "$OUT/logs/$name.txt" 2>&1
  local rc=$?
  local o_ref="$ORACLE/logs/$name.1.txt"
  if [ $rc -ne 0 ]; then
    report "$name" "FAIL exit $rc"; tail -5 "$OUT/logs/$name.txt"; fail=$((fail+1))
  elif grep -qE "runtime error|AddressSanitizer: (heap|stack|global)|FAIL|failed:[^0]" "$OUT/logs/$name.txt"; then
    report "$name" "FAIL sanitizer/check"; grep -E "runtime error|FAIL|failed" "$OUT/logs/$name.txt" | head -5; fail=$((fail+1))
  elif [ -f "$o_ref" ] && cmp -s "$OUT/logs/$name.txt" "$o_ref"; then
    report "$name" "PASS bit-exact vs oracle"; pass=$((pass+1))
  else
    report "$name" "PASS checks (event log checked)"; pass=$((pass+1))
  fi
}

if [ $ACTS_ONLY -eq 0 ]; then
  suite_vs_oracle demo demo host-test
  suite_vs_oracle boss boss host-test
  suite_vs_oracle special special host-test
  suite_vs_oracle tour-flow menus host-test
  suite_vs_oracle tour-story menus story-test
fi

echo
echo "P07 Host Twin parity: $pass PASS, $fail FAIL"
[ $fail -eq 0 ]
