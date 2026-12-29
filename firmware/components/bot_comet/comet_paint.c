#include <math.h>
#include <stddef.h>

#include "comet_priv.h"

#define INK(rgb) ((comet_ink_t){(uint16_t)((((rgb) >> 16) & 0xFF) * 7936 / 255), (uint16_t)((((rgb) >> 8) & 0xFF) * 16128 / 255), \
                                (uint16_t)(((rgb) & 0xFF) * 7936 / 255), 0, 0})

static const uint8_t BAYER[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};

typedef struct {
    uint16_t *px;
    int stride, ox, oy, x0, y0, x1, y1;
} view_t;

static uint16_t *at(const view_t *v, int x, int y) { return v->px + (ptrdiff_t)(y - v->oy) * v->stride + (x - v->ox); }

static bool meet(const view_t *v, float x0, float y0, float x1, float y1, view_t *o)
{
    *o = *v;
    int ax = (int)floorf(x0) + CM_C, ay = (int)floorf(y0) + CM_C, bx = (int)ceilf(x1) + CM_C, by = (int)ceilf(y1) + CM_C;
    if (ax > o->x0) o->x0 = ax;
    if (ay > o->y0) o->y0 = ay;
    if (bx < o->x1) o->x1 = bx;
    if (by < o->y1) o->y1 = by;
    return o->x0 < o->x1 && o->y0 < o->y1;
}

static inline void blend(uint16_t *d, comet_ink_t k, int a, int x, int y)
{
    if (a <= 0) return;
    if (a > 256) a = 256;
    uint32_t v = *d, n = (uint32_t)(256 - a), th = BAYER[y & 3][x & 3] * 16u + 8;
    uint32_t r = ((v >> 11) * n + (k.r * (uint32_t)a >> 8) + th) >> 8;
    uint32_t g = (((v >> 5) & 63) * n + (k.g * (uint32_t)a >> 8) + th) >> 8;
    uint32_t b = ((v & 31) * n + (k.b * (uint32_t)a >> 8) + th) >> 8;
    *d = (uint16_t)(r << 11 | g << 5 | b);
}

static int cover(float d) { return d <= -0.5f ? 0 : d >= 0.5f ? 256 : (int)((d + 0.5f) * 256); }

static float mix(float a, float b, float k) { return a + (b - a) * k; }

static comet_ink_t ink_mix(comet_ink_t a, comet_ink_t b, float k)
{
    return (comet_ink_t){(uint16_t)mix(a.r, b.r, k), (uint16_t)mix(a.g, b.g, k), (uint16_t)mix(a.b, b.b, k), 0, 0};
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
    const comet_ink_t gold = INK(0xFFE490), lilac = INK(0xD5BBFF);
    const float len = CM_ORBIT_R * CM_SPAN;
    for (int i = 0; i < COMET_TRAIL_N; i++) {
        float s = (float)(i * 2 + 1 - CM_TRAIL_LEAD), r = 0, g = 0, b = 0, a = 0;
        for (int j = 0; j < 64; j++) {
            float u = (float)j / 64, hw = 2 + 5 * (1 - u);
            float in = fminf(s - (u * len - hw), u * len + len / 64 + hw - s);
            float k = powf(1 - u, 1.3f) * fminf(fmaxf(in + 0.5f, 0), 1);
            comet_ink_t col = j < 10 ? gold : lilac;
            r = mix(r, col.r, k);
            g = mix(g, col.g, k);
            b = mix(b, col.b, k);
            a = mix(a, 1, k);
        }
        float w = a > 0 ? 1 / a : 0, u = fminf(fmaxf(s / len, 0), 1);
        c->trail[i] = (comet_ink_t){(uint16_t)(r * w), (uint16_t)(g * w), (uint16_t)(b * w), (uint8_t)(a * 255), (uint8_t)((2 + 5 * (1 - u)) * 16)};
    }
}

static void halo_table(comet_t *c)
{
    const comet_ink_t warm = INK(0xFFDD72);
    for (int i = 0; i < COMET_HALO_N; i++) {
        float f = 1 - (sqrtf((float)i * 8 + 4) - 1) / (CM_HALO_R - 1);
        f = fminf(fmaxf(f, 0), 1);
        c->halo[i] = (comet_ink_t){(uint16_t)(warm.r * f), (uint16_t)(warm.g * f), (uint16_t)(warm.b * f), (uint8_t)(153 * f), 0};
    }
}

