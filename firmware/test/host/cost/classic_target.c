#include <math.h>
#include <string.h>

#include "bot_paint.h"
#include "bot_raster.h"
#include "core/lv_global.h"
#include "draw/sw/lv_draw_sw_mask_private.h"

#define RIM 404
#define LABEL_W 340
#define LABEL_H 116
#define GAP 118
#define DOT 86

lv_global_t lv_global;
static int s_errno;
int *__errno(void) { return &s_errno; }

static uint8_t s_heap[40000] __attribute__((aligned(8)));
static size_t s_used;
void *lv_malloc(size_t n)
{
    void *p = s_heap + s_used;
    s_used += (n + 7) & ~(size_t)7;
    return s_used <= sizeof s_heap ? p : NULL;
}
void *lv_malloc_zeroed(size_t n)
{
    void *p = lv_malloc(n);
    if (p) memset(p, 0, n);
    return p;
}
void lv_free(void *p) { (void)p; }
void lv_memset(void *d, uint8_t v, size_t n) { memset(d, v, n); }

static uint16_t s_frame[IRIS_W * IRIS_H] __attribute__((aligned(4))), s_rim[RIM * RIM] __attribute__((aligned(4)));
static uint32_t s_scratch[LABEL_W * LABEL_H];
static uint16_t s_label[LABEL_W * LABEL_H * 3 / 2];
static uint8_t s_eye[2][64 * 84], s_glint[118 * 110];
static bot_raster_scratch_t s_work;
static bp_ring_t s_was, s_is;
static bp_boxes_t s_dirty, s_ring_boxes;
static bp_layers_t s_layers;
static lv_draw_sw_mask_radius_param_t s_mask[2];
static int s_w, s_h;
#ifdef BP_NO_INK
static uint8_t s_kept[LABEL_W * LABEL_H];
#else
static bp_ink_t s_ink[LABEL_H], s_shown[LABEL_H];
#endif

uint16_t *classic_px(void) { return s_frame; }

static void eye(int e)
{
    float x[2] = {28 + 4 * (float)e, 36 - 4 * (float)e}, y[2] = {18, 66};
    int seg = 0;
    bot_raster_stroke(&s_work, 0, s_eye[e], 64, 84, 0, 0, x, y, 1, &seg, 14.5f, 0xF4F4F2, 1);
}

/* Letters on the lower arc and a tool icon over them, where the label of the knob run has them. */
static void letters(void)
{
    for (int i = 0; i < 6; i++) {
        float a = ((float)i - 2.5f) * 0.118f, cx = LABEL_W / 2 + 165 * sinf(a), cy = 165 * cosf(a) - 79, c = cosf(a), s = sinf(a);
        for (int y = 0; y < LABEL_H; y++)
            for (int x = 0; x < LABEL_W; x++) {
                float dx = (float)x - cx, dy = (float)y - cy, u = dx * c - dy * s, v = dx * s + dy * c, d = fmaxf(fabsf(u) - 8, fabsf(v) - 11);
                if (d < 0 && d > -4) s_scratch[y * LABEL_W + x] = (uint32_t)(255 * fminf(1, -d)) << 24 | 0x17B6C4;
            }
    }
    for (int y = 27; y < 67; y++)
        for (int x = LABEL_W / 2 - 32; x < LABEL_W / 2 + 32; x++) s_scratch[y * LABEL_W + x] = (x ^ y) & 24 ? 0xFFDE7356 : 0;
}

int classic_start(int badge)
{
    static float x[193], y[193];
    static int segs[192];
    memset(&lv_global, 0, sizeof lv_global);
    memset(&s_layers, 0, sizeof s_layers);
    memset(s_scratch, 0, sizeof s_scratch);
    s_used = 0;
    for (int i = 0; i < 192; i++) {
        float a = (float)i * 0.032724923f;
        x[i] = 202 + 195.7f * sinf(a);
        y[i] = 202 - 195.7f * cosf(a);
        segs[i] = i;
    }
    x[192] = x[0];
    y[192] = y[0];
    bot_raster_stroke(&s_work, s_rim, 0, RIM, RIM, 0, 0, x, y, 192, segs, 4.5f, 0x2EE85E, 1);
    bp_ring_scan(&s_is, s_rim, 34, 30, RIM, RIM);
    s_was = s_is;
    eye(0);
    eye(1);
    for (int i = 0; i < 118 * 110; i++) s_glint[i] = (uint8_t)(i % 118 + i / 118 > 200 ? i : 0);
    letters();
    s_layers.page = (iris_rect_t){0, 0, IRIS_W - 1, IRIS_H - 1};
    s_layers.rim.x = 34, s_layers.rim.y = 30, s_layers.rim.w = s_layers.rim.h = RIM, s_layers.rim.px = s_rim;
    s_layers.ring = &s_is;
    for (int e = 0; e < 2; e++) s_layers.eye[e] = (bp_mask_t){180 + 92 * e, 200, 64, 84, s_eye[e], 0xF79E};
    s_layers.glint = (bp_mask_t){300, 290, 118, 110, s_glint, 0xDFFB};
    for (int i = 0; badge && i < 2; i++) {
        const int d = i ? DOT : GAP;
        lv_area_t a = {371 - d / 2, 98 - d / 2, 371 + d / 2 - 1, 98 + d / 2 - 1};
        s_layers.disc[i] = (bp_disc_t){a.x1, a.y1, d, i ? 0x2F4B : 0, &s_mask[i]};
        lv_draw_sw_mask_radius_init(&s_mask[i], &a, d / 2, false);
    }
    for (int i = 0; i < IRIS_W * IRIS_H; i++) s_frame[i] = 0x1234;
    return 0;
}

