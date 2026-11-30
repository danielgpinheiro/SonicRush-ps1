#!/bin/bash
# P02/WP3: R3000 code-size and soft-float census of the gameplay modules.
#
# Compiles every gameplay .c with the PS1 toolchain exactly as the plan's D-flags say
# (`-Os -march=r3000 -msoft-float -G0`, freestanding, nugget's psxlibc headers), reports text+data per module,
# partitions the modules into the resident image and plan §5's overlays, and lists the files that still need
# the Dreamcast platform layer (KOS) — those are replaced by the psyqo layer in P03 and counted separately.
#
#   tools/ps1/check_link.sh            table + partition + soft-float census
#   tools/ps1/check_link.sh --json P   also write the raw rows
# Portable to bash 3.2 (no associative arrays).
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"
CC=mipsel-none-elf-gcc
INC="-I tools/ps1/census_includes -I ../SonicRush_nugget -I ../SonicRush_nugget/common/psxlibc \
     -I ../SonicRush_nugget/common -I dreamcast/game"
CFLAGS="-std=c99 -ffreestanding -Os -march=r3000 -msoft-float -G0 -ffunction-sections -fdata-sections -w"
TMP=$(mktemp -d /tmp/srush-census.XXXXXX)
trap 'rm -rf "$TMP"' EXIT
JSON=""
[ "${1:-}" = "--json" ] && JSON=$2
ROWS=$TMP/rows
: > "$ROWS"

for f in dreamcast/game/*/*.c; do
  mod=$(basename "$(dirname "$f")")
  [ "$mod" = "src" ] && continue
  o="$TMP/$(echo "$f" | tr '/' '_').o"
  if $CC $CFLAGS $INC -I "$(dirname "$f")" -c "$f" -o "$o" 2>"$TMP/err"; then
    set -- $(mipsel-none-elf-size "$o" | tail -1 | awk '{print $1, $2}')
    echo "$mod $1 $2 0" >> "$ROWS"
  else
    echo "$mod 0 0 1" >> "$ROWS"
  fi
done

# module -> partition (plan §5): resident image, or the overlay that carries it
part() {
  case "$1" in
    objects) echo zone ;;
    boss) echo boss ;;
    special) echo special ;;
    menus) echo menus ;;
    cutscene|demo) echo cutscene ;;
    vs) echo vs ;;
    *) echo resident ;;
  esac
}

printf '%-12s %6s %9s %9s\n' module files "KiB" "KOS-files"
sort -k1,1 "$ROWS" | awk '{f[$1]++; b[$1]+=$2+$3; bad[$1]+=$4}
  END { for (m in f) printf "%-12s %6d %9.1f %9d\n", m, f[m], b[m]/1024, bad[m] }' | sort
sort -k1,1 "$ROWS" | awk '{b[$1]+=$2+$3; if ($4) bad++; else n++}
  END { for (m in b) { p = (m=="objects") ? "zone" : (m=="boss") ? "boss" : (m=="special") ? "special" \
        : (m=="menus") ? "menus" : (m=="cutscene"||m=="demo") ? "cutscene" : (m=="vs") ? "vs" : "resident"
        t[p] += b[m] }
      tot = 0; for (p in t) tot += t[p]
      printf "\nR3000 total (%d files compiled, %d KOS-layer files excluded): %d KiB\n", n, bad, tot / 1024
      for (p in t) printf "  %-9s %5d KiB\n", p, t[p] / 1024 }' | sort -k1,1

echo
echo "files still needing the KOS layer (replaced by psyqo in P03; not counted):"
sort -k1,1 "$ROWS" | awk '$4 {bad[$1]+=$4} END {for (m in bad) printf "  %-10s %d\n", m, bad[m]}' | sort

echo
echo "soft-float census — gameplay sources that mention float/double:"
grep -rln --include='*.c' -E '\b(float|double)\b' dreamcast/game | sed 's#dreamcast/game/##' | sort | head -20
echo "undefined FP helper symbols in the object files:"
for o in "$TMP"/*.o; do
  mipsel-none-elf-nm -u "$o" 2>/dev/null | awk '{print $2}' | grep -E '^__(add|sub|mul|div|neg|cmp|fix|float|extend|trunc|floatsi|floatuns)' \
    | sed "s#\$#  ($(basename "$o" .o | sed 's/dreamcast_game_//'))#"
done | sort -u | head -15
echo "  (none listed above = the gameplay code is fully integer on R3000)"

if [ -n "$JSON" ]; then
  {
    echo "{"
    echo '  "modules": {'
    sort -k1,1 "$ROWS" | awk '{f[$1]++; b[$1]+=$2+$3; bad[$1]+=$4}
      END { n=0; for (m in f) { if (n++) printf ",\n"; \
            printf "    \"%s\": {\"files\": %d, \"bytes\": %d, \"kos_files\": %d}", m, f[m], b[m], bad[m] } }'
    echo ''
    echo '  }'
    echo "}"
  } > "$JSON"
  echo "wrote $JSON"
fi
exit 0
