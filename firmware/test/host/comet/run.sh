#!/bin/bash
set -eu
D="$(cd "$(dirname "$0")" && pwd)"
CO="$D/../../../components"
LV="$D/../../../managed_components/lvgl__lvgl"
SHOTS="${1:-}"
CC="${CC:-cc}"
CFLAGS="-std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -Werror"
INC="-I$CO/bot/include -I$CO/bot_comet/include -I$CO/bot_comet"
OUT="$(mktemp -d "${TMPDIR:-/tmp}/cinder_comet.XXXXXX")"
trap 'rm -rf "$OUT"' EXIT
"$CC" $CFLAGS -O2 $INC -c "$CO/bot_comet/comet.c" -o "$OUT/comet.o"
"$CC" $CFLAGS -O2 $INC -c "$CO/bot_comet/comet_paint.c" -o "$OUT/paint.o"
if nm -u "$OUT/comet.o" "$OUT/paint.o" | grep -E 'alloc|free'; then
    echo "comet/run.sh: FAIL the renderer must not allocate" >&2
    exit 1
fi
if nm "$OUT/comet.o" "$OUT/paint.o" | grep -E ' [bBdDC] '; then
    echo "comet/run.sh: FAIL the renderer keeps state outside comet_t" >&2
    exit 1
fi
echo "comet: no allocation, no static state"
build_shots() {
    local def="-DLV_CONF_SKIP -DLV_FONT_MONTSERRAT_30=1 -DLV_FONT_MONTSERRAT_48=1 -DLV_USE_STDLIB_MALLOC=LV_STDLIB_CLIB"
    local lvo="${LV_OBJS:-$OUT/lv}"
    mkdir -p "$lvo" "$OUT/px"
    [ -n "${LV_OBJS:-}" ] || find "$LV/src" -name '*.c' -print0 | CC="$CC" DEF="$def" LV="$LV" LVO="$lvo" xargs -0 -P 8 -n 1 \
        sh -c '"$CC" -std=c11 -O1 -w $DEF -I"$LV" -c "$1" -o "$LVO/$(printf "%s" "$1" | tr / _).o"' sh
    "$CC" -std=c11 -O1 -w $def $INC -I"$LV" "$OUT/comet.o" "$OUT/paint.o" "$D/shots.c" "$lvo"/*.o -lm -lpthread -o "$OUT/shots"
    "$OUT/shots" "$OUT/px"
}
sanitize() {
    "$CC" $CFLAGS -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all $INC "$CO/bot_comet/comet.c" "$D/test_comet.c" -lm -o "$OUT/san"
    "$OUT/san"
}
sanitize >"$OUT/san.log" 2>&1 &
SAN=$!
SHOT=""
if [ -d "$LV" ]; then
    build_shots >"$OUT/shots.log" 2>&1 &
    SHOT=$!
fi
FAILED=0
if wait "$SAN"; then
    echo "comet: address and undefined sanitizers ok"
else
    cat "$OUT/san.log"
    FAILED=1
fi
if [ -z "$SHOT" ]; then
    echo "comet/run.sh: no managed_components, skipping the text samples (idf.py reconfigure)" >&2
else
    wait "$SHOT" || FAILED=1
    cat "$OUT/shots.log"
fi
"$CC" $CFLAGS -O2 $INC "$CO/bot_comet/comet.c" "$D/test_comet.c" -lm -o "$OUT/test"
"$OUT/test" || FAILED=1
if [ -n "$SHOTS" ] && [ -n "$SHOT" ] && [ "$FAILED" -eq 0 ]; then
    mkdir -p "$SHOTS"
    python3 "$D/sheet.py" "$OUT/px" "$SHOTS"
fi
exit "$FAILED"
