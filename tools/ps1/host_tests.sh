#!/bin/bash
# P01: the host suites, normal and sanitized. Run from anywhere.
#
#   tools/ps1/host_tests.sh            # the 13 module suites + the story suite
#   tools/ps1/host_tests.sh --san      # the same under ASan + UBSan (one documented suppression, see
#                                      # docs/ps1/p01-report.md: the DS-faithful out-of-bounds read on the final boss hit)
#   tools/ps1/host_tests.sh --quick    # player, objects, vs only
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
SAN=""
MODE=${1:-}
case "$MODE" in
  --san)        SAN='-fsanitize=address,undefined -fno-omit-frame-pointer -g' ;;
  --ps1sim)     SAN='-DSRUSH_PS1 -DPS1SIM=1' ;;
  --ps1sim-san) SAN='-DSRUSH_PS1 -DPS1SIM=1 -fsanitize=address,undefined -fno-omit-frame-pointer -g' ;;
  --quick)      ;;
  "")           ;;
  *) echo "usage: $0 [--san|--ps1sim|--ps1sim-san|--quick]" >&2; exit 2 ;;
esac

fail=0; pass=0
slot() {  # label, module path, target|null(run the module's all)
  local label=$1 dir=$2 tgt=$3 out rc
  make -s -C "$ROOT/$dir" clean >/dev/null 2>&1
  out=$(make -C "$ROOT/$dir" SAN="$SAN" ${tgt:+$tgt} 2>&1); rc=$?
  if [ $rc -ne 0 ] || grep -qE "runtime error|AddressSanitizer: (heap|stack|global)|FAIL|failed:[^0]" <<<"$out"; then
    printf '%-22s FAIL\n' "$label"; echo "$out" | grep -E "error|runtime error|FAIL|failed" | head -5; fail=$((fail+1))
  else
    printf '%-22s ok   %s\n' "$label" "$(grep -oE '[0-9]+/[0-9]+ checks passed|checks, [0-9]+ failed|[0-9]+ passed, [0-9]+ failed' <<<"$out" | tail -1)"
    pass=$((pass+1))
  fi
}

ALL="player:dreamcast/game/player:host-test
objects:dreamcast/game/objects:host-test
camera:dreamcast/game/camera:host-test
cutscene:dreamcast/game/cutscene:host-test
ui:dreamcast/game/ui:host-test
save:dreamcast/game/save:host-test
sound:dreamcast/game/sound:host-test
model:dreamcast/game/player:model-test
vs:dreamcast/game/vs:host-test
demo:dreamcast/game/demo:host-test
boss:dreamcast/game/boss:host-test
special:dreamcast/game/special:host-test
menus:dreamcast/game/menus:host-test
story:dreamcast/game/menus:story-test"
[ "$MODE" = "--quick" ] && ALL=$(grep -E '^(player|objects|vs):' <<<"$ALL")

while IFS=: read -r label dir tgt; do
  [ -n "$label" ] && slot "$label" "$dir" "$tgt"
done <<<"$ALL"

# the palette test builds and runs without arguments
make -s -C "$ROOT/dreamcast/game/engine/test" clean >/dev/null 2>&1
out=$(make -s -C "$ROOT/dreamcast/game/engine/test" SAN="$SAN" 2>&1; "$ROOT/build/dreamcast/engine/test_palette" 2>&1)
if [ $? -eq 0 ] && ! grep -qE "FAIL|failed:[^0]" <<<"$out"; then printf '%-22s ok\n' palette; pass=$((pass+1))
else printf '%-22s FAIL\n' palette; echo "$out" | tail -3; fail=$((fail+1)); fi

echo
echo "suites: $pass ok, $fail failed"
[ $fail -eq 0 ]