void cm_tables(comet_t *c)
{
    sky_table(c);
    trail_table(c);
    halo_table(c);
}

static void draw_sky(const comet_t *c, const view_t *v)
{
    for (int y = v->y0; y < v->y1; y++) {
        uint32_t th[4];
        for (int i = 0; i < 4; i++) th[i] = (BAYER[y & 3][i] * 2u + 1) * 0x200401u;
        int dy = 2 * (y - CM_C) + 1, dx = 2 * (v->x0 - CM_C) + 1, r2 = dx * dx + dy * dy;
        uint16_t *d = at(v, v->x0, y);
        for (int x = v->x0; x < v->x1; x++) {
            int i = r2 >> 8;
            if (i >= COMET_SKY_N || !c->sky[i]) {
                *d++ = 0;
            } else {
                uint32_t k = c->sky[i] + th[x & 3];
                *d++ = (uint16_t)((k >> 15 & 0xF800) | (k >> 10 & 0x07E0) | (k >> 5 & 0x1F));
            }
            r2 += 4 * dx + 4;
            dx += 2;
        }
    }
}

static void draw_dot(const view_t *view, float cx, float cy, float r, comet_ink_t ink, int alpha)
{
    view_t v;
    if (!meet(view, cx - r - 1, cy - r - 1, cx + r + 1, cy + r + 1, &v)) return;
    for (int y = v.y0; y < v.y1; y++) {
        uint16_t *d = at(&v, v.x0, y);
        for (int x = v.x0; x < v.x1; x++, d++)
            blend(d, ink, cover(r - hypotf((float)x + 0.5f - CM_C - cx, (float)y + 0.5f - CM_C - cy)) * alpha >> 8, x, y);
    }
}

/* The star's edge from (0,1) to (1,0) by way of (.1,.1) is a conic in barycentric weights: w1^2 = 4 w0 w2. */
static int star_cover(float x, float y, float size)
{
    x = fabsf(x);
    y = fabsf(y);
    if (x + y > 1.2f) return 0;
    float w1 = (1 - x - y) * 1.25f, w2 = x - 0.1f * w1, w0 = y - 0.1f * w1;
    float g = w1 * w1 - 4 * w0 * w2;
    float gx = -2.5f * w1 - 4 * (0.125f * w2 + 1.125f * w0), gy = -2.5f * w1 - 4 * (1.125f * w2 + 0.125f * w0);
    float d = g * size / (sqrtf(gx * gx + gy * gy) + 1e-6f);
    int k = cover(d) + cover(d + 2 * size * fminf(x, y)) - 256;
    return k > 0 ? k : 0;
}

static void draw_star(const view_t *view, float cx, float cy, float size, float ca, float sa, comet_ink_t ink, int alpha)
{
    view_t v;
    if (!meet(view, cx - size - 1, cy - size - 1, cx + size + 1, cy + size + 1, &v)) return;
    for (int y = v.y0; y < v.y1; y++) {
        uint16_t *d = at(&v, v.x0, y);
        float dy = ((float)y + 0.5f - CM_C - cy) / size;
        for (int x = v.x0; x < v.x1; x++, d++) {
            float dx = ((float)x + 0.5f - CM_C - cx) / size;
            blend(d, ink, star_cover(dx * ca + dy * sa, dy * ca - dx * sa, size) * alpha >> 8, x, y);
        }
    }
}

static float angle(float y, float x)
{
    float ax = fabsf(x), ay = fabsf(y), lo = fminf(ax, ay), hi = fmaxf(ax, ay), z = lo / (hi + 1e-9f), z2 = z * z;
    float a = z * (0.99997726f + z2 * (-0.33262347f + z2 * (0.19354346f + z2 * (-0.11643287f + z2 * (0.05265332f - z2 * 0.01172120f)))));
    if (ay > ax) a = CM_TAU / 4 - a;
    if (x < 0) a = CM_TAU / 2 - a;
    return y < 0 ? -a : a;
}

