#pragma once

#include <string.h>

#include "comet.h"
#include "lvgl.h"

typedef void (*text_px_t)(int x, int y, int a, void *arg);

/* One centred line in face pixels; y is the line's middle. Montserrat, as the firmware's labels. */
static int text_line(const char *s, const lv_font_t *f, int y, text_px_t put, void *arg)
{
    static uint8_t store[8192 + LV_DRAW_BUF_ALIGN];
    int w = 0;
    uint32_t cp[32];
    int n = 0;
    for (const char *p = s; *p && n < 31;) {
        if (!strncmp(p, "•", 3)) {
            cp[n++] = 0x2022;
            p += 3;
        } else {
            cp[n++] = (uint8_t)*p++;
        }
    }
    cp[n] = 0;
    for (int i = 0; i < n; i++) w += lv_font_get_glyph_width(f, cp[i], cp[i + 1]);
    int pen = COMET_SIZE / 2 - w / 2, base = y + (f->line_height + 1) / 2 - f->base_line;
    for (int i = 0; i < n; i++) {
        lv_font_glyph_dsc_t g;
        if (!lv_font_get_glyph_dsc(f, &g, cp[i], cp[i + 1])) return -1;
        lv_draw_buf_t b;
        uint32_t stride = lv_draw_buf_width_to_stride(g.box_w, LV_COLOR_FORMAT_A8);
        if (g.box_w && g.box_h) {
            uint8_t *px = (uint8_t *)(((uintptr_t)store + LV_DRAW_BUF_ALIGN - 1) / LV_DRAW_BUF_ALIGN * LV_DRAW_BUF_ALIGN);
            if (lv_draw_buf_init(&b, g.box_w, g.box_h, LV_COLOR_FORMAT_A8, stride, px, 8192) != LV_RESULT_OK) return -1;
            if (!lv_font_get_glyph_bitmap(&g, &b)) return -1;
            for (int gy = 0; gy < g.box_h; gy++)
                for (int gx = 0; gx < g.box_w; gx++)
                    if (px[gy * (int)stride + gx]) put(pen + g.ofs_x + gx, base - g.ofs_y - g.box_h + gy, px[gy * (int)stride + gx], arg);
        }
        pen += g.adv_w;
    }
    return w;
}
