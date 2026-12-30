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
"$X-gcc" -O2 -std=gnu17 -Wall -Wextra -Wno-sign-compare -mlongcalls -fno-builtin-memcpy -fno-builtin-memset -mdisable-hardware-atomics -ffunction-sections \
    -fno-jump-tables -fno-tree-switch-conversion ${OLD[@]+"${OLD[@]}"} -I"$CO/bot/include" -I"$CO/bot_comet/include" -I"$CO/bot_sol/include" \
    "$D/target.c" "$CO/bot_comet/comet.c" "$CO/bot_comet/comet_paint.c" "$CO/bot_sol/bot_sol.c" "$CO/bot_sol/bot_sol_draw.c" \
    -nostartfiles -Wl,-Ttext=0x42000000 -Wl,-e,main -lm -lc -lgcc -o "$OUT/target.elf"
python3 "$D/s3_to_c.py" "$OUT/target.elf" "$X-objdump" "$OUT/gen.h"
"$CC" -std=gnu11 -O1 -w -I"$OUT" "$D/cost.c" -lm -o "$OUT/cost"
"$OUT/cost" ${1:+compare}
