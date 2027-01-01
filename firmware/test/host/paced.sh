#!/bin/bash
set -eu
D="$(cd "$(dirname "$0")" && pwd)"
OWN="$(cd "$D/../.." && pwd)"
F="$(cd "${1:-$OWN}" && pwd)"
export CC="${CC:-cc}" LV="$OWN/managed_components/lvgl__lvgl"
[ -d "$LV" ] || { echo "paced.sh: $LV missing; run idf.py reconfigure once" >&2; exit 2; }
T="$(mktemp -d "${TMPDIR:-/tmp}/cinder_paced.XXXXXX")"
trap 'rm -rf "$T"' EXIT
C=$F/components/bot; G=$F/components/cinder_cfg; U=$F/components/usage; W=$F/components/weather; BS=$F/components/bot_sol; BC=$F/components/bot_comet
mkdir "$T/lv"
HOST_CC="$CC" sh "$C/gen_glint.sh" "$T"
INV="$(sed -n 's/^idf_build_set_property(COMPILE_DEFINITIONS "\(LV_INV_BUF_SIZE=[0-9]*\)" APPEND)$/\1/p' "$OWN"/CMakeLists.txt)"
[ -n "$INV" ] || { echo "paced.sh: no LV_INV_BUF_SIZE in firmware/CMakeLists.txt" >&2; exit 2; }
export T LVDEF="-D$INV -DLV_CONF_SKIP -DLV_FONT_MONTSERRAT_18=1 -DLV_FONT_MONTSERRAT_24=1 -DLV_FONT_MONTSERRAT_30=1 -DLV_FONT_MONTSERRAT_48=1 -DLV_USE_STDLIB_MALLOC=LV_STDLIB_CLIB"
find "$LV/src" -name '*.c' -print0 | xargs -0 -P 8 -n 1 sh -c '"$CC" -std=c11 -O1 -w $LVDEF -I"$LV" -c "$1" -o "$T/lv/$(printf "%s" "$1" | tr / _).o"' sh
INC="-I$T -I$D/view_stubs -I$LV -I$LV/src -I$F/main -I$D/idf_stubs"
for c in bot ember_host usage link_state span_stats cinder_cfg pages provision page_canvas rotation weather bot_style bot_sol bot_comet; do INC="$INC -I$F/components/$c/include"; done
if [ -n "${WEATHER:-}" ]; then
    sh "$W/gen_art.sh" "$T"
    PAINTS="$F/main/wx_stage.c $W/wx_layers.c" OLDER=
    [ -f "$F/main/wx_stage.c" ] || PAINTS= OLDER=-DWEATHER_BY_LVGL
    mkdir -p "$T/fw/test/host"
    ln -s "$F/main" "$T/fw/main"
    cp "$D"/{temp_view.h,paced_weather.c} "$T/fw/test/host"
    "$CC" -std=c11 -D_DEFAULT_SOURCE -O2 -w -ffp-contract=off $LVDEF $OLDER $INC $F/main/{iris_fx,two_core,page_fx,bot_paint,font_digits_96,font_face_36}.c $PAINTS $G/iris.c $G/touch_swipe.c $F/components/page_canvas/page_canvas.c \
        $W/weather_face.c $W/wx_{temp,shift,rain,paint,faces,cast,wind,days,sun,clock,air,job}.c "$T/fw/test/host/paced_weather.c" "$T"/lv/*.o -lm -lpthread -o "$T/weather"
    "$T/weather" "$WEATHER"
    exit
fi
OLDER=
grep -q page_fx_painted "$F/main/page_fx.h" || OLDER="-Dpage_fx_painted=iris_fx_painted -DSPAN_LABEL_AHEAD=-1"
PAINT="$F/main/bot_paint.c"
[ -f "$PAINT" ] || { PAINT=; OLDER="$OLDER -DRASTER_SLOW -DSPAN_SWEEP=-1 -Dbot_view_sweep(a,b)=((void)(b))"; }
grep -q bot_view_later_t "$F/main/bot_view.h" || OLDER="$OLDER -DOUTLINE_STALE -DSPAN_FACE_LATE=-1"
"$CC" -std=c11 -D_DEFAULT_SOURCE -O2 -ffp-contract=off $LVDEF $OLDER -DHOST_HEAP_FAIL -DHOST_HEAP_ALLOCED -DHOST_HEAP_FREED -Dlv_draw_label_iterate_characters=face_letters $INC $F/main/{bot_face,bot_view,moment_view,music_view,join_view,iris_fx,two_core,page_fx}.c $PAINT \
    $F/components/bot_style/bot_style.c $BS/bot_sol.c $BS/bot_sol_draw.c $BC/comet.c $BC/comet_paint.c $G/iris.c $G/touch_swipe.c $U/usage_draw.c $F/components/link_state/join_label.c $F/components/ember_host/ember_host.c \
    $W/wx_{moment,moment_paint,moment_print,moment_poly,moment_room,temp,shift,rain,paint,faces,cast,wind,days,sun,air,clock}.c $W/weather_face.c \
    $C/{bot_behavior,bot_shape,bot_raster,ring_glint,arc_text,tool_marks,label_wipe,rim_job,rim_beat,rim_slots,offline_glyph,music_moment}.c "$D/test_bot_face.c" "$T"/lv/*.o -lm -lpthread -o "$T/bot_face"
if [ -n "${SCENES:-}" ]; then
    for FACE in Classic Sol Comet; do "$T/bot_face" scenes "$SCENES" "$FACE" >"$T/scenes-$FACE" & done
    wait
    cat "$T"/scenes-{Classic,Sol,Comet} | grep '^scene'
    exit
fi
if [ -n "${REPLAY:-}" ]; then
    for FACE in Classic Sol Comet; do "$T/bot_face" replay "$REPLAY" "$FACE" >"$T/replay-$FACE" & done
    wait
    cat "$T"/replay-{Classic,Sol,Comet} | grep '^replay'
    exit
fi
if [ -n "${LANDINGS:-}" ]; then
    "$T/bot_face" landings "$LANDINGS"
    exit
fi
if [ -n "${EXITS:-}" ]; then
    "$T/bot_face" exits "$EXITS"
    exit
fi
"$T/bot_face" paced "${2:-360}" &
A=$!
"$T/bot_face" sweep "${3:-120}" >"$T/sweep" || { cat "$T/sweep"; exit 1; }
wait "$A"
cat "$T/sweep"
