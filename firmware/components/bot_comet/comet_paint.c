#include <math.h>
#include <stddef.h>
#include <string.h>

#include "comet_priv.h"

#define INK(rgb) ((ink_t){(uint16_t)((((rgb) >> 16) & 0xFF) * 7936 / 255), (uint16_t)((((rgb) >> 8) & 0xFF) * 16128 / 255), \
                          (uint16_t)(((rgb) & 0xFF) * 7936 / 255)})
#define SKY_PX (4 * 4 * COMET_SKY_N)
#define SKY_BYTES (SKY_PX * sizeof(uint16_t))
#define RING_IN (CM_ORBIT_R - 7.5f)
#define RING_OUT (CM_ORBIT_R + 7.5f)
#define RING_ROW 80
#define TURN 65536
#define HALO_Q 64

static const uint8_t BAYER[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};

typedef struct { uint16_t r, g, b; } ink_t;

typedef struct {
    uint16_t *px;
    int stride, ox, oy, x0, y0, x1, y1;
} view_t;

static uint16_t *at(const view_t *v, int x, int y) { return v->px + (ptrdiff_t)(y - v->oy) * v->stride + (x - v->ox); }

static bool meet(const view_t *v, float x0, float y0, float x1, float y1, view_t *o)
{
    *o = *v;
    int ax = cm_floor(x0) + CM_C, ay = cm_floor(y0) + CM_C, bx = cm_ceil(x1) + CM_C, by = cm_ceil(y1) + CM_C;
    if (ax > o->x0) o->x0 = ax;
    if (ay > o->y0) o->y0 = ay;
    if (bx < o->x1) o->x1 = bx;
    if (by < o->y1) o->y1 = by;
    return o->x0 < o->x1 && o->y0 < o->y1;
}

static inline void blend(uint16_t *d, ink_t k, int a, int x, int y)
{
    if (a <= 0) return;
    if (a > 256) a = 256;
    uint32_t v = *d, n = (uint32_t)(256 - a), th = BAYER[y & 3][x & 3] * 16u + 8;
    uint32_t r = ((v >> 11) * n + (k.r * (uint32_t)a >> 8) + th) >> 8;
    uint32_t g = (((v >> 5) & 63) * n + (k.g * (uint32_t)a >> 8) + th) >> 8;
    uint32_t b = ((v & 31) * n + (k.b * (uint32_t)a >> 8) + th) >> 8;
    *d = (uint16_t)(r << 11 | g << 5 | b);
}

static inline void dither_row(uint32_t th[4], int y)
{
    for (int i = 0; i < 4; i++) th[i] = BAYER[y & 3][i] * 16u + 8;
}

/* blend() with the ink already multiplied by its alpha: red and blue share one multiplication. keep is 256 - alpha. */
static inline void lay(uint16_t *d, uint32_t rb, uint32_t g, uint32_t keep, uint32_t th)
{
    uint32_t v = *d, m = ((v & 0xF800) << 5 | (v & 31)) * keep + rb + th * 0x10001u;
    uint32_t k = (v & 0x07E0) * keep + ((g + th) << 5);
    *d = (uint16_t)((m >> 13 & 0xF800) | (k >> 8 & 0x07E0) | (m >> 8 & 31));
}

static inline void lay_part(uint16_t *d, const comet_stamp_t *k, uint32_t part, uint32_t th)
{
    uint32_t rb = ((k->rb >> 16) * part >> 8) << 16 | ((k->rb & 0xFFFF) * part >> 8);
    lay(d, rb, k->g * part >> 8, 256 - (k->a * part >> 8), th);
}

static comet_stamp_t stamp(float r, float g, float b, int a, int hw)
{
    uint32_t rb = ((uint32_t)r * (uint32_t)a >> 8) << 16 | ((uint32_t)b * (uint32_t)a >> 8);
    return (comet_stamp_t){rb, (uint16_t)((uint32_t)g * (uint32_t)a >> 8), (uint8_t)a, (uint8_t)hw};
}

/* What blend() gives at full alpha, for the four columns of row y's dither. */
static void solid_row(uint16_t px[4], ink_t k, int y)
{
    uint32_t th[4];
    dither_row(th, y);
    for (int i = 0; i < 4; i++) px[i] = (uint16_t)((k.r + th[i]) >> 8 << 11 | (k.g + th[i]) >> 8 << 5 | (k.b + th[i]) >> 8);
}

typedef uint32_t __attribute__((may_alias)) pair_t;

static void fill(uint16_t *d, int x, int end, const uint16_t px[4])
{
    if (x < end && ((uintptr_t)d & 2)) *d++ = px[x & 3], x++;
    uint32_t a = px[x & 3] | (uint32_t)px[(x + 1) & 3] << 16, b = px[(x + 2) & 3] | (uint32_t)px[(x + 3) & 3] << 16;
    pair_t *w = (pair_t *)d;
    for (; x + 4 <= end; x += 4) *w++ = a, *w++ = b;
    for (d = (uint16_t *)w; x < end; x++) *d++ = px[x & 3];
}

