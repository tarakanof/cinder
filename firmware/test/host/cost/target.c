#include <errno.h>
#include <math.h>

#include "bot_raster.h"
#include "bot_sol.h"
#include "comet.h"
#include "iris.h"

#define BUF_PX (472 * 60)
#define ARRIVING 2

static comet_t s_comet;
static comet_dirty_t s_comet_dirty;
static bot_sol_t s_sol;
static bot_sol_dirty_t s_sol_dirty;
static uint16_t s_buf[BUF_PX] __attribute__((aligned(4)));
static uint8_t s_cache[460000] __attribute__((aligned(4)));
static uint16_t s_old[IRIS_W * IRIS_H] __attribute__((aligned(4))), s_new[IRIS_W * IRIS_H] __attribute__((aligned(4)));
static uint8_t s_map[IRIS_MAP_BYTES];
static iris_pages_t s_pages = {.fresh = s_new, .old = s_old, .map = s_map};
static iris_rect_t s_ring[64];
static int s_radius;
static int s_errno;

int *__errno(void) { return &s_errno; }

uint16_t *target_px(void) { return s_buf; }

void comet_start(void)
{
#ifdef COMET_NO_CACHE
    comet_init(&s_comet, 0);
#else
    comet_init(&s_comet, s_cache, sizeof s_cache, 0);
#endif
}

int comet_step(int us, int mood, int text)
{
    comet_pose_t p = {.mood = (bot_mood_t)mood, .text = text};
    if (text == ARRIVING) p.arriving = p.gaze_on = true, p.lids = 0.4f + 0.38f * sinf(us * 9e-6f);
#ifndef COMET_NO_FINE
    p.fine = text == ARRIVING;
#endif
    comet_update(&s_comet, &p, us * 1e-6, &s_comet_dirty);
    return s_comet_dirty.n;
}

/* Rows of the n-th buffer of an area h high and w wide, as LVGL cuts it; 0 and less after the last. */
static int part(int h, int w, int n)
{
    int rows = BUF_PX / w & ~1, left = h - n * rows;
    return left < rows ? left : rows;
}

int comet_paint(int i, int n)
{
    comet_rect_t r = s_comet_dirty.r[i];
    int h = part(r.h, r.w, n);
    if (h <= 0) return 0;
    comet_rect_t a = {r.x, r.y + n * (BUF_PX / r.w & ~1), r.w, h};
    comet_draw(&s_comet, &(comet_dst_t){s_buf, a.w, a}, &a);
    return a.w * a.h;
}

/* The last step's areas as an iris paints them into the page, in blocks of `rows` rows with the page `off` rows lower. Returns the calls. */
int comet_blocks(int rows, int off)
{
    const comet_dst_t dst = {s_new, IRIS_W, {-3, -off, IRIS_W, IRIS_H}};
    int calls = 0;
    for (int y = -off; y < IRIS_H - off; y += rows)
        for (int i = 0; i < s_comet_dirty.n; i++) {
            comet_rect_t r = s_comet_dirty.r[i];
            int end = r.y + r.h < y + rows ? r.y + r.h : y + rows;
            if (r.y < y) r.y = y;
            r.h = end - r.y;
            if (r.h > 0) comet_draw(&s_comet, &dst, &r), calls++;
        }
    return calls;
}

void sol_start(void) { bot_sol_init(&s_sol, s_cache, sizeof s_cache); }

int sol_step(int us, int mood, int text)
{
    float t = us * 1e-6f;
    bot_sol_input_t in = {.t = us * 1e-6, .mood = (bot_mood_t)mood, .pose = text ? BOT_SOL_STATUS : BOT_SOL_FACE,
                          .gaze_x = 0.4f * sinf(t * 1.1f), .gaze_y = 0.3f * sinf(t * 0.7f)};
    if (text == ARRIVING) in.areas = 1, in.arrival = 0.4f + 0.38f * sinf(t * 9);
    s_sol_dirty = bot_sol_step(&s_sol, &in);
    return s_sol_dirty.n;
}

/* As comet_blocks, for Sol. */
int sol_blocks(int rows, int off)
{
    const bot_sol_target_t dst = {s_new, IRIS_W, -3, -off, IRIS_W, IRIS_H};
    int calls = 0;
    for (int y = -off; y < IRIS_H - off; y += rows)
        for (int i = 0; i < s_sol_dirty.n; i++) {
            bot_sol_box_t r = s_sol_dirty.box[i];
            int end = r.y + r.h < y + rows ? r.y + r.h : y + rows;
            if (r.y < y) r.y = y;
            r.h = end - r.y;
            if (r.h > 0) bot_sol_draw(&s_sol, &dst, &r), calls++;
        }
    return calls;
}

