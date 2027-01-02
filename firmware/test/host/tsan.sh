#!/bin/bash
set -eu
D="$(cd "$(dirname "$0")" && pwd)"
F="$(cd "$D/../.." && pwd)"
export CC="${CC:-cc}" LV="$F/managed_components/lvgl__lvgl"
[ -d "$LV" ] || { echo "tsan.sh: $LV missing; run idf.py reconfigure once" >&2; exit 2; }
T="$(mktemp -d "${TMPDIR:-/tmp}/cinder_tsan.XXXXXX")"
trap 'rm -rf "$T"' EXIT
C="$F/components/bot"
mkdir "$T/lv"
HOST_CC="$CC" sh $C/gen_glint.sh $T
INV="$(sed -n 's/^idf_build_set_property(COMPILE_DEFINITIONS "\(LV_INV_BUF_SIZE=[0-9]*\)" APPEND)$/\1/p' "$F"/CMakeLists.txt)"
[ -n "$INV" ] || { echo "tsan.sh: no LV_INV_BUF_SIZE in firmware/CMakeLists.txt" >&2; exit 2; }
export CC T LVDEF="-D$INV -DLV_CONF_SKIP -DLV_FONT_MONTSERRAT_18=1 -DLV_FONT_MONTSERRAT_24=1 -DLV_FONT_MONTSERRAT_30=1 -DLV_FONT_MONTSERRAT_48=1 -DLV_USE_STDLIB_MALLOC=LV_STDLIB_CLIB"
find "$LV/src" -name '*.c' -print0 | xargs -0 -P 8 -n 1 sh -c '"$CC" -std=c11 -O1 -g -w -fsanitize=thread $LVDEF -I"$LV" -c "$1" -o "$T/lv/$(printf "%s" "$1" | tr / _).o"' sh
G=$F/components/cinder_cfg; PCV=$F/components/page_canvas; U=$F/components/usage; W=$F/components/weather; H=$F/components/ember_host
INC="-I$T -I$D/view_stubs -I$LV -I$LV/src -I$F/main -I$D/idf_stubs"; for c in bot ember_host usage link_state span_stats cinder_cfg pages provision page_canvas rotation weather bot_style bot_sol bot_comet; do INC="$INC -I$F/components/$c/include"; done
FL="-std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -O1 -g -fsanitize=thread -ffp-contract=off"
"$CC" $FL $LVDEF $INC $F/main/{iris_fx,two_core,page_fx,bot_view,bot_paint}.c $G/iris.c $G/touch_swipe.c $PCV/page_canvas.c $U/usage_draw.c $W/wx_clock.c $C/{bot_behavior,bot_shape,bot_raster,ring_glint,arc_text,tool_marks,label_wipe,rim_job,rim_beat,rim_slots,offline_glyph}.c $H/ember_host.c $D/test_iris_view.c $T/lv/*.o -lm -lpthread -o $T/iris_view
"$CC" $FL $LVDEF -DHOST_HEAP_ALLOCED $INC $F/main/{iris_fx,two_core,page_fx,font_digits_96,font_face_36,bot_paint,wx_stage}.c $G/iris.c $G/touch_swipe.c $PCV/page_canvas.c $W/weather_face.c $W/wx_{temp,shift,rain,paint,faces,cast,wind,days,sun,clock,air,job,layers}.c $D/test_temp_view.c $T/lv/*.o -lm -lpthread -o $T/temp_view
BS=$F/components/bot_sol; BC=$F/components/bot_comet
"$CC" $FL $LVDEF -DHOST_HEAP_FAIL -DHOST_HEAP_ALLOCED -DHOST_HEAP_FREED -Dlv_draw_label_iterate_characters=face_letters $INC $F/main/{bot_face,bot_view,moment_view,music_view,join_view,iris_fx,two_core,page_fx,bot_paint}.c $F/components/bot_style/bot_style.c $BS/bot_sol.c $BS/bot_sol_draw.c $BC/comet.c $BC/comet_paint.c $G/iris.c $G/touch_swipe.c $U/usage_draw.c $F/components/link_state/join_label.c $H/ember_host.c $W/wx_{moment,moment_paint,moment_print,moment_poly,moment_room,temp,shift,rain,paint,faces,cast,wind,days,sun,air,clock}.c $W/weather_face.c $C/{bot_behavior,bot_shape,bot_raster,ring_glint,arc_text,tool_marks,label_wipe,rim_job,rim_beat,rim_slots,offline_glyph,music_moment}.c $D/test_bot_face.c $T/lv/*.o -lm -lpthread -o $T/bot_face
[ -n "${TSAN_RAW:-}" ] || SUPP="suppressions=$D/tsan.supp print_suppressions=1"
export TSAN_OPTIONS="abort_on_error=0 ${SUPP:-}"
RC=0
for RUN in "iris_view" "temp_view home" "temp_view" "bot_face beats" "bot_face swaps" "bot_face poses" "bot_face status"; do
    $T/$RUN >"$T/log" 2>&1 || RC=1
    grep -E '^FAIL|^SUMMARY|^ *[0-9]+ race:|: ok$' "$T/log" | sort | uniq -c || true
done
if [ "$RC" != 0 ]; then
    echo "tsan: FAIL" >&2
elif [ -n "${TSAN_RAW:-}" ]; then
    echo "tsan: clean"
else
    echo "tsan: clean apart from the LVGL flushing flag (tsan.supp)"
fi
exit "$RC"
