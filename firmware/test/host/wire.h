#pragma once

#include "display/lv_display_private.h"
#include "lvgl.h"

/* A row of a transfer as the panel shows it. The adapter swaps the bytes of RGB565 on the way out and sends RGB565_SWAPPED as it is. */
static inline void wire_row(const lv_display_t *d, uint16_t *to, const uint16_t *from, int n)
{
    bool swapped = lv_display_get_color_format((lv_display_t *)d) == LV_COLOR_FORMAT_RGB565_SWAPPED;
    for (int i = 0; i < n; i++) to[i] = swapped ? (uint16_t)(from[i] << 8 | from[i] >> 8) : from[i];
}