static void trail_run(const comet_t *c, const view_t *v, int y, int x0, int x1, float hx, float hy, int alpha)
{
    const float mc = cosf(CM_SPAN / 2), ms = sinf(CM_SPAN / 2), keep = 200 * cosf(CM_SPAN / 2 + 0.08f);
    float mx = hx * mc + hy * ms, my = hy * mc - hx * ms, fy = (float)y + 0.5f - CM_C;
    if (x0 < v->x0) x0 = v->x0;
    if (x1 > v->x1) x1 = v->x1;
    uint16_t *d = at(v, x0, y);
    for (int x = x0; x < x1; x++, d++) {
        float fx = (float)x + 0.5f - CM_C;
        if (fx * mx + fy * my < keep) continue;
        float e = (fx * fx + fy * fy - CM_ORBIT_R * CM_ORBIT_R) / (2 * CM_ORBIT_R), off = fabsf(e - e * e / (2 * CM_ORBIT_R));
        if (off > 7.5f) continue;
        float back = angle(fx * hy - fy * hx, fx * hx + fy * hy) * CM_ORBIT_R + CM_TRAIL_LEAD;
        if (back < 0 || back >= 2 * COMET_TRAIL_N) continue;
        comet_ink_t k = c->trail[(int)back >> 1];
        blend(d, k, (cover((float)k.hw / 16 - off) * k.a * alpha) >> 16, x, y);
    }
}

static void draw_trail(const comet_t *c, const view_t *v, float hx, float hy, int alpha)
{
    const float out = CM_ORBIT_R + 9, in = CM_ORBIT_R - 9;
    for (int y = v->y0; y < v->y1; y++) {
        float fy = (float)y + 0.5f - CM_C, o = out * out - fy * fy, i = in * in - fy * fy;
        if (o <= 0) continue;
        int xo = (int)ceilf(sqrtf(o)), xi = i > 0 ? (int)sqrtf(i) : 0;
        trail_run(c, v, y, CM_C - xo, CM_C - xi, hx, hy, alpha);
        trail_run(c, v, y, CM_C + (i > 0 ? xi : 0), CM_C + xo, hx, hy, alpha);
    }
}

static void draw_halo(const comet_t *c, const view_t *view, float cx, float cy, int alpha)
{
    view_t v;
    if (!meet(view, cx - CM_HALO_R, cy - CM_HALO_R, cx + CM_HALO_R, cy + CM_HALO_R, &v)) return;
    for (int y = v.y0; y < v.y1; y++) {
        uint16_t *d = at(&v, v.x0, y);
        float dy = (float)y + 0.5f - CM_C - cy;
        for (int x = v.x0; x < v.x1; x++, d++) {
            float dx = (float)x + 0.5f - CM_C - cx, r2 = dx * dx + dy * dy;
            if (r2 >= CM_HALO_R * CM_HALO_R) continue;
            const comet_ink_t *k = &c->halo[(int)r2 >> 3];
            blend(d, *k, k->a * alpha >> 8, x, y);
        }
    }
}

static void draw_comet(const comet_t *c, const view_t *v)
{
    if (!c->scene.comet) return;
    int alpha = c->scene.comet + 1;
    float q = c->scene.q * CM_TAU / 65536, hx = sinf(q), hy = -cosf(q);
    draw_trail(c, v, hx, hy, alpha);
    for (int k = 1; k <= CM_STAR_N; k++) {
        float a = q - CM_STAR_STEP * (float)k;
        draw_star(v, CM_STAR_R * sinf(a), -CM_STAR_R * cosf(a), (float)(8 - k), hx, hy, INK(0xDDD2FF), alpha);
    }
    float x = CM_ORBIT_R * hx, y = CM_ORBIT_R * hy;
    draw_halo(c, v, x, y, alpha);
    draw_star(v, x, y, 21, hx, hy, INK(0xFFE490), alpha);
    draw_star(v, x, y, 9, hx, hy, INK(0xFFFDF4), alpha);
}

static void draw_oval(const view_t *view, float cx, float cy, float a, float b, comet_ink_t ink)
{
    view_t v;
    if (!meet(view, cx - a - 1, cy - b - 1, cx + a + 1, cy + b + 1, &v)) return;
    const float ia = 1 / (a * a), ib = 1 / (b * b), sa = a - 1, sb = b - 1;
    for (int y = v.y0; y < v.y1; y++) {
        float dy = (float)y + 0.5f - CM_C - cy, in = 1 - dy * dy / (sb * sb), solid = in > 0 ? sa * sqrtf(in) : -1;
        uint16_t *d = at(&v, v.x0, y);
        for (int x = v.x0; x < v.x1; x++, d++) {
            float dx = (float)x + 0.5f - CM_C - cx;
            if (fabsf(dx) <= solid) {
                blend(d, ink, 256, x, y);
                continue;
            }
            float f = 1 - dx * dx * ia - dy * dy * ib, gx = dx * ia, gy = dy * ib;
            blend(d, ink, cover(f / (2 * sqrtf(gx * gx + gy * gy) + 1e-9f)), x, y);
        }
    }
}

