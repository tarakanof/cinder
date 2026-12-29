#!/bin/sh
set -eu
cd "$(dirname "$0")"
"${HOST_CC:-cc}" -std=c11 -D_DEFAULT_SOURCE -ffp-contract=off -O2 -Iinclude gen_art.c weather_face.c wx_temp.c wx_shift.c \
    wx_rain.c wx_faces.c wx_cast.c wx_wind.c wx_days.c wx_sun.c wx_clock.c wx_air.c -lm -o "$1/gen_art"
"$1/gen_art" > "$1/wx_art.h.tmp"
mv "$1/wx_art.h.tmp" "$1/wx_art.h"
