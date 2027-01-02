#include "iris.h"

#include <math.h>
#include <string.h>

#define STEP_ROWS 16
#define STEPS_MAX (IRIS_H / STEP_ROWS + 2)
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

double iris_time(int radius)
{
    double before = 0, at = IRIS_S;
    if (radius <= 0) return 0;
    for (int i = 0; i < 16; i++) {
        double mid = (before + at) / 2;
        if (iris_radius(mid) < radius) before = mid;
        else at = mid;
    }
    return at;
}

double iris_lid(double since_s)
{
    double x = clamp01((since_s - 0.148) / 0.2);
    return 0.78 * (1 - x * x * (3 - 2 * x));
}

static int transfers(int w, int h)
{
    int rows = IRIS_SEND_MAX / w & ~1;
    return (h + rows - 1) / rows;
}

static int cost(int w, int h) { return w * h + transfers(w, h) * IRIS_SEND_PX; }

typedef struct {
    int y[STEPS_MAX], out[STEPS_MAX], in[STEPS_MAX];
} edge_t;

static bool slab(const edge_t *e, int i, int j, int ro, int *xo, int *xi)
{
    *xo = e->y[i] < IRIS_CY && e->y[j] > IRIS_CY ? (ro + 1) & ~1 : e->out[i] > e->out[j] ? e->out[i] : e->out[j];
    *xi = e->in[i] < e->in[j] ? e->in[i] : e->in[j];
    if (*xo > IRIS_CX) *xo = IRIS_CX;
    if (*xi < SPLIT) *xi = 0;
    return *xi < *xo;
}

int iris_rects(int from, int to, iris_rect_t out[IRIS_RECTS])
{
    int ro = to < IRIS_R ? to : IRIS_R, ri = from - IRIS_BAND, n = 0, m = 0, xo, xi;
    if (to <= from || ro <= 0 || ri >= ro) return 0;
    int y0 = (IRIS_CY - ro) & ~1, y1 = (IRIS_CY + ro + 1) & ~1;
    if (y0 < 0) y0 = 0;
    if (y1 > IRIS_H) y1 = IRIS_H;
    edge_t e;
    int best[STEPS_MAX] = {0};
    uint8_t cut[STEPS_MAX] = {0}, end[STEPS_MAX];
    for (int y = y0;; y = y + STEP_ROWS < y1 ? y + STEP_ROWS : y1) {
        int dy = y - IRIS_CY, far = ro * ro - dy * dy, near = ri > 0 ? ri * ri - dy * dy : 0;
        e.y[m] = y;
        e.out[m] = far > 0 ? ((int)ceilf(sqrtf((float)far)) + 1) & ~1 : 0;
        e.in[m++] = near > 0 ? (int)sqrtf((float)near) & ~1 : 0;
        if (y == y1) break;
    }
    for (int j = 1; j < m; j++) {
        best[j] = INT32_MAX;
        for (int i = 0; i < j; i++) {
            int c = best[i], h = e.y[j] - e.y[i];
            if (slab(&e, i, j, ro, &xo, &xi)) c += xi ? 2 * cost(xo - xi, h) : cost(2 * xo, h);
            if (c < best[j]) best[j] = c, cut[j] = (uint8_t)i;
        }
    }
    int k = 0;
    for (int j = m - 1; j > 0; j = cut[j]) end[k++] = (uint8_t)j;
    while (k--) {
        int j = end[k], i = cut[j];
        if (!slab(&e, i, j, ro, &xo, &xi)) continue;
        if (xi) out[n++] = (iris_rect_t){IRIS_CX - xo, e.y[i], IRIS_CX - xi - 1, e.y[j] - 1};
        out[n++] = (iris_rect_t){IRIS_CX + (xi ? xi : -xo), e.y[i], IRIS_CX + xo - 1, e.y[j] - 1};
    }
    return n;
}

static int area(const iris_rect_t *r) { return (r->x2 - r->x1 + 1) * (r->y2 - r->y1 + 1); }

static iris_rect_t hull(const iris_rect_t *a, const iris_rect_t *b)
{
    return (iris_rect_t){a->x1 < b->x1 ? a->x1 : b->x1, a->y1 < b->y1 ? a->y1 : b->y1, a->x2 > b->x2 ? a->x2 : b->x2, a->y2 > b->y2 ? a->y2 : b->y2};
}

