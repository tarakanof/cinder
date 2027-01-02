#!/bin/bash
set -eu
D="$(cd "$(dirname "$0")" && pwd)"
FW="${1:-$D/../../..}"
CO="$FW/components"
CC="${CC:-cc}"
X=xtensa-esp32s3-elf
if ! command -v "$X-gcc" >/dev/null; then
    echo "cost/run.sh: SKIPPED, no $X-gcc in PATH (source the ESP-IDF export script)" >&2
    exit 0
fi
OUT="$(mktemp -d "${TMPDIR:-/tmp}/cinder_cost.XXXXXX")"
trap 'rm -rf "$OUT"' EXIT
OLD=()
grep -q comet_cache_bytes "$CO/bot_comet/include/comet.h" || OLD=(-DCOMET_NO_CACHE)
grep -q 'bool fine;' "$CO/bot_comet/include/comet.h" || OLD+=(-DCOMET_NO_FINE)
grep -q iris_open "$CO/cinder_cfg/include/iris.h" || OLD+=(-DIRIS_NO_OPEN)
grep -q iris_mix_wire "$CO/cinder_cfg/include/iris.h" || OLD+=(-DIRIS_NO_WIRE)
"$X-gcc" -O2 -std=gnu17 -Wall -Wextra -Wno-sign-compare -mlongcalls -fno-builtin-memcpy -fno-builtin-memset -mdisable-hardware-atomics -ffunction-sections \
    -fno-jump-tables -fno-tree-switch-conversion ${OLD[@]+"${OLD[@]}"} -I"$CO/bot/include" -I"$CO/bot_comet/include" -I"$CO/bot_sol/include" -I"$CO/cinder_cfg/include" \
    "$D/target.c" "$CO/bot_comet/comet.c" "$CO/bot_comet/comet_paint.c" "$CO/bot_sol/bot_sol.c" "$CO/bot_sol/bot_sol_draw.c" "$CO/bot/bot_raster.c" "$CO/cinder_cfg/iris.c" \
    -nostartfiles -Wl,-Ttext=0x42000000 -Wl,-e,main -lm -lc -lgcc -o "$OUT/target.elf"
mkdir "$OUT/twins"
"$X-gcc" -O2 -std=gnu17 -mlongcalls "$D/twin_a.c" "$D/twin_b.c" -nostartfiles -Wl,-Ttext=0x42000000 -Wl,-e,main -lc -lgcc -o "$OUT/twins.elf"
python3 "$D/s3_to_c.py" "$OUT/twins.elf" "$X-objdump" "$OUT/twins/gen.h"
"$CC" -std=gnu11 -O1 -w -Dmain=target_main -c "$D/twin_b.c" -o "$OUT/twin_b.o"
"$CC" -std=gnu11 -O1 -w -I"$OUT/twins" "$D/twins.c" "$D/twin_a.c" "$OUT/twin_b.o" -lm -o "$OUT/twins/run"
"$OUT/twins/run"
python3 "$D/s3_to_c.py" "$OUT/target.elf" "$X-objdump" "$OUT/gen.h"
"$CC" -std=gnu11 -O1 -w -Dmain=target_main ${OLD[@]+"${OLD[@]}"} -I"$OUT" -I"$CO/bot/include" -I"$CO/bot_comet/include" -I"$CO/bot_sol/include" -I"$CO/cinder_cfg/include" -c "$D/target.c" -o "$OUT/target.o"
"$CC" -std=gnu11 -O1 -w -I"$OUT" -I"$CO/bot/include" -I"$CO/bot_comet/include" -I"$CO/bot_sol/include" -I"$CO/cinder_cfg/include" "$D/cost.c" "$OUT/target.o" \
    "$CO/bot_comet/comet.c" "$CO/bot_comet/comet_paint.c" "$CO/bot_sol/bot_sol.c" "$CO/bot_sol/bot_sol_draw.c" "$CO/bot/bot_raster.c" "$CO/cinder_cfg/iris.c" -lm -o "$OUT/cost"