int sol_paint(int i, int n)
{
    bot_sol_box_t r = s_sol_dirty.box[i];
    int h = part(r.h, r.w, n);
    if (h <= 0) return 0;
    bot_sol_box_t a = {r.x, r.y + n * (BUF_PX / r.w & ~1), r.w, h};
    bot_sol_draw(&s_sol, &(bot_sol_target_t){s_buf, a.w, a.x, a.y, a.w, a.h}, &a);
    return a.w * a.h;
}

/* Two pages of noise; of each 32 pixels in a row, the first `same` are equal on both. */
int iris_start(int same)
{
    uint32_t v = 1;
    for (int i = 0; i < IRIS_W * IRIS_H; i++) {
        v = v * 1664525 + 1013904223;
        s_new[i] = (uint16_t)(v >> 16);
        s_old[i] = i % 32 < same ? s_new[i] : (uint16_t)(v >> 8);
    }
    iris_map(s_map);
    return 0;
}

int iris_ring(int from, int to)
{
    s_radius = to;
#ifndef IRIS_NO_OPEN
    iris_open(&s_pages, to);
#endif
    return iris_rects(from, to, s_ring);
}

/* wire: in the panel's byte order, as it is sent. */
int iris_paint(int i, int n, int wire)
{
    iris_rect_t r = s_ring[i];
    int w = r.x2 - r.x1 + 1, h = part(r.y2 - r.y1 + 1, w, n);
    if (h <= 0) return 0;
    r.y1 += n * (BUF_PX / w & ~1);
    r.y2 = r.y1 + h - 1;
#ifdef IRIS_NO_OPEN
    iris_mix(s_buf, w, &s_pages, &r, s_radius);
#else
#ifndef IRIS_NO_WIRE
    if (wire) iris_mix_wire(s_buf, w, &s_pages, &r);
    else
#endif
        iris_mix(s_buf, w, &s_pages, &r);
#endif
    (void)wire;
    return w * h;
}

static bot_raster_scratch_t s_scratch;
static uint8_t s_alpha[128 * 128];

/* Classic's outline, round or the error triangle: 192 points, 9 px wide, 404 x 404. */
int raster_outline(int triangle)
{
    static float x[193], y[193];
    static int segs[192];
    for (int i = 0; i < 192; i++) {
        float a = (float)i * 0.032724923f, u = (float)(i % 64) / 64;
        static const float VX[] = {202, 26, 378, 202}, VY[] = {24, 340, 340, 24};
        x[i] = triangle ? VX[i / 64] + (VX[i / 64 + 1] - VX[i / 64]) * u : 202 + 195.7f * sinf(a);
        y[i] = triangle ? VY[i / 64] + (VY[i / 64 + 1] - VY[i / 64]) * u : 202 - 195.7f * cosf(a);
        segs[i] = i;
    }
    x[192] = x[0];
    y[192] = y[0];
    bot_raster_stroke(&s_scratch, s_new, 0, 404, 404, 0, 0, x, y, 192, segs, 4.5f, 0x2EE85E, 1);
    return 404 * 404;
}

/* A happy eye: an arc of 16 points. */
int raster_eye(void)
{
    float x[16], y[16];
    int segs[15];
    for (int i = 0; i < 16; i++) {
        float a = -1.2f + 0.16f * (float)i;
        x[i] = 64 + 36 * sinf(a);
        y[i] = 90 - 40 * cosf(a);
        if (i < 15) segs[i] = i;
    }
    bot_raster_stroke(&s_scratch, 0, s_alpha, 128, 128, 0, 0, x, y, 15, segs, 13, 0xF4F4F2, 1);
    return 128 * 128;
}

int raster_row(int eye, int y)
{
    int w = eye ? 128 : 404;
    if (y >= w) return 0;
    for (int i = 0; i < w; i++) s_buf[i] = eye ? s_alpha[y * w + i] << 5 : s_new[y * w + i];
    return w;
}

int main(void)
{
    comet_start();
    sol_start();
    return comet_blocks(24, 0) + raster_outline(0) + raster_eye() + raster_row(0, 0) + iris_start(0) + iris_ring(0, 9) + iris_paint(0, 0, 0) + iris_paint(0, 0, 1) + comet_step(0, 0, 0) + comet_paint(0, 0) + sol_step(0, 0, 0) + sol_blocks(24, 0) + sol_paint(0, 0) + target_px()[0];
}