int iris_rest(const iris_rect_t *a, const iris_rect_t *sent, int n, iris_rect_t out[IRIS_REST])
{
    int m = 1;
    out[0] = *a;
    for (int k = 0; k < n; k++) {
        const iris_rect_t *s = &sent[k];
        for (int i = m - 1; i >= 0; i--) {
            iris_rect_t r = out[i];
            if (s->x1 > r.x2 || s->x2 < r.x1 || s->y1 > r.y2 || s->y2 < r.y1) continue;
            bool left = s->x1 <= r.x1, right = s->x2 >= r.x2;
            if (!left && !right) continue;
            if (m + 2 > IRIS_REST) {
                out[0] = *a;
                return 1;
            }
            out[i] = out[--m];
            if (r.y1 < s->y1) out[m++] = (iris_rect_t){r.x1, r.y1, r.x2, s->y1 - 1};
            if (r.y2 > s->y2) out[m++] = (iris_rect_t){r.x1, s->y2 + 1, r.x2, r.y2};
            if (left && right) continue;
            int y1 = r.y1 > s->y1 ? r.y1 : s->y1, y2 = r.y2 < s->y2 ? r.y2 : s->y2;
            out[m++] = (iris_rect_t){left ? s->x2 + 1 : r.x1, y1, left ? r.x2 : s->x1 - 1, y2};
        }
    }
    for (int i = 0; i < m; i++)
        for (int k = i + 1; k < m; k++) {
            iris_rect_t both = hull(&out[i], &out[k]);
            if (area(&both) > area(&out[i]) + area(&out[k]) + IRIS_SEND_PX) continue;
            out[i] = both;
            out[k] = out[--m];
            k = i;
        }
    return m;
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
    const uint8_t *map, *level;
} row_t;

typedef uint32_t __attribute__((may_alias)) pair_t;

static inline uint16_t blend(uint32_t a, uint32_t b, uint32_t level)
{
    const uint32_t mask = 0x07E0F81F, half = 0x02008010;
    a = (a | a << 16) & mask;
    b = (b | b << 16) & mask;
    a = ((b << 5) + (a - b) * level + half) >> 5 & mask;
    return (uint16_t)(a | a >> 16);
}

static inline uint32_t halves_turned(uint32_t v) { return v >> 16 | v << 16; }

static inline uint32_t bytes_swapped(uint32_t v) { return (v & 0xFF00FF00) >> 8 | (v & 0x00FF00FF) << 8; }

/* Two pixels at levels l0 and l1, which are equal or `apart` (1 or -1) apart: the map takes at most one level a pixel. The first word holds red and blue of the first pixel and green of the second, the other word the rest. */
static inline __attribute__((always_inline)) uint32_t blend_two(uint32_t a, uint32_t b, uint32_t l0, uint32_t l1, int apart, bool wire)
{
    const uint32_t mask = 0x07E0F81F, half = 0x02008010;
    uint32_t a0 = a & mask, b0 = b & mask, a1 = halves_turned(a) & mask, b1 = halves_turned(b) & mask;
    uint32_t v0 = (b0 << 5) + (a0 - b0) * l0 + half, v1 = (b1 << 5) + (a1 - b1) * l1 + half;
    if (l0 != l1) {
        uint32_t g0 = ((a0 >> 21) - (b0 >> 21)) << 21, g1 = ((a1 >> 21) - (b1 >> 21)) << 21;
        v0 = apart > 0 ? v0 + g0 : v0 - g0;
        v1 = apart > 0 ? v1 - g1 : v1 + g1;
    }
    v0 = v0 >> 5 & mask;
    v1 = v1 >> 5 & mask;
    return wire ? __builtin_bswap32(halves_turned(v0) | v1) : v0 | halves_turned(v1);
}

static inline __attribute__((always_inline)) uint16_t one_out(uint16_t v, bool wire) { return wire ? (uint16_t)(v << 8 | v >> 8) : v; }

static inline __attribute__((always_inline)) void run(const row_t *w, int x, int end, const uint8_t *q, int step, bool wire)
{
    const uint16_t *fresh = w->fresh + x, *old = w->old + x;
    const uint8_t *level = w->level;
    uint16_t *out = w->out + x;
    if (x < end && x & 1) {
        *out++ = one_out(blend(*fresh++, *old++, level[*q]), wire);
        q += step;
        x++;
    }
    const uint16_t *stop = fresh + ((end - x) & ~1);
    while (fresh < stop) {
        uint32_t a = *(const pair_t *)fresh, b = *(const pair_t *)old;
        if (a == b) {
            const uint16_t *from = fresh;
            do {
                *(pair_t *)out = wire ? bytes_swapped(a) : a;
                fresh += 2, old += 2, out += 2;
                if (fresh >= stop) break;
                a = *(const pair_t *)fresh, b = *(const pair_t *)old;
            } while (a == b);
            q += step * (fresh - from);
            if (fresh >= stop) break;
        }
        uint32_t l0 = level[q[0]], l1 = level[q[step]];
        q += 2 * step;
        *(pair_t *)out = blend_two(a, b, l0, l1, -step, wire);
        fresh += 2, old += 2, out += 2;
    }
    if ((end - x) & 1) *out = one_out(blend(*fresh, *old, level[*q]), wire);
}

