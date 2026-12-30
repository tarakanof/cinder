#!/bin/bash
set -eu
D="$(cd "$(dirname "$0")" && pwd)"
C="$D/../../../components"
LV="$D/../../../managed_components/lvgl__lvgl"
SHOTS="${1:-}"
CC="${CC:-cc}"
OUT="$(mktemp -d "${TMPDIR:-/tmp}/cinder_sol.XXXXXX")"
trap 'rm -rf "$OUT"' EXIT
CFLAGS="-std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -I$C/bot_sol/include -I$C/bot/include -I$D"
SRC=("$C/bot_sol/bot_sol.c" "$C/bot_sol/bot_sol_draw.c" "$D/sol_sample.c")
JOBS=()
join() {
    local bad=0 job
    for job in "${JOBS[@]}"; do wait "$job" || bad=1; done
    JOBS=()
    [ "$bad" = 0 ]
}

"$CC" $CFLAGS -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all "${SRC[@]}" "$D/test_sol.c" -lm -o "$OUT/sol_san" &
JOBS+=($!)
"$CC" $CFLAGS -O2 -I"$C/bot_sol" "$D/test_stroke.c" -lm -o "$OUT/sol_stroke" &
JOBS+=($!)
if [ -d "$LV" ]; then
    LVDEF="-DLV_CONF_SKIP -DLV_FONT_MONTSERRAT_30=1 -DLV_FONT_MONTSERRAT_48=1 -DLV_USE_STDLIB_MALLOC=LV_STDLIB_CLIB"
    LVO="${LV_OBJS:-}"
    if [ -z "$LVO" ]; then
        LVO="$OUT/lv"
        mkdir "$LVO"
        find "$LV/src" -name '*.c' -print0 | CC="$CC" LVDEF="$LVDEF" LV="$LV" LVO="$LVO" xargs -0 -P 6 -n 12 \
            sh -c 'for f; do "$CC" -std=c11 -O1 -w $LVDEF -I"$LV" -c "$f" -o "$LVO/$(printf "%s" "$f" | tr / _).o" || exit 1; done' sh &
        JOBS+=($!)
    fi
fi
"$CC" $CFLAGS -O2 "${SRC[@]}" "$D/test_sol.c" -lm -o "$OUT/sol"
join
"$OUT/sol"
"$OUT/sol_san" >"$OUT/san.log" 2>&1 &
JOBS+=($!)
"$OUT/sol_stroke" &
JOBS+=($!)
if [ -d "$LV" ]; then
    "$CC" $CFLAGS -O2 $LVDEF -isystem "$LV" "${SRC[@]}" "$D/test_sol_lvgl.c" "$LVO"/*.o -lm -lpthread -o "$OUT/sol_lvgl"
    for fps in 60 50 45 40; do
        "$OUT/sol_lvgl" "$fps" &
        JOBS+=($!)
    done
    if [ -n "$SHOTS" ]; then
        "$OUT/sol_lvgl" shots "$SHOTS" &
        JOBS+=($!)
    fi
fi
join || { cat "$OUT/san.log" >&2; exit 1; }
echo "sol: clean under the address and undefined-behaviour sanitizers"
if [ ! -d "$LV" ]; then
    echo "sol/run.sh: WARNING managed_components/lvgl__lvgl missing, LVGL test skipped (idf.py reconfigure fetches it)" >&2
    [ -z "$SHOTS" ] || exit 1
elif [ -n "$SHOTS" ]; then
    python3 -I "$D/ppm2png.py" "$SHOTS"/{moods,moods-dimmed,motion}.ppm
fi