"$OUT/cost" ${1:+compare}
LV="$D/../../../managed_components/lvgl__lvgl"
if [ -f "$FW/main/bot_paint.c" ] && [ -d "$LV" ]; then
    DEF=(-DLV_CONF_SKIP)
    grep -q bp_ink_t "$FW/main/bot_paint.h" || DEF+=(-DBP_NO_INK)
    SRC=("$FW/main/bot_paint.c" "$CO/bot/bot_raster.c" "$LV"/src/misc/{lv_color,lv_color_op,lv_area,lv_math}.c "$LV/src/draw/sw/lv_draw_sw_mask.c")
    INC=(-I"$D/../view_stubs" -I"$LV" -I"$LV/src" -I"$FW/main" -I"$CO/bot/include" -I"$CO/cinder_cfg/include")
    KEEP=()
    for FN in classic_px classic_start classic_boxes classic_bounds classic_label classic_paint; do KEEP+=("-Wl,-u,$FN"); done
    if ! "$X-gcc" -O2 -std=gnu17 -w -mlongcalls -fno-builtin-memcpy -fno-builtin-memset -mdisable-hardware-atomics -ffunction-sections -fdata-sections \
        -fno-jump-tables -fno-tree-switch-conversion "${DEF[@]}" "${INC[@]}" "$D/classic_target.c" "${SRC[@]}" -nostartfiles -Wl,--gc-sections "${KEEP[@]}" \
        -Wl,-Ttext=0x42000000 -Wl,-e,main -lm -lc -lgcc -o "$OUT/classic.elf" 2>"$OUT/classic.log"; then
        cat "$OUT/classic.log" >&2
        exit 1
    fi
    mkdir "$OUT/classic"
    python3 "$D/s3_to_c.py" "$OUT/classic.elf" "$X-objdump" "$OUT/classic/gen.h"
    "$CC" -std=gnu11 -O1 -w "${DEF[@]}" "${INC[@]}" -Dmain=target_main -c "$D/classic_target.c" -o "$OUT/classic.o"
    "$CC" -std=gnu11 -O1 -w "${DEF[@]}" -I"$OUT/classic" "${INC[@]}" "$D/classic.c" "$OUT/classic.o" "${SRC[@]}" -lm -o "$OUT/classic/run"
    "$OUT/classic/run" ${1:+compare}
else
    echo "cost/run.sh: SKIPPED Classic's outline swap, no painter or no LVGL in managed_components" >&2
fi
W="$CO/weather"
[ -f "$W/wx_layers.c" ] || exit 0
WX=("$W"/{wx_layers,wx_paint,weather_face,wx_temp,wx_shift,wx_rain,wx_faces,wx_cast,wx_wind,wx_days,wx_sun,wx_clock,wx_air}.c)
KEEP=()
for FN in weather_px weather_start weather_mercury weather_drop weather_paint; do KEEP+=("-Wl,-u,$FN"); done
if ! "$X-gcc" -O2 -std=gnu17 -Wall -Wextra -mlongcalls -ffp-contract=off -fno-builtin-memcpy -fno-builtin-memset -mdisable-hardware-atomics -ffunction-sections \
    -fno-jump-tables -fno-tree-switch-conversion -I"$W/include" "$D/weather_target.c" "${WX[@]}" -nostartfiles -Wl,--gc-sections "${KEEP[@]}" \
    -Wl,-Ttext=0x42000000 -Wl,-e,main -lm -lc -lgcc -o "$OUT/weather.elf" 2>"$OUT/weather.log"; then
    cat "$OUT/weather.log" >&2
    exit 1
fi
mkdir "$OUT/weather"
python3 "$D/s3_to_c.py" "$OUT/weather.elf" "$X-objdump" "$OUT/weather/gen.h"
"$CC" -std=gnu11 -O1 -w -Dmain=target_main -I"$W/include" -c "$D/weather_target.c" -o "$OUT/weather.o"
"$CC" -std=gnu11 -O1 -w -ffp-contract=off -I"$OUT/weather" -I"$W/include" "$D/weather.c" "$OUT/weather.o" "${WX[@]}" -lm -o "$OUT/weather/run"
"$OUT/weather/run"