static int cover(float d) { return d <= -0.5f ? 0 : d >= 0.5f ? 256 : (int)((d + 0.5f) * 256); }

static float mix(float a, float b, float k) { return a + (b - a) * k; }

static ink_t ink_mix(ink_t a, ink_t b, float k)
{
    return (ink_t){(uint16_t)mix(a.r, b.r, k), (uint16_t)mix(a.g, b.g, k), (uint16_t)mix(a.b, b.b, k)};
}

static void sky_table(comet_t *c)
{
    static const uint8_t STOP[4][3] = {{5, 3, 20}, {10, 7, 33}, {33, 20, 70}, {115, 83, 202}};
    for (int i = 0; i < COMET_SKY_N; i++) {
        float r = sqrtf((float)i * 64 + 32), f = r / 234 * 3, edge = 234.5f - r;
        int s = f < 2 ? (int)f : 2;
        f = fminf(f - (float)s, 1);
        edge = edge < 0 ? 0 : edge > 1 ? 1 : edge;
        float ch[3];
        for (int k = 0; k < 3; k++) ch[k] = mix(STOP[s][k], STOP[s + 1][k], f) * edge / 255;
        c->sky[i] = (uint32_t)(ch[0] * 992) << 21 | (uint32_t)(ch[1] * 2016) << 10 | (uint32_t)(ch[2] * 992);
    }
}

static void trail_table(comet_t *c)
{
    const ink_t gold = INK(0xFFE490), lilac = INK(0xD5BBFF);
    const float len = CM_ORBIT_R * CM_SPAN;
    float fade[64];
    for (int j = 0; j < 64; j++) fade[j] = powf(1 - (float)j / 64, 1.3f);
    for (int i = 0; i < COMET_TRAIL_N; i++) {
        float s = (float)(i * 2 + 1 - CM_TRAIL_LEAD), r = 0, g = 0, b = 0, a = 0;
        for (int j = 0; j < 64; j++) {
            float u = (float)j / 64, hw = 2 + 5 * (1 - u);
            float in = fminf(s - (u * len - hw), u * len + len / 64 + hw - s);
            float k = fade[j] * fminf(fmaxf(in + 0.5f, 0), 1);
            ink_t col = j < 10 ? gold : lilac;
            r = mix(r, col.r, k);
            g = mix(g, col.g, k);
            b = mix(b, col.b, k);
            a = mix(a, 1, k);
        }
        float w = a > 0 ? 1 / a : 0, u = fminf(fmaxf(s / len, 0), 1);
        c->trail[i] = stamp(r * w, g * w, b * w, (int)(a * 255), (int)((2 + 5 * (1 - u)) * 16));
    }
}

static void halo_table(comet_t *c)
{
    const ink_t warm = INK(0xFFDD72);
    for (int i = 0; i < COMET_HALO_N; i++) {
        float f = 1 - (sqrtf((float)i * 8 + 4) - 1) / (CM_HALO_R - 1);
        f = fminf(fmaxf(f, 0), 1);
        c->halo[i] = stamp(warm.r * f, warm.g * f, warm.b * f, (int)(153 * f), 0);
    }
}

static comet_polar_t ring_polar(int ix, int iy)
{
    float x = (float)ix + 0.5f, y = (float)iy + 0.5f;
    return (comet_polar_t){(uint16_t)lroundf(atan2f(x, y) * (TURN / CM_TAU)), (uint16_t)lroundf(fabsf(sqrtf(x * x + y * y) - CM_ORBIT_R) * 256)};
}

static void ring_table(comet_t *c)
{
    for (int iy = 0; iy < CM_C; iy++) {
        float y2 = ((float)iy + 0.5f) * ((float)iy + 0.5f);
        int a = 0, b;
        while (a < CM_C && ((float)a + 0.5f) * ((float)a + 0.5f) + y2 < RING_IN * RING_IN) a++;
        for (b = a; b < CM_C && ((float)b + 0.5f) * ((float)b + 0.5f) + y2 < RING_OUT * RING_OUT;) b++;
        c->ring_x[iy] = (uint8_t)a;
        c->ring_at[iy + 1] = (uint16_t)(c->ring_at[iy] + b - a);
    }
}

static inline uint16_t sky_pixel(uint32_t sky, uint32_t th)
{
    uint32_t k = sky + th;
    return sky ? (uint16_t)((k >> 15 & 0xF800) | (k >> 10 & 0x07E0) | (k >> 5 & 0x1F)) : 0;
}

