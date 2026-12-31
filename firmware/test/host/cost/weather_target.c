#include <errno.h>
#include <string.h>

#include "wx_layers.h"
#include "wx_paint.h"

#define BUF_PX (472 * 60)
#define DIGIT_W 56
#define DIGIT_H 70

static uint16_t s_buf[BUF_PX] __attribute__((aligned(4))), s_bg[WX_FACE * WX_FACE] __attribute__((aligned(4))), s_lut[WX_RING_LUT];
static uint8_t s_scene[260000] __attribute__((aligned(4))), s_hero[WX_HERO_BOX * WX_HERO_BOX * 3] __attribute__((aligned(4)));
static uint16_t s_thermo[WX_THERMO_W * WX_THERMO_H * 3 / 2], s_marker[WX_MARKER * WX_MARKER * 3 / 2], s_drop[WX_DROP_BOX * WX_DROP_BOX * 3 / 2];
static uint8_t s_digit[DIGIT_W * DIGIT_H / 2];
static wx_ring_t s_ring;
static wx_layer_t s_layer[24];
static int s_n, s_errno;

int *__errno(void) { return &s_errno; }

uint16_t *weather_px(void) { return s_buf; }

static wx_img_t image(uint16_t *px, int w, int h) { return (wx_img_t){.px = px, .a = (uint8_t *)(px + w * h), .w = w, .h = h}; }

static void add(int kind, int opa, int x, int y, int w, int h, const void *px, const uint8_t *a)
{
    s_layer[s_n++] = (wx_layer_t){(int16_t)x, (int16_t)y, (int16_t)(x + w - 1), (int16_t)(y + h - 1), (int16_t)x, (int16_t)y, (int16_t)w,
                                  (uint8_t)kind, (uint8_t)opa, 0x8E8D, px, a};
}

int weather_mercury(int q)
{
    wx_img_t im = image(s_thermo, WX_THERMO_W, WX_THERMO_H);
    wx_paint_mercury(&im, (float)q / 2, 0x8AD07A);
    return WX_THERMO_W * WX_THERMO_H;
}

int weather_drop(int q)
{
    wx_img_t im = image(s_drop, WX_DROP_BOX, WX_DROP_BOX);
    wx_paint_drop(&im, (float)q / 4);
    return WX_DROP_BOX * WX_DROP_BOX;
}

/* An overcast Temperature face with its sprites at opa and the page at face; the value is two rings as wide and heavy as the 96 px digits. */
int weather_start(int opa, int face)
{
    if (!s_bg[0] && !s_scene[0] && !s_ring.nrun) {
        const wx_temp_t t = {.have = true, .value = 13, .has_range = true, .lo = 9, .hi = 14, .cloud_band = 4, .face = WXF_TEMP};
        const wx_bake_buf_t b = {.bg = s_bg, .lut = s_lut, .ring = &s_ring, .hero = s_hero, .scene = s_scene};
        static wx_bake_out_t out;
        wx_bake(&t, WX_BAKE_FULL, &b, &out);
        for (int i = 0; i < out.nclouds; i++) {
            const wx_box_t c = out.cloud[i];
            const int w = c.x1 - c.x0, h = c.y1 - c.y0;
            const uint8_t *px = s_scene + out.cloud_at[i];
            s_n = i + 1;
            add(WX_LAYER_IMAGE, 0, 3 + c.x0, c.y0, w, h, px, px + w * h * 2);
        }
        wx_img_t m = image(s_marker, WX_MARKER, WX_MARKER);
        wx_paint_marker(&m);
        for (int y = 0; y < DIGIT_H; y++)
            for (int x = 0; x < DIGIT_W; x++) {
                const int dx = 2 * x - DIGIT_W, dy = (2 * y - DIGIT_H) * DIGIT_W / DIGIT_H, r = dx * dx + dy * dy, i = y * DIGIT_W + x;
                const int v = r > 52 * 52 || r < 34 * 34 ? 0 : r > 49 * 49 || r < 37 * 37 ? 7 : 15;
                s_digit[i / 2] |= (uint8_t)(i & 1 ? v : v << 4);
            }
        weather_mercury(280);
        s_layer[0] = (wx_layer_t){3, 0, 3 + WX_FACE - 1, WX_FACE - 1, 3, 0, WX_FACE, WX_LAYER_COPY, 255, 0, s_bg, NULL};
        add(WX_LAYER_IMAGE, 255, 3 + WX_THERMO_X, WX_THERMO_Y, WX_THERMO_W, WX_THERMO_H, s_thermo, (uint8_t *)(s_thermo + WX_THERMO_W * WX_THERMO_H));
        add(WX_LAYER_GLYPH, 255, 186, 217, DIGIT_W, DIGIT_H, NULL, s_digit);
        add(WX_LAYER_GLYPH, 255, 246, 217, DIGIT_W, DIGIT_H, NULL, s_digit);
        add(WX_LAYER_IMAGE, 255, 436, 182, WX_MARKER, WX_MARKER, s_marker, (uint8_t *)(s_marker + WX_MARKER * WX_MARKER));
    }
    s_layer[0].opa = (uint8_t)face;
    for (int i = 1; i < s_n; i++) s_layer[i].opa = (uint8_t)(i <= 4 ? opa * face / 255 : face);
    return s_n;
}

/* Rows of the n-th transfer of box i of what a heavy frame, a light one and a step of the whole page's fade send, and of the page kept for the iris; 0 and less after the last. */
int weather_paint(int scene, int i, int n)
{
    static const int16_t BOX[4][6][4] = {
        {{2, 68, 209, 199}, {258, 56, 469, 187}, {224, 106, 267, 181}, {186, 216, 303, 287}, {436, 182, 471, 219}},
        {{224, 106, 267, 181}, {186, 216, 303, 287}, {436, 182, 471, 219}},
        {{2, 0, 469, 465}},
        {{0, 0, 471, 465}},
    };
    const int16_t *r = BOX[scene][i];
    if (i >= 6 || !r[2]) return -1;
    int w = r[2] - r[0] + 1, rows = BUF_PX / w & ~1, y = r[1] + n * rows, left = r[3] - y + 1, h = left < rows ? left : rows;
    if (h <= 0) return 0;
    wx_layers_paint(s_layer, s_n, s_buf, r[0], y, r[2], y + h - 1);
    return w * h;
}

int main(void) { return weather_start(0, 0) + weather_mercury(0) + weather_drop(0) + weather_paint(0, 0, 0) + weather_px()[0]; }
