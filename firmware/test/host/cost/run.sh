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