static int at_least(int a, int b) { return a > b ? a : b; }
static int at_most(int a, int b) { return a < b ? a : b; }

static inline __attribute__((always_inline)) void halves(const row_t *w, int x1, int x2, bool wire)
{
    int left = at_most(x2, IRIS_CX - 1), right = at_least(x1, IRIS_CX);
    if (x1 <= left) run(w, x1, left + 1, w->map + IRIS_CX - 1 - x1, -1, wire);
    if (right <= x2) run(w, right, x2 + 1, w->map + right - IRIS_CX, 1, wire);
}

static __attribute__((noinline)) void band(const row_t *w, int x1, int x2) { halves(w, x1, x2, false); }

static __attribute__((noinline)) void band_wire(const row_t *w, int x1, int x2) { halves(w, x1, x2, true); }

static int half_row(int32_t reach, int32_t yy)
{
    if (reach < yy) return -1;
    return ((int)sqrtf((float)(reach - yy)) + IRIS_W - 1) / 2;
}

static inline int next_half(int x, int32_t reach, int32_t yy)
{
    int32_t room = reach - yy, s;
    if (room < 0) return -1;
    if (x < 0) return half_row(reach, yy);
    for (s = 2 * x + 1 - IRIS_W; s >= 0 && s * s > room; s -= 2) x--;
    for (s += 2; s * s <= room; s += 2) x++;
    return x;
}

static void copy(uint16_t *out, const uint16_t *from, int x1, int x2)
{
    if (x2 >= x1 && out != from) memcpy(out + x1, from + x1, (size_t)(x2 - x1 + 1) * sizeof *out);
}

static void copy_wire(uint16_t *out, const uint16_t *from, int x1, int x2)
{
    int n = x2 - x1 + 1;
    if (n > 0) iris_wire(out + x1, from + x1, n);
}

void iris_wire(uint16_t *out, const uint16_t *from, int n)
{
    if (n > 0 && (uintptr_t)out & 2) *out++ = one_out(*from++, true), n--;
    const uint16_t *stop = from + (n & ~7);
    for (; from < stop; from += 8, out += 8) {
        const pair_t *f = (const pair_t *)from;
        pair_t *o = (pair_t *)out;
        uint32_t a = f[0], b = f[1], c = f[2], d = f[3];
        o[0] = bytes_swapped(a);
        o[1] = bytes_swapped(b);
        o[2] = bytes_swapped(c);
        o[3] = bytes_swapped(d);
    }
    for (n &= 7; n > 0; n--) *out++ = one_out(*from++, true);
}

void iris_open(iris_pages_t *p, int d)
{
    int edge = (int)lroundf(map_scale((float)d));
    p->d = d;
    for (int q = 0; q < 256; q++) {
        int level = ((uint8_t)(edge - q + SLACK) - SLACK + STEPS / 2) / STEPS;
        p->level[q] = (uint8_t)(level < 0 ? 0 : level > LEVELS ? LEVELS : level);
    }
}

typedef void (*span_fn)(uint16_t *out, const uint16_t *from, int x1, int x2);
typedef void (*band_fn)(const row_t *w, int x1, int x2);

static inline __attribute__((always_inline)) void mix(uint16_t *out, int stride, const iris_pages_t *p, const iris_rect_t *r, span_fn copy, band_fn band)
{
    int d = p->d, far = -1, near = -1;
    int32_t far_at = d > 0 ? 4 * d * d : -1, near_at = d > IRIS_BAND ? 4 * (d - IRIS_BAND) * (d - IRIS_BAND) : -1;
    if (d >= IRIS_END) far_at = near_at = 4 * IRIS_W * IRIS_W;
    for (int y = r->y1; y <= r->y2; y++, out += stride) {
        int32_t dy = 2 * y + 1 - IRIS_H, yy = dy * dy;
        int my = y >= IRIS_CY ? y - IRIS_CY : IRIS_CY - 1 - y;
        row_t w = {out - r->x1, p->fresh + y * IRIS_W, p->old + y * IRIS_W, p->map + my * IRIS_CX, p->level};
        far = next_half(far, far_at, yy);
        near = next_half(near, near_at, yy);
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

void iris_mix(uint16_t *out, int stride, const iris_pages_t *p, const iris_rect_t *r) { mix(out, stride, p, r, copy, band); }

void iris_mix_wire(uint16_t *out, int stride, const iris_pages_t *p, const iris_rect_t *r) { mix(out, stride, p, r, copy_wire, band_wire); }
