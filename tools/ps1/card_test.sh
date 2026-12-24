#!/bin/bash
# P16: the memory card cases on DuckStation SCPH-101 (about a minute; build the playmenudbg EXE first).
#   tools/ps1/card_test.sh [--keep]
# Each case boots the game with a card image, checks the TTY lines in order and the image afterwards (rushcard.py).
set -uo pipefail
cd "$(dirname "$0")/../.."
OUT=$PWD/build/ps1/cardtest; rm -rf "$OUT"; mkdir -p "$OUT"
R="python3 tools/ps1/rushcard.py"; FAILS=0; N=0; LAST="?"
tap() { printf -- '--input %s:%s:1 --input %s:%s:0 ' "$1" "$2" $(($1 + 6)) "$2"; }
# run NAME FRAMES SRDEBUG args... : the disc is mastered again only when SRDEBUG changes
run() {
    local n=$1 f=$2 d=$3; shift 3
    if [ "$d" != "$LAST" ]; then SRDEBUG="$d" tools/ps1/mkdisc.sh playmenudbg >/dev/null || exit 2; LAST=$d; fi
    # one emulator at a time on this computer: a case refused because of another session's run tries again (REGRESS_WAIT s)
    local end=$((SECONDS + ${REGRESS_WAIT:-1200}))
    until tools/ps1/ds_play.sh --kind playmenudbg --no-build --frames "$f" --every 100000 --out "$OUT/$n" "$@" >"$OUT/$n.txt" 2>&1; do
        if grep -q "another session" "$OUT/$n.txt" && [ $SECONDS -lt $end ]; then sleep 0.3; continue; fi
        cat "$OUT/$n.txt"; echo "card_test.sh: $n did not run" >&2; exit 2
    done
    LOG="$OUT/$n/run.log"
}
ok() { N=$((N + 1)); if [ "$1" = 0 ]; then echo "ok   $2"; else echo "FAIL $2"; FAILS=$((FAILS + 1)); fi; }
# want WHAT line... : the lines appear in this order
want() {
    local what=$1 pat=""; shift
    for l in "$@"; do pat="$pat.*$l"; done
    grep -a 'TTY: SRUSH' "$LOG" | tr '\n' ' ' | grep -qE "$pat"; ok $? "$what"
}
no() { ! grep -aq "$2" "$LOG"; ok $? "$1"; }
crc() { $R show "$1" | awk '/: valid/ && $5 > n { n = $5; c = $NF } END { print c }'; }

A=$OUT/a.mcr
$R format "$A"
run create 1700 "" --card "$A" $(tap 1300 Cross)
want "empty card: asks, then creates" "slot1 1" "screen 1" "saved generation 1 side A"
$R show "$A" >/dev/null; ok $? "the file is valid"
run decline 1500 "" $(tap 1300 Cross)
want "no card: says so" "slot1 4 slot2 4" "screen 2"
$R raw "$OUT/raw.mcr"; cp "$OUT/raw.mcr" "$OUT/raw0"
run raw 1500 "" --card "$OUT/raw.mcr" $(tap 1300 Cross)
want "unformatted card: says so" "screen 4"; cmp -s "$OUT/raw.mcr" "$OUT/raw0"; ok $? "and is not written"
$R fill "$OUT/full.mcr" 15; cp "$OUT/full.mcr" "$OUT/full0"
run full 1500 "" --card "$OUT/full.mcr" $(tap 1300 Cross)
want "full card: says so" "screen 3"; cmp -s "$OUT/full.mcr" "$OUT/full0"; ok $? "and is not written"
cp "$A" "$OUT/slot2.mcr"
run slot2 1400 "" --card "$OUT/full.mcr" --card2 "$OUT/slot2.mcr"
want "a save in slot 2 is found" "slot 2 block 1" "loaded generation 1"; no "with no question" "card: screen"

run play 5000 "story=0,0,0 autoclear=200 autopress=40" --card "$A"
want "clearing an act saves" "stage exit" "loaded generation 1" "saved generation 2 side B"
C=$(crc "$A")
run reload 1400 "" --card "$A"
want "a new boot loads exactly that data ($C)" "loaded generation [0-9]+ side . crc $C"

cp "$A" "$OUT/new.mcr"; $R corrupt "$OUT/new.mcr" new >/dev/null
run damaged 1500 "" --card "$OUT/new.mcr" $(tap 1300 Cross)
want "newest generation damaged: the one before, and a notice" "damaged" "loaded generation" "screen 6" "saved generation"
cp "$A" "$OUT/both.mcr"; $R corrupt "$OUT/both.mcr" both >/dev/null; cp "$OUT/both.mcr" "$OUT/both0"
run lost 1500 "" --card "$OUT/both.mcr" $(tap 1300 Circle)
want "both damaged: asks" "damaged" "damaged" "screen 5"; cmp -s "$OUT/both.mcr" "$OUT/both0"; ok $? "NO leaves the card alone"

cp "$A" "$OUT/pull.mcr"; $R corrupt "$OUT/pull.mcr" old >/dev/null
run pull 1700 "cardfail=2" --card "$OUT/pull.mcr" $(tap 1300 Cross)
want "card pulled while saving: says so" "screen 6" "no card from here" "failed" "screen 7"
[ "$(crc "$OUT/pull.mcr")" = "$C" ]; ok $? "the good generation is untouched"
run back 2400 "cardfail=2" --card "$OUT/pull.mcr" $(tap 1300 Cross) $(tap 1600 Cross) $(tap 1900 Circle)
want "put back: RETRY saves" "screen 7" "screen 2" "saved generation"
cp "$A" "$OUT/swap.mcr"; cp "$A" "$OUT/swap0"; $R corrupt "$OUT/swap.mcr" old >/dev/null; cp "$OUT/swap.mcr" "$OUT/swap0"
run swap 2100 "cardswap=1" --card "$OUT/swap.mcr" $(tap 1300 Cross) $(tap 1600 Cross) $(tap 1900 Circle)
want "another card's save: asks before writing" "failed" "screen 7" "screen 8"
cmp -s "$OUT/swap.mcr" "$OUT/swap0"; ok $? "NO leaves it alone"
echo "card_test: $((N - FAILS))/$N"
[ "${1:-}" = --keep ] || rm -rf "$OUT"
[ "$FAILS" -eq 0 ]
