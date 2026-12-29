#include "iris.h"

#include <math.h>
#include <string.h>

#define SLAB 48
#define SPLIT 24
#define LEVELS 32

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

static uint16_t mix(uint32_t fresh, uint32_t old, uint32_t level)
{
    const uint32_t mask = 0x07E0F81F;
    fresh = (fresh | fresh << 16) & mask;
    old = (old | old << 16) & mask;
    uint32_t c = (fresh * level + old * (LEVELS - level) + 0x02008010) >> 5 & mask;
    return (uint16_t)(c | c >> 16);
}

static void band(uint16_t *px, const uint16_t *src, int x1, int x2, int32_t yy, const int32_t *reach)
{
    int32_t dx = 2 * x1 + 1 - IRIS_W, rr = dx * dx + yy;
    int level = LEVELS / 2;
    for (int x = x1; x <= x2; x++, px++, src++) {
        while (level < LEVELS && rr <= reach[level + 1]) level++;
        while (level > 0 && rr > reach[level]) level--;
        if (*px != *src) *px = mix(*px, *src, (uint32_t)level);
        rr += 4 * dx + 4;
        dx += 2;
    }
}

static int half_row(int32_t reach, int32_t yy)
{
    if (reach < yy) return -1;
    return ((int)sqrtf((float)(reach - yy)) + IRIS_W - 1) / 2;
}

static void old_row(uint16_t *px, const uint16_t *src, int x1, int x2)
{
    if (x2 >= x1) memcpy(px, src, (size_t)(x2 - x1 + 1) * sizeof *px);
}

void iris_blend(uint16_t *px, const uint16_t *src, const iris_rect_t *r, int d)
{
    if (d >= IRIS_END) return;
    int32_t reach[LEVELS + 1];
    for (int k = 1; k <= LEVELS; k++) {
        float v = 2 * ((float)d - IRIS_BAND * ((float)k - 0.5f) / LEVELS);
        reach[k] = v > 0 ? (int32_t)(v * v) : -1;
    }
    int w = r->x2 - r->x1 + 1;
    for (int y = r->y1; y <= r->y2; y++, px += w) {
        const uint16_t *old = src + y * IRIS_W;
        int32_t dy = 2 * y + 1 - IRIS_H, yy = dy * dy;
        int out = half_row(reach[1], yy), in = half_row(reach[LEVELS], yy);
        if (out < 0) {
            old_row(px, old + r->x1, r->x1, r->x2);
            continue;
        }
#define ROW(fn, a, b, ...) do { \
        int p = (a) > r->x1 ? (a) : r->x1, q = (b) < r->x2 ? (b) : r->x2; \
        if (p <= q) fn(px + p - r->x1, old + p, p, q, ##__VA_ARGS__); \
    } while (0)
        ROW(old_row, 0, IRIS_W - 2 - out);
        ROW(old_row, out + 1, IRIS_W - 1);
        if (in < IRIS_CX) {
            ROW(band, IRIS_W - 1 - out, out, yy, reach);
        } else {
            ROW(band, IRIS_W - 1 - out, IRIS_W - 2 - in, yy, reach);
            ROW(band, in + 1, out, yy, reach);
        }
#undef ROW
    }
}
