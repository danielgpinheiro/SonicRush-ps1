#!/bin/bash
# P00/P01: convert the owner's ROM into the Dreamcast-side data the host oracle and suites read.
#
#   tools/ps1/build_oracle_data.sh          convert everything the suites need (idempotent)
#   tools/ps1/build_oracle_data.sh --stage z11   one stage only (fast iteration)
#
# Input: extract/eur/ (made from the owner's EUR ASCP dump; verified by tools/ps1/check_rom.sh against
# ../SonicRush_ROM). Output: build/dreamcast/{stages,sprites,models,player,objects,boss,demo,special,
# menus,ui,cutscene,camera/model,zonefx} - all gitignored, all regenerable, nothing converted is committed.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"

STAGE_ARG=""
if [ "${1:-}" = "--stage" ]; then STAGE_ARG="--stage $2"; fi

step() { printf '== %s\n' "$1"; shift; "$@" || { echo "FAILED: $*" >&2; exit 1; }; }

[ -d extract/eur ] || { echo "extract/eur missing: run the repo's ROM extraction from your own dump first" >&2; exit 1; }
tools/ps1/check_rom.sh "${SR_ROM:-../SonicRush_ROM}" >/dev/null || { echo "ROM check failed (see tools/ps1/check_rom.sh)" >&2; exit 1; }

step "stages"  python3 tools/dreamcast/stages/stage2dc.py $STAGE_ARG
step "sprites" python3 tools/dreamcast/sprites/bac2dc.py
step "models"  python3 tools/dreamcast/models/nsbmd2dc.py batch
step "player tables" make -s -C dreamcast/game/player tables

for m in boss camera cutscene demo menus objects special ui; do   # zonefx data comes with camera
  step "$m data" make -s -C "dreamcast/game/$m" data
done

step "vs models" make -s -C dreamcast/game/vs simmodel
echo "data ready: build/dreamcast/"