/* The search for the areas a new outline of the same shape reports. */
int classic_boxes(void)
{
    bp_ring_boxes(&s_was, &s_is, &s_ring_boxes);
    int sum = 0;
    for (int i = 0; i < s_ring_boxes.n; i++) sum = sum * 31 + s_ring_boxes.r[i].x1 + s_ring_boxes.r[i].y2 * 7;
    return sum;
}

/* The finished letters become the label the page shows. */
int classic_label(void)
{
    int x0 = 126, y0 = 18;
    s_w = 90, s_h = 90;
    uint8_t *alpha = (uint8_t *)(s_label + s_w * s_h);
#ifdef BP_NO_INK
    for (int y = 0; y < s_h; y++)
        for (int x = 0; x < s_w; x++) {
            uint32_t c = s_scratch[(y0 + y) * LABEL_W + x0 + x];
            s_label[y * s_w + x] = (uint16_t)(((c >> 8) & 0xF800) | ((c >> 5) & 0x07E0) | ((c >> 3) & 0x001F));
            alpha[y * s_w + x] = (uint8_t)(c >> 24);
        }
    memcpy(s_kept, alpha, (size_t)(s_w * s_h));
#else
    bp_ink_copy(s_label, alpha, s_shown, s_scratch, LABEL_W, s_ink, &(iris_rect_t){x0, y0, x0 + s_w - 1, y0 + s_h - 1});
    s_layers.label.ink = s_shown;
#endif
    s_layers.label.x = 66 + x0, s_layers.label.y = 312 + y0, s_layers.label.w = s_w, s_layers.label.h = s_h;
    s_layers.label.px = s_label;
    s_layers.label.a = alpha;
    return s_w * s_h;
}

/* Once the last letter is drawn. */
int classic_bounds(void)
{
#ifdef BP_NO_INK
    int x0 = LABEL_W, y0 = LABEL_H, x1 = -1, y1 = -1;
    for (int y = 0; y < LABEL_H; y++)
        for (int x = 0; x < LABEL_W; x++)
            if (s_scratch[y * LABEL_W + x] >> 24) {
                if (x < x0) x0 = x;
                if (x > x1) x1 = x;
                if (y < y0) y0 = y;
                if (y > y1) y1 = y;
            }
#else
    iris_rect_t b = bp_ink_scan(s_ink, s_scratch, LABEL_W, LABEL_H);
    int x0 = b.x1, y0 = b.y1, x1 = b.x2, y1 = b.y2;
#endif
    return x0 + y0 * 1000 + x1 * 1000000 + y1;
}

/* What the frame of the swap repaints, eight rows at a time: outline, label, eyes and badge. */
int classic_paint(int from)
{
    static const iris_rect_t BOX[] = {{192, 330, 281, 419}, {180, 200, 243, 283}, {272, 200, 335, 283}, {312, 40, 429, 157}};
    int px = 0;
    if (from >= IRIS_H) return 0;
    for (int y = from; y < from + 8 && y < IRIS_H; y++) {
        uint16_t *out = s_frame + y * IRIS_W;
        int x1[4], x2[4], n = bp_ring_spans(&s_was, &s_is, y, x1, x2);
        for (int i = 0; i < 3 + (s_layers.disc[0].d > 0); i++) {
            if (y < BOX[i].y1 || y > BOX[i].y2) continue;
            bp_row(&s_layers, out, y, BOX[i].x1, BOX[i].x2);
            px += BOX[i].x2 - BOX[i].x1 + 1;
        }
        for (int i = 0; i < n; i++) {
            bp_row(&s_layers, out, y, x1[i], x2[i]);
            px += x2[i] - x1[i] + 1;
        }
    }
    return px + 1;
}

int main(void) { return classic_start(1) + classic_boxes() + classic_bounds() + classic_label() + classic_paint(0) + classic_px()[0]; }
