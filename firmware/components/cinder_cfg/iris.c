#include "iris.h"

#include <math.h>
#include <string.h>

#define SLAB 48
#define SPLIT 24
#define LEVELS 32
#define STEPS 4
#define SLACK 16

static double clamp01(double x) { return x < 0 ? 0 : x > 1 ? 1 : x; }

int iris_radius(double since_s)
{
    double u = clamp01(since_s / IRIS_S);
    return (int)lround(IRIS_END * u * u * u * (10 - 15 * u + 6 * u * u));
}

double iris_lid(double since_s)
{
    double x = clamp01((since_s - 0.148) / 0.2);
    return 0.78 * (1 - x * x * (3 - 2 * x));
}

int iris_rects(int from, int to, iris_rect_t out[IRIS_RECTS])
{
    int ro = to < IRIS_R ? to : IRIS_R, ri = from - IRIS_BAND, n = 0;
    if (to <= from || ro <= 0 || ri >= ro) return 0;
    int y0 = (IRIS_CY - ro) & ~1, y1 = (IRIS_CY + ro + 1) & ~1;
    if (y0 < 0) y0 = 0;
    if (y1 > IRIS_H) y1 = IRIS_H;
    for (int y = y0; y < y1; y += SLAB) {
        int end = y + SLAB < y1 ? y + SLAB : y1, a = y - IRIS_CY, b = end - IRIS_CY;
        int near = a <= 0 && b >= 0 ? 0 : a > 0 ? a : -b, far = -a > b ? -a : b;
        int xo = ((int)ceilf(sqrtf((float)(ro * ro - near * near))) + 1) & ~1;
        int xi = ri > far ? (int)sqrtf((float)(ri * ri - far * far)) & ~1 : 0;
        if (xo > IRIS_CX) xo = IRIS_CX;
        if (!xo) continue;
        if (xi < SPLIT) {
            out[n++] = (iris_rect_t){IRIS_CX - xo, y, IRIS_CX + xo - 1, end - 1};
        } else if (xi < xo) {
            out[n++] = (iris_rect_t){IRIS_CX - xo, y, IRIS_CX - xi - 1, end - 1};
            out[n++] = (iris_rect_t){IRIS_CX + xi, y, IRIS_CX + xo - 1, end - 1};
        }
    }
    return n;
}

static float map_scale(float r) { return r * STEPS * LEVELS / IRIS_BAND; }

void iris_map(uint8_t *map)
{
    for (int y = 0; y <= IRIS_CY; y++)
        for (int x = 0; x < IRIS_CX; x++) {
            float dx = (float)x + 0.5f, dy = (float)y + 0.5f;
            *map++ = (uint8_t)(int)lroundf(map_scale(sqrtf(dx * dx + dy * dy)));
        }
}

typedef struct {
    uint16_t *out;
    const uint16_t *fresh, *old;
    const uint8_t *map;
    int edge;
} row_t;

static void blend(const row_t *w, int x1, int x2, const uint8_t *q, int step)
{
    const uint32_t mask = 0x07E0F81F, half = 0x02008010;
    for (int x = x1; x <= x2; x++, q += step) {
        uint32_t a = w->fresh[x], b = w->old[x];
        if (a != b) {
            int level = ((uint8_t)(w->edge - *q + SLACK) - SLACK + STEPS / 2) / STEPS;
            if (level < 0) level = 0;
            if (level > LEVELS) level = LEVELS;
            a = (a | a << 16) & mask;
            b = (b | b << 16) & mask;
            a = ((b << 5) + (a - b) * (uint32_t)level + half) >> 5 & mask;
            a |= a >> 16;
        }
        w->out[x] = (uint16_t)a;
    }
}

static int at_least(int a, int b) { return a > b ? a : b; }
static int at_most(int a, int b) { return a < b ? a : b; }

static void band(const row_t *w, int x1, int x2)
{
    int left = at_most(x2, IRIS_CX - 1), right = at_least(x1, IRIS_CX);
    if (x1 <= left) blend(w, x1, left, w->map + IRIS_CX - 1 - x1, -1);
    if (right <= x2) blend(w, right, x2, w->map + right - IRIS_CX, 1);
}

static int half_row(int32_t reach, int32_t yy)
{
    if (reach < yy) return -1;
    return ((int)sqrtf((float)(reach - yy)) + IRIS_W - 1) / 2;
}

static void copy(uint16_t *out, const uint16_t *from, int x1, int x2)
{
    if (x2 >= x1 && out != from) memcpy(out + x1, from + x1, (size_t)(x2 - x1 + 1) * sizeof *out);
}

void iris_mix(uint16_t *out, int stride, const iris_pages_t *p, const iris_rect_t *r, int d)
{
    int32_t far_at = d > 0 ? 4 * d * d : -1, near_at = d > IRIS_BAND ? 4 * (d - IRIS_BAND) * (d - IRIS_BAND) : -1;
    if (d >= IRIS_END) far_at = near_at = 4 * IRIS_W * IRIS_W;
    int edge = (int)lroundf(map_scale((float)d));
    for (int y = r->y1; y <= r->y2; y++, out += stride) {
        int32_t dy = 2 * y + 1 - IRIS_H, yy = dy * dy;
        int my = y >= IRIS_CY ? y - IRIS_CY : IRIS_CY - 1 - y;
        row_t w = {out - r->x1, p->fresh + y * IRIS_W, p->old + y * IRIS_W, p->map + my * IRIS_CX, edge};
        int far = half_row(far_at, yy), near = half_row(near_at, yy);
        if (far < 0) {
            copy(w.out, w.old, r->x1, r->x2);
            continue;
        }
        int far_l = IRIS_W - 1 - far, near_l = IRIS_W - 1 - near;
        copy(w.out, w.old, r->x1, at_most(far_l - 1, r->x2));
        copy(w.out, w.old, at_least(far + 1, r->x1), r->x2);
        if (near < IRIS_CX) {
            band(&w, at_least(far_l, r->x1), at_most(far, r->x2));
            continue;
        }
        band(&w, at_least(far_l, r->x1), at_most(near_l - 1, r->x2));
        copy(w.out, w.fresh, at_least(near_l, r->x1), at_most(near, r->x2));
        band(&w, at_least(near + 1, r->x1), at_most(far, r->x2));
    }
}
