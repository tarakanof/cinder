#!/bin/sh
set -eu
cd "$(dirname "$0")"
"${HOST_CC:-cc}" -std=c11 -D_DEFAULT_SOURCE -ffp-contract=off -O2 -Iinclude gen_glint.c ring_glint.c -lm -o "$1/gen_glint"
"$1/gen_glint" > "$1/glint_art.h.tmp"
mv "$1/glint_art.h.tmp" "$1/glint_art.h"