static void sky_rows(const comet_t *c, const view_t *v)
{
    for (int y = v->y0; y < v->y1; y++) {
        uint32_t th[4];
        for (int i = 0; i < 4; i++) th[i] = (BAYER[y & 3][i] * 2u + 1) * 0x200401u;
        int dy = 2 * (y - CM_C) + 1, dx = 2 * (v->x0 - CM_C) + 1, r2 = dx * dx + dy * dy;
        uint16_t *d = at(v, v->x0, y);
        for (int x = v->x0; x < v->x1; x++) {
            int i = r2 >> 8;
            *d++ = i < COMET_SKY_N ? sky_pixel(c->sky[i], th[x & 3]) : 0;
            r2 += 4 * dx + 4;
            dx += 2;
        }
    }
}

size_t comet_cache_bytes(void)
{
    size_t n = 0;
    for (int iy = 0; iy < CM_C; iy++)
        for (int ix = 0; ix < CM_C; ix++) {
            float x = (float)ix + 0.5f, y = (float)iy + 0.5f, r2 = x * x + y * y;
            n += r2 >= RING_IN * RING_IN && r2 < RING_OUT * RING_OUT;
        }
    return SKY_BYTES + n * sizeof(comet_polar_t);
}

static void sky_colours(const comet_t *c, uint16_t *px)
{
    for (int y = 0; y < 4; y++)
        for (int i = 0; i < COMET_SKY_N; i++)
            for (int x = 0; x < 4; x++) *px++ = sky_pixel(c->sky[i], (BAYER[y][x] * 2u + 1) * 0x200401u);
}

void cm_tables(comet_t *c, void *cache, size_t bytes)
{
    sky_table(c);
    trail_table(c);
    halo_table(c);
    ring_table(c);
    if (!cache || bytes < SKY_BYTES + c->ring_at[CM_C] * sizeof(comet_polar_t)) return;
    uint16_t *sky = cache;
    comet_polar_t *p = (comet_polar_t *)(sky + SKY_PX);
    c->ring = p;
    for (int iy = 0; iy < CM_C; iy++)
        for (int i = 0, n = c->ring_at[iy + 1] - c->ring_at[iy]; i < n; i++) *p++ = ring_polar(c->ring_x[iy] + i, iy);
    sky_colours(c, sky);
    c->sky_px = sky;
}

/* Pixels x to end of a row inside the disc from the dither row's colours t. r2 is the squared distance in half pixels, up its next step. */
static __attribute__((noinline)) void sky_run(uint16_t *d, const uint16_t *t, int x, int end, uint32_t r2, uint32_t up)
{
    for (; x < end && x & 3; x++, r2 += up, up += 8) *d++ = t[(r2 >> 8) * 4 + (x & 3)];
    for (int n = (end - x) >> 2; n > 0; n--, x += 4, d += 4) {
        uint32_t a = r2 >> 8, b, c, e;
        r2 += up, up += 8;
        b = r2 >> 8, r2 += up, up += 8;
        c = r2 >> 8, r2 += up, up += 8;
        e = r2 >> 8, r2 += up, up += 8;
        a = t[a * 4], b = t[b * 4 + 1], c = t[c * 4 + 2], e = t[e * 4 + 3];
        d[0] = (uint16_t)a, d[1] = (uint16_t)b, d[2] = (uint16_t)c, d[3] = (uint16_t)e;
    }
    for (; x < end; x++, r2 += up, up += 8) *d++ = t[(r2 >> 8) * 4 + (x & 3)];
}

/* Columns of row y on each side of the middle that the table's colours cover. */
static int sky_half(int y)
{
    const int dy = 2 * (y - CM_C) + 1, room = COMET_SKY_N * 256 - dy * dy;
    int k = (int)((float)room * cm_rsqrt((float)room) * 0.5f + 0.5f);
    while ((2 * k - 1) * (2 * k - 1) >= room) k--;
    while ((2 * k + 1) * (2 * k + 1) < room) k++;
    return k;
}

