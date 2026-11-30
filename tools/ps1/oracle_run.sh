#!/bin/bash
# P01 host oracle: run every scenario twice and require byte-identical output.
#
#   tools/ps1/oracle_run.sh                 verify determinism of all scenarios
#   tools/ps1/oracle_run.sh --list          print the scenario table
#   tools/ps1/oracle_run.sh --acts-only     only the 28 traced act replays
#
# Outputs (regenerated, gitignored): build/oracle/acts/*.trace (one row per tick, format in
# docs/ps1/oracle-fields.md) and build/oracle/logs/*.{1,2}.txt (the module suites' own output, the event
# trace the twin diffs against). Exit 0 only when every scenario ran twice and the two outputs compare
# equal, and each act replay reported 0 frames off the line.
set -uo pipefail

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=${OUT:-$ROOT/build/oracle}
DC=$ROOT/build/dreamcast
STAGES="z11 z12 z21 z22 z31 z32 z41 z42 z51 z52 z61 z62 z71 z72"   # every certified .rte route
MODE=${1:-verify}

[ "$MODE" = "--list" ] && { echo "acts: $STAGES x chara 0,1 (28 traced replays)"; \
  echo "demos: dreamcast/game/demo host-test (4 attract demos)"; \
  echo "bosses: dreamcast/game/boss host-test (8 programs)"; \
  echo "specials: dreamcast/game/special host-test (7 stages)"; \
  echo "tours: dreamcast/game/menus host-test + story-test"; exit 0; }

mkdir -p "$OUT/acts" "$OUT/logs"
fail=0; pass=0
report() { printf '%-28s %s\n' "$1" "$2"; }

# ---- build the route tool once (it carries the trace writer) ----
make -s -C "$ROOT/dreamcast/game/vs" simmodel ../../../build/dreamcast/vs/vs_route >/dev/null 2>&1 || {
  echo "FAIL build vs_route"; exit 1; }

# ---- 28 act replays, each traced per tick ----
acts() {
  local st ch r1 r2
  for st in $STAGES; do
    for ch in 0 1; do
      r1="$OUT/acts/${st}_${ch}.trace"; r2="$OUT/acts/${st}_${ch}.trace.2"
      ( cd "$DC" && SR_TRACE="$r1" ./vs/vs_route stages player objects sprites/bac "$st" "$ch" \
          "$ROOT/dreamcast/game/vs/routes/${st}_${ch}.rte" -replay ) > "$OUT/logs/act-${st}-${ch}.1.txt" 2>&1
      local e1=$?
      ( cd "$DC" && SR_TRACE="$r2" ./vs/vs_route stages player objects sprites/bac "$st" "$ch" \
          "$ROOT/dreamcast/game/vs/routes/${st}_${ch}.rte" -replay ) > "$OUT/logs/act-${st}-${ch}.2.txt" 2>&1
      local e2=$?
      if [ $e1 -ne 0 ] || [ $e2 -ne 0 ]; then report "act ${st} chara ${ch}" "FAIL exit $e1/$e2"; fail=$((fail+1))
      elif ! grep -q "0 frames off the line" "$OUT/logs/act-${st}-${ch}.1.txt"; then
        report "act ${st} chara ${ch}" "FAIL not on the line"; fail=$((fail+1))
      elif ! cmp -s "$r1" "$r2"; then report "act ${st} chara ${ch}" "FAIL trace differs"; fail=$((fail+1))
      else report "act ${st} chara ${ch}" "PASS $(wc -l < "$r1" | tr -d ' ') rows identical"; pass=$((pass+1)); fi
      rm -f "$r2"
    done
  done
}
[ "$MODE" = "--acts-only" ] && MODE=verify-acts

# ---- the module suites: their output is the event trace ----
twice() {  # name, module, target...
  local name=$1 mod=$2 tgt=$3 i e1 e2
  make -s -C "$ROOT/dreamcast/game/$mod" "$tgt" >/dev/null 2>&1 || { report "$name" "FAIL build"; fail=$((fail+1)); return; }
  ( cd "$ROOT" && make -s -C "dreamcast/game/$mod" "$tgt" ) > "$OUT/logs/$name.1.txt" 2>&1; e1=$?
  ( cd "$ROOT" && make -s -C "dreamcast/game/$mod" "$tgt" ) > "$OUT/logs/$name.2.txt" 2>&1; e2=$?
  if [ $e1 -ne 0 ] || [ $e2 -ne 0 ]; then report "$name" "FAIL exit $e1/$e2"; fail=$((fail+1))
  elif ! cmp -s "$OUT/logs/$name.1.txt" "$OUT/logs/$name.2.txt"; then report "$name" "FAIL output differs"; fail=$((fail+1))
  else report "$name" "PASS identical ($(grep -cE 'ok |passed|checks' "$OUT/logs/$name.1.txt") result lines)"; pass=$((pass+1)); fi
}

acts
if [ "$MODE" != "--acts-only" ]; then
  twice demo demo host-test
  twice boss boss host-test
  twice special special host-test
  twice tour-flow menus host-test
  twice tour-story menus story-test
fi

echo
echo "scenarios: $pass identical, $fail failed"
[ $fail -eq 0 ]