/* A quadratic whose control point sits midway in x, so x is linear in its parameter; hw: half the round pen. */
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
        t -= (dx * l + dy * s) / h;
    }
    return sqrtf(dx * dx + dy * dy);
}

static void draw_curve(const view_t *view, float ox, float oy, float side, const curve_t *c, comet_ink_t ink)
{
    view_t v;
    float a = side > 0 ? c->x0 : -c->x1, b = side > 0 ? c->x1 : -c->x0, r = c->hw + 1;
    float mid = (c->y0 + 2 * c->ym + c->y1) / 4;
    float top = fminf(mid, fminf(c->y0, c->y1)), end = fmaxf(mid, fmaxf(c->y0, c->y1));
    if (!meet(view, ox + a - r, oy + top - r, ox + b + r, oy + end + r, &v)) return;
    for (int y = v.y0; y < v.y1; y++) {
        uint16_t *d = at(&v, v.x0, y);
        float fy = (float)y + 0.5f - CM_C - oy;
        for (int x = v.x0; x < v.x1; x++, d++)
            blend(d, ink, cover(c->hw - curve_dist(c, side * ((float)x + 0.5f - CM_C - ox), fy)), x, y);
    }
}

static void draw_eyes(const comet_t *c, const view_t *v)
{
    const comet_scene_t *s = &c->scene;
    static const curve_t HAPPY = {34, 94, 7, -42, 7, 8}, ANGRY = {33, 90, 6, -4, -14, 7.5f}, SHUT = {35, 95, 0, 12, 0, 5};
    const comet_ink_t accent = s->warm ? INK(0xFF886A) : INK(0xFFE490), line = INK(0xC9B6FF);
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
    const float r = 141, half = 0.42f, ex = r * sinf(half), ey = r * cosf(half);
    float ox = cm_eye_x(&c->scene), oy = cm_eye_y(&c->scene) - 32;
    if (!meet(view, ox - ex - 6, oy + ey - 6, ox + ex + 6, oy + r + 6, &v)) return;
    for (int y = v.y0; y < v.y1; y++) {
        uint16_t *d = at(&v, v.x0, y);
        float dy = (float)y + 0.5f - CM_C - oy;
        for (int x = v.x0; x < v.x1; x++, d++) {
            float dx = fabsf((float)x + 0.5f - CM_C - ox);
            float off = dx * ey <= dy * ex ? fabsf(hypotf(dx, dy) - r) : hypotf(dx - ex, dy - ey);
            blend(d, INK(0xC3ACFF), cover(4.5f - off), x, y);
        }
    }
}

void comet_draw(const comet_t *c, const comet_dst_t *dst, const comet_rect_t *clip)
{
    if (!c || !c->ready || !dst || !dst->px || dst->at.w <= 0 || dst->at.h <= 0 || dst->stride < dst->at.w) return;
    const comet_rect_t *r = &dst->at;
    view_t face = {.px = dst->px, .stride = dst->stride, .ox = r->x, .oy = r->y, .x0 = 0, .y0 = 0, .x1 = COMET_SIZE, .y1 = COMET_SIZE}, v;
    if (!meet(&face, (float)(r->x - CM_C), (float)(r->y - CM_C), (float)(r->x - CM_C) + (float)r->w, (float)(r->y - CM_C) + (float)r->h, &v)) return;
    if (clip) {
        if (clip->w <= 0 || clip->h <= 0) return;
        view_t whole = v;
        if (!meet(&whole, (float)(clip->x - CM_C), (float)(clip->y - CM_C), (float)(clip->x - CM_C) + (float)clip->w,
                  (float)(clip->y - CM_C) + (float)clip->h, &v)) return;
    }
    draw_sky(c, &v);
    for (int i = 0; i < COMET_STARS; i++)
        if (cm_star_shown(c, i, c->scene.text)) draw_dot(&v, c->star_x[i], c->star_y[i], CM_TWINKLE_R, INK(0xCABFFF), c->star[i]);
    draw_comet(c, &v);
    draw_eyes(c, &v);
    draw_smile(c, &v);
}
