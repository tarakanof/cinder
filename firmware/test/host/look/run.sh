#!/bin/bash
set -eu
D="$(cd "$(dirname "$0")" && pwd)"
OLD="${1:?usage: look/run.sh <other firmware directory> [firmware directory]}"
NEW="${2:-$D/../../..}"
CC="${CC:-cc}"
OUT="$(mktemp -d "${TMPDIR:-/tmp}/cinder_look.XXXXXX")"
trap 'rm -rf "$OUT"' EXIT
frames() {
    local co="$1/components" def=()
    grep -q comet_cache_bytes "$co/bot_comet/include/comet.h" || def=(-DCOMET_NO_CACHE)
    "$CC" -std=c11 -D_DEFAULT_SOURCE -O2 -w ${def[@]+"${def[@]}"} -I"$co/bot/include" -I"$co/bot_comet/include" -I"$co/bot_sol/include" "$D/frames.c" \
        "$co/bot_comet/comet.c" "$co/bot_comet/comet_paint.c" "$co/bot_sol/bot_sol.c" "$co/bot_sol/bot_sol_draw.c" -lm -o "$OUT/$2"
    "$OUT/$2" sol "$OUT/$2.sol"
    "$OUT/$2" comet "$OUT/$2.comet"
}
frames "$OLD" old &
JOB=$!
frames "$NEW" new
wait "$JOB"
"$CC" -std=c11 -O2 "$D/diff.c" -o "$OUT/diff"
"$OUT/diff" sol "$OUT/old.sol" "$OUT/new.sol"
"$OUT/diff" comet "$OUT/old.comet" "$OUT/new.comet"