static int within(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static __attribute__((noinline)) void draw_sky(const comet_t *c, const view_t *v)
{
    if (!c->sky_px) {
        sky_rows(c, v);
        return;
    }
    for (int y = v->y0; y < v->y1; y++) {
        const int half = sky_half(y), a = within(CM_C - half, v->x0, v->x1), b = within(CM_C + half, v->x0, v->x1);
        const int dy = 2 * (y - CM_C) + 1, dx = 2 * (a - CM_C) + 1;
        uint16_t *row = at(v, v->x0, y);
        memset(row, 0, (size_t)(a - v->x0) * sizeof *row);
        sky_run(row + (a - v->x0), c->sky_px + (y & 3) * 4 * COMET_SKY_N, a, b, (uint32_t)(dx * dx + dy * dy), (uint32_t)(4 * dx + 4));
        memset(row + (b - v->x0), 0, (size_t)(v->x1 - b) * sizeof *row);
    }
}

/* cover(r - sqrt(d2)) without the root away from the edge. */
static inline int disc_cover(float d2, float r)
{
    float out = r + 0.5f, in = r - 0.5f;
    if (d2 >= out * out) return 0;
    return d2 <= in * in ? 256 : cover(r - d2 * cm_rsqrt(d2));
}

static void draw_dot(const view_t *view, float cx, float cy, float r, ink_t ink, int alpha)
{
    view_t v;
    if (!meet(view, cx - r - 1, cy - r - 1, cx + r + 1, cy + r + 1, &v)) return;
    for (int y = v.y0; y < v.y1; y++) {
        uint16_t *d = at(&v, v.x0, y);
        float dy = (float)y + 0.5f - CM_C - cy;
        for (int x = v.x0; x < v.x1; x++, d++) {
            float dx = (float)x + 0.5f - CM_C - cx;
            blend(d, ink, disc_cover(dx * dx + dy * dy, r) * alpha >> 8, x, y);
        }
    }
}

#define STAR_REACH 1.2f
/* More than half of star_cover's gradient anywhere within STAR_REACH, which is 4.91 at most. */
#define STAR_FAR 2.5f

static inline int star_cover(float x, float y, float size)
{
    x = fabsf(x);
    y = fabsf(y);
    if (x + y > STAR_REACH) return 0;
    float w1 = (1 - x - y) * 1.25f, w2 = x - 0.1f * w1, w0 = y - 0.1f * w1;
    float g = (w1 * w1 - 4 * w0 * w2) * size;
    if (g >= STAR_FAR || g <= -STAR_FAR) return g > 0 ? 256 : 0;
    float gx = -2.5f * w1 - 4 * (0.125f * w2 + 1.125f * w0), gy = -2.5f * w1 - 4 * (1.125f * w2 + 0.125f * w0);
    float n2 = gx * gx + gy * gy;
    if (4 * g * g >= n2) return g > 0 ? 256 : 0;
    float d = g * cm_rsqrt(n2);
    int k = cover(d) + cover(d + 2 * size * (x < y ? x : y)) - 256;
    return k > 0 ? k : 0;
}

/* The dx for which |at + dx * step| is at most STAR_REACH, cut to lo and hi. */
static inline void star_side(float at, float step, float per, float *lo, float *hi)
{
    if (fabsf(step) < 1e-3f) return;
    float a = (-STAR_REACH - at) * per, b = (STAR_REACH - at) * per;
    if (a > b) { float c = a; a = b; b = c; }
    if (a > *lo) *lo = a;
    if (b < *hi) *hi = b;
}

static void draw_star(const view_t *view, float cx, float cy, float size, float ca, float sa, ink_t ink, int alpha)
{
    view_t v;
    if (!meet(view, cx - size - 1, cy - size - 1, cx + size + 1, cy + size + 1, &v)) return;
    ca /= size;
    sa /= size;
    const float sum = ca - sa, gap = ca + sa, per_sum = 1 / sum, per_gap = 1 / gap, mid = CM_C - 0.5f + cx;
    for (int y = v.y0; y < v.y1; y++) {
        float dy = (float)y + 0.5f - CM_C - cy, ys = dy * sa, yc = dy * ca, lo = -size - 2, hi = size + 2;
        star_side(ys + yc, sum, per_sum, &lo, &hi);
        star_side(ys - yc, gap, per_gap, &lo, &hi);
        if (lo > hi) continue;
        const int from = cm_floor(mid + lo), to = cm_ceil(mid + hi) + 1, x0 = from > v.x0 ? from : v.x0, x1 = to < v.x1 ? to : v.x1;
        uint16_t *d = at(&v, x0, y);
        for (int x = x0; x < x1; x++, d++) {
            float dx = (float)x + 0.5f - CM_C - cx;
            int k = star_cover(dx * ca + ys, yc - dx * sa, size);
            if (k) blend(d, ink, k * alpha >> 8, x, y);
        }
    }
}

/* One side of the ring on row y from column x: n ring pixels, taken from p on by dir. back is ~0 where the angle counts down. */
static inline __attribute__((always_inline)) void trail_run(const comet_stamp_t *trail, uint16_t *d, int x, const comet_polar_t *p, int dir, int n, uint32_t turn, uint32_t back,
                                                            const uint32_t th[4], int alpha)
{
    for (; n > 0; n--, x++, d++, p += dir) {
        const uint32_t i = ((turn + (p->angle ^ back)) & (TURN - 1)) * CM_BACK_Q20 >> 20;
        if (i >= COMET_TRAIL_N) continue;
        const comet_stamp_t *k = &trail[i];
        const int part = k->hw * 16 + 128 - p->off;
        if (part <= 0) continue;
        if (part >= 256 && alpha == 256) lay(d, k->rb, k->g, 256u - k->a, th[x & 3]);
        else lay_part(d, k, (uint32_t)((part < 256 ? part : 256) * alpha) >> 8, th[x & 3]);
    }
}

static __attribute__((noinline)) void trail_shown(const comet_stamp_t *trail, uint16_t *d, int x, const comet_polar_t *p, int dir, int n, uint32_t turn, uint32_t back, const uint32_t th[4])
{
    trail_run(trail, d, x, p, dir, n, turn, back, th, 256);
}

static __attribute__((noinline)) void trail_faint(const comet_stamp_t *trail, uint16_t *d, int x, const comet_polar_t *p, int dir, int n, uint32_t turn, uint32_t back, const uint32_t th[4], int alpha)
{
    trail_run(trail, d, x, p, dir, n, turn, back, th, alpha);
}

static void trail_side(const comet_t *c, const view_t *v, int y, int from, int to, int iy, int turn, bool plus, const uint32_t th[4], int alpha)
{
    const int a = within(from, v->x0, v->x1), b = within(to, v->x0, v->x1), dir = a < CM_C ? -1 : 1, in = c->ring_x[iy];
    comet_polar_t own[RING_ROW];
    if (a >= b) return;
    const int ix = dir < 0 ? CM_C - 1 - a : a - CM_C;
    const comet_polar_t *p = c->ring ? c->ring + c->ring_at[iy] + ix - in : own + (ix - in);
    for (int k = 0; k < b - a && !c->ring; k++) own[ix + k * dir - in] = ring_polar(ix + k * dir, iy);
    const uint32_t from_turn = (uint32_t)turn + !plus, back = plus ? 0 : ~0u;
    if (alpha == 256) trail_shown(c->trail, at(v, a, y), a, p, dir, b - a, from_turn, back, th);
    else trail_faint(c->trail, at(v, a, y), a, p, dir, b - a, from_turn, back, th, alpha);
}

static void draw_trail(const comet_t *c, const view_t *v, int alpha)
{
    const int lead = (int)(CM_TRAIL_LEAD / (CM_TAU * CM_ORBIT_R) * TURN + 0.5f);
    for (int y = v->y0; y < v->y1; y++) {
        bool low = y >= CM_C;
        int iy = low ? y - CM_C : CM_C - 1 - y, in = c->ring_x[iy], out = in + c->ring_at[iy + 1] - c->ring_at[iy];
        if (in == out) continue;
        int turn = c->scene.q + lead - (low ? TURN / 2 : 0);
        uint32_t th[4];
        dither_row(th, y);
        trail_side(c, v, y, CM_C - out, CM_C - in, iy, turn, !low, th, alpha);
        trail_side(c, v, y, CM_C + in, CM_C + out, iy, turn, low, th, alpha);
    }
}

/* Pixels x to end of a halo row. r2 is the squared distance in 1/HALO_Q px, up its next step. */
static __attribute__((noinline)) void halo_run(uint16_t *d, const comet_stamp_t *halo, int x, int end, uint32_t r2, uint32_t up, const uint32_t th[4])
{
    for (; x < end; x++, d++, r2 += up, up += 2 * HALO_Q * HALO_Q) {
        const comet_stamp_t *k = &halo[r2 / (8 * HALO_Q * HALO_Q)];
        lay(d, k->rb, k->g, 256u - k->a, th[x & 3]);
    }
}

static void draw_halo(const comet_t *c, const view_t *view, float cx, float cy, int alpha)
{
    view_t v;
    if (!meet(view, cx - CM_HALO_R, cy - CM_HALO_R, cx + CM_HALO_R, cy + CM_HALO_R, &v)) return;
    const int qx = cm_floor(cx * HALO_Q + 0.5f), qy = cm_floor(cy * HALO_Q + 0.5f), lim = CM_HALO_SHOWN * 8 * HALO_Q * HALO_Q;
    for (int y = v.y0; y < v.y1; y++) {
        uint32_t th[4];
        int x = v.x0, end = v.x1, dy = (y - CM_C) * HALO_Q + HALO_Q / 2 - qy, room = lim - dy * dy;
        int dx = (x - CM_C) * HALO_Q + HALO_Q / 2 - qx, far = dx + (end - 1 - x) * HALO_Q;
        while (x < end && dx * dx >= room) x++, dx += HALO_Q;
        while (x < end && far * far >= room) end--, far -= HALO_Q;
        if (x >= end) continue;
        dither_row(th, y);
        uint16_t *d = at(&v, x, y);
        uint32_t r2 = (uint32_t)(dx * dx + dy * dy), up = (uint32_t)((2 * dx + HALO_Q) * HALO_Q);
        if (alpha == 256) {
            halo_run(d, c->halo, x, end, r2, up, th);
            continue;
        }
        for (; x < end; x++, d++, r2 += up, up += 2 * HALO_Q * HALO_Q)
            lay_part(d, &c->halo[r2 / (8 * HALO_Q * HALO_Q)], (uint32_t)alpha, th[x & 3]);
    }
}

typedef struct { float x, y, r2; } spot_t;

/* The head and the stars of its tail, now and a step before, that reach into the view. */
static int spots_in(const comet_t *c, const view_t *v, spot_t out[2 * (CM_STAR_N + 1)])
{
    int n = 0;
    view_t met;
    for (int i = 0; i < 2; i++) {
        const float (*head)[2] = i ? c->was : c->head;
        if (!(i ? c->was_comet : c->scene.comet)) continue;
        for (int k = 0; k <= CM_STAR_N; k++) {
            const float far = k ? CM_STAR_R : CM_ORBIT_R, x = far * head[k][0], y = far * head[k][1], r = k ? (float)(9 - k) : CM_HALO_R;
            if (meet(v, x - r, y - r, x + r, y + r, &met)) out[n++] = (spot_t){x + CM_C, y + CM_C - 0.5f, r * r};
        }
    }
    return n;
}

/* Narrows the row to the columns in which the comet is, or was a step before. */
static inline bool comet_span(const comet_t *c, const view_t *v, const spot_t *spot, int spots, int y, view_t *row)
{
    const int iy = y < CM_C ? CM_C - 1 - y : y - CM_C, in = c->ring_x[iy], out = in + c->ring_at[iy + 1] - c->ring_at[iy];
    int a = v->x1, b = v->x0;
    for (int side = 0; side < 2 && in < out; side++) {
        int from = side ? CM_C + in : CM_C - out, to = side ? CM_C + out : CM_C - in;
        if (from >= v->x1 || to <= v->x0) continue;
        if (from < a) a = from;
        if (to > b) b = to;
    }
    for (int i = 0; i < spots; i++) {
        const float dy = (float)y - spot[i].y, room = spot[i].r2 - dy * dy;
        if (room <= 0) continue;
        const float half = room * cm_rsqrt(room);
        const int from = cm_floor(spot[i].x - half), to = cm_ceil(spot[i].x + half);
        if (from < a) a = from;
        if (to > b) b = to;
    }
    row->x0 = a > v->x0 ? a : v->x0;
    row->x1 = b < v->x1 ? b : v->x1;
    row->y0 = y;
    row->y1 = y + 1;
    return row->x0 < row->x1;
}

static int stars_in(const comet_t *c, const view_t *v, uint8_t near[COMET_STARS])
{
    const float r = CM_TWINKLE_R + 1, top = (float)(v->y0 - CM_C) - r, end = (float)(v->y1 - CM_C) + r, left = (float)(v->x0 - CM_C) - r, right = (float)(v->x1 - CM_C) + r;
    int n = 0;
    for (int i = 0; i < COMET_STARS; i++) {
        const float x = c->star_x[i], y = c->star_y[i];
        if (y > top && y < end && x > left && x < right && cm_star_shown(c, i, c->scene.text)) near[n++] = (uint8_t)i;
    }
    return n;
}

static __attribute__((noinline)) void clear_orbit(const comet_t *c, const view_t *v)
{
    spot_t spot[2 * (CM_STAR_N + 1)];
    uint8_t near[COMET_STARS];
    const int spots = spots_in(c, v, spot), n = stars_in(c, v, near);
    view_t row;
    for (int y = v->y0; y < v->y1; y++) {
        row = *v;
        if (!comet_span(c, v, spot, spots, y, &row)) continue;
        const int dy = 2 * (y - CM_C) + 1, dx = 2 * (row.x0 - CM_C) + 1, far = 2 * (row.x1 - CM_C) - 1, room = COMET_SKY_N * 256 - dy * dy;
        if (c->sky_px && dx * dx < room && far * far < room)
            sky_run(at(v, row.x0, y), c->sky_px + (y & 3) * 4 * COMET_SKY_N, row.x0, row.x1, (uint32_t)(dx * dx + dy * dy), (uint32_t)(4 * dx + 4));
        else
            draw_sky(c, &row);
        for (int i = 0; i < n; i++) draw_dot(&row, c->star_x[near[i]], c->star_y[near[i]], CM_TWINKLE_R, INK(0xCABFFF), c->star[near[i]]);
    }
}

static void draw_comet(const comet_t *c, const view_t *v)
{
    if (!c->scene.comet) return;
    int alpha = c->scene.comet + 1;
    const float hx = c->head[0][0], hy = c->head[0][1];
    draw_trail(c, v, alpha);
    for (int k = 1; k <= CM_STAR_N; k++)
        draw_star(v, CM_STAR_R * c->head[k][0], CM_STAR_R * c->head[k][1], (float)(8 - k), hx, hy, INK(0xDDD2FF), alpha);
    float x = CM_ORBIT_R * hx, y = CM_ORBIT_R * hy;
    draw_halo(c, v, x, y, alpha);
    draw_star(v, x, y, 21, hx, hy, INK(0xFFE490), alpha);
    draw_star(v, x, y, 9, hx, hy, INK(0xFFFDF4), alpha);
}

/* Coverage at (dx, dy) from the centre of the ellipse with 1/a2, 1/b2. */
static inline int oval_cover(float dx, float dy, float ia, float ib)
{
    float gx = dx * ia, gy = dy * ib, f = 1 - dx * gx - dy * gy, n2 = 4 * (gx * gx + gy * gy);
    if (4 * f * f >= n2) return f > 0 ? 256 : 0;
    return cover(f * cm_rsqrt(n2));
}

static void draw_oval(const view_t *view, float cx, float cy, float a, float b, ink_t ink)
{
    view_t v;
    if (!meet(view, cx - a - 1, cy - b - 1, cx + a + 1, cy + b + 1, &v)) return;
    const float ia = 1 / (a * a), ib = 1 / (b * b), sa = a - 1, sb = b - 1, isb = 1 / (sb * sb), mid = CM_C - 0.5f + cx;
    for (int y = v.y0; y < v.y1; y++) {
        float dy = (float)y + 0.5f - CM_C - cy, in = 1 - dy * dy * isb, half = in > 0 ? sa * in * cm_rsqrt(in) : 0;
        int from = cm_ceil(mid - half), to = cm_floor(mid + half) + 1;
        uint16_t *row = at(&v, 0, y), px[4];
        for (int x = from < v.x1 ? from - 1 : v.x1 - 1; x >= v.x0; x--) {
            int k = oval_cover((float)x - mid, dy, ia, ib);
            if (!k) break;
            blend(row + x, ink, k, x, y);
        }
        for (int x = to > v.x0 ? to : v.x0; x < v.x1; x++) {
            int k = oval_cover((float)x - mid, dy, ia, ib);
            if (!k) break;
            blend(row + x, ink, k, x, y);
        }
        if (from < v.x0) from = v.x0;
        if (to > v.x1) to = v.x1;
        if (from >= to) continue;
        if (in <= 0) {
            for (int x = from; x < to; x++) blend(row + x, ink, oval_cover((float)x - mid, dy, ia, ib), x, y);
            continue;
        }
        solid_row(px, ink, y);
        fill(row + from, from, to, px);
    }
}

typedef struct { float x0, x1, y0, ym, y1, hw; } curve_t;

static float curve_dist(const curve_t *c, float x, float y)
{
    float l = c->x1 - c->x0, a = c->y0 - 2 * c->ym + c->y1, b = 2 * (c->ym - c->y0), t = (x - c->x0) / l, dx = 0, dy = 0;
    for (int i = 0; i < 5; i++) {
        t = t < 0 ? 0 : t > 1 ? 1 : t;
        dx = c->x0 + l * t - x;
        dy = c->y0 + (b + a * t) * t - y;
        float s = b + 2 * a * t, h = l * l + s * s + 2 * a * dy;
        if (h < 0.3f * l * l) h = 0.3f * l * l;
        float ih = cm_rsqrt(h), by = (dx * l + dy * s) * ih * ih;
        if (fabsf(by) < 1e-4f) break;
        t -= by;
    }
    float d2 = dx * dx + dy * dy;
    return d2 > 0 ? d2 * cm_rsqrt(d2) : 0;
}

static void draw_curve(const view_t *view, float ox, float oy, float side, const curve_t *c, ink_t ink)
{
    view_t v;
    float a = side > 0 ? c->x0 : -c->x1, b = side > 0 ? c->x1 : -c->x0, r = c->hw + 1;
    float mid = (c->y0 + 2 * c->ym + c->y1) / 4;
    float top = fminf(mid, fminf(c->y0, c->y1)), end = fmaxf(mid, fmaxf(c->y0, c->y1));
    if (!meet(view, ox + a - r, oy + top - r, ox + b + r, oy + end + r, &v)) return;
    const float il = 1 / (c->x1 - c->x0), bend = c->y0 - 2 * c->ym + c->y1, rise = 2 * (c->ym - c->y0);
    const float steep = fmaxf(fabsf(rise), fabsf(rise + 2 * bend)) * il, far = (c->hw + 0.5f) * sqrtf(1 + steep * steep), in = c->hw - 0.5f;
    for (int y = v.y0; y < v.y1; y++) {
        uint16_t *d = at(&v, v.x0, y);
        float fy = (float)y + 0.5f - CM_C - oy;
        for (int x = v.x0; x < v.x1; x++, d++) {
            float fx = side * ((float)x + 0.5f - CM_C - ox), t = (fx - c->x0) * il;
            int k = -1;
            if (t >= 0 && t <= 1) {
                float off = fabsf(c->y0 + (rise + bend * t) * t - fy);
                if (off >= far) continue;
                if (off <= in) k = 256;
            }
            blend(d, ink, k < 0 ? cover(c->hw - curve_dist(c, fx, fy)) : k, x, y);
        }
    }
}

static void draw_eyes(const comet_t *c, const view_t *v)
{
    const comet_scene_t *s = &c->scene;
    static const curve_t HAPPY = {34, 94, 7, -42, 7, 8}, ANGRY = {33, 90, 6, -4, -14, 7.5f}, SHUT = {35, 95, 0, 12, 0, 5};
    const ink_t accent = s->warm ? INK(0xFF886A) : INK(0xFFE490), line = INK(0xC9B6FF);
    float ox = cm_eye_x(s), oy = cm_eye_y(s), gx = (float)s->gx / CM_LEVELS, gy = (float)s->gy / CM_LEVELS;
    for (int e = 0; e < 2; e++) {
        float side = e ? 1 : -1, h = cm_eye_h(s, e);
        if (s->shape[e] == CM_OPEN) {
            float px = ox + side * 64 + gx * 14, py = oy + gy * h * 0.31f;
            draw_oval(v, ox + side * 64, oy, 36, h, INK(0xEEEAFF));
            draw_oval(v, px, py, 19, h * 0.68f, INK(0x160E39));
            if (h > 17) draw_star(v, px - side * 4, py - h * 0.21f, 10, 1, 0, accent, 256);
            continue;
        }
        float k = s->shape[e] == CM_SHUT_LINE ? 1 : (float)s->shut[e] / CM_SHUT;
        const curve_t *from = s->shape[e] == CM_ANGRY ? &ANGRY : &HAPPY;
        curve_t m = {mix(from->x0, SHUT.x0, k), mix(from->x1, SHUT.x1, k), mix(from->y0, SHUT.y0, k),
                     mix(from->ym, SHUT.ym, k), mix(from->y1, SHUT.y1, k), mix(from->hw, SHUT.hw, k)};
        draw_curve(v, ox, oy, side, &m, ink_mix(accent, line, k));
    }
}

static void draw_smile(const comet_t *c, const view_t *view)
{
    if (c->scene.text) return;
    view_t v;
    const float r = 141, half = 0.42f, ex = r * sinf(half), ey = r * cosf(half), near = (r - 5) * (r - 5), far = (r + 5) * (r + 5);
    float ox = cm_eye_x(&c->scene), oy = cm_eye_y(&c->scene) - 32;
    if (!meet(view, ox - ex - 6, oy + ey - 6, ox + ex + 6, oy + r + 6, &v)) return;
    for (int y = v.y0; y < v.y1; y++) {
        uint16_t *d = at(&v, v.x0, y);
        float dy = (float)y + 0.5f - CM_C - oy;
        for (int x = v.x0; x < v.x1; x++, d++) {
            float dx = fabsf((float)x + 0.5f - CM_C - ox);
            float d2 = dx * dx + dy * dy;
            int k;
            if (dx * ey > dy * ex) k = disc_cover((dx - ex) * (dx - ex) + (dy - ey) * (dy - ey), 4.5f);
            else if (d2 <= near || d2 >= far) continue;
            else k = cover(4.5f - fabsf(d2 * cm_rsqrt(d2) - r));
            if (k) blend(d, INK(0xC3ACFF), k, x, y);
        }
    }
}

static bool crop(view_t *v, const comet_rect_t *r)
{
    int64_t x1 = (int64_t)r->x + r->w, y1 = (int64_t)r->y + r->h;
    if (r->x > v->x0) v->x0 = r->x;
    if (r->y > v->y0) v->y0 = r->y;
    if (x1 < v->x1) v->x1 = x1 < 0 ? 0 : (int)x1;
    if (y1 < v->y1) v->y1 = y1 < 0 ? 0 : (int)y1;
    return r->w > 0 && r->h > 0 && v->x0 < v->x1 && v->y0 < v->y1;
}

void comet_draw(const comet_t *c, const comet_dst_t *dst, const comet_rect_t *clip)
{
    if (!c || !c->ready || !dst || !dst->px || dst->stride < dst->at.w) return;
    view_t v = {.px = dst->px, .stride = dst->stride, .ox = dst->at.x, .oy = dst->at.y, .x1 = COMET_SIZE, .y1 = COMET_SIZE};
    if (!crop(&v, &dst->at) || (clip && !crop(&v, clip))) return;
    if (clip && clip->orbit) {
        clear_orbit(c, &v);
        draw_comet(c, &v);
        return;
    }
    draw_sky(c, &v);
    uint8_t near[COMET_STARS];
    for (int i = 0, n = stars_in(c, &v, near); i < n; i++) draw_dot(&v, c->star_x[near[i]], c->star_y[near[i]], CM_TWINKLE_R, INK(0xCABFFF), c->star[near[i]]);
    draw_comet(c, &v);
    draw_eyes(c, &v);
    draw_smile(c, &v);
}
