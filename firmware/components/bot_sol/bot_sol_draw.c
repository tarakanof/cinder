#include "bot_sol_priv.h"

#include <math.h>
#include <string.h>

/* Chords of the most bent stroke, the happy eye; flatter ones get as many as stay this close to their curve. */
#define STROKE_SEGS 10
#define STROKE_BEND 96.0f
#define STROKE_W 128
/* Rounding of the ring's angles and radii, 1/64 px. */
#define SOL_GUARD 8

static const uint32_t DAY[4] = { 0x56130A, 0xFF4820, 0xFF8A1D, 0xFFE56E };
static const uint32_t NIGHT[4] = { 0x261422, 0x6F3036, 0xB35241, 0xFF9665 };

bot_sol_polar_t sol_polar(int ix, int iy)
{
    float x = ix + 0.5f, y = iy + 0.5f;
    return (bot_sol_polar_t){ (uint16_t)lroundf(atan2f(y, x) * (float)(SOL_TURN / 6.283185307179586)),
                              (uint16_t)lroundf(sqrtf(x * x + y * y) * SOL_Q) };
}

static uint16_t pack(uint32_t c)
{
    return (uint16_t)(((c >> 8) & 0xF800) | ((c >> 5) & 0x07E0) | ((c >> 3) & 0x001F));
}

static uint16_t dithered(uint32_t c, int x, int y)
{
    static const uint8_t BAYER[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };
    uint32_t d = BAYER[y & 3][x & 3], r = (c >> 16) + d / 2, g = (c >> 8 & 0xFF) + d / 4, b = (c & 0xFF) + d / 2;
    return pack((r < 255 ? r : 255) << 16 | (g < 255 ? g : 255) << 8 | (b < 255 ? b : 255));
}

static uint32_t unpack(uint16_t p)
{
    uint32_t r = p >> 11, g = (p >> 5) & 63, b = p & 31;
    return (r << 3 | r >> 2) << 16 | (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2);
}

static uint32_t blend(uint32_t a, uint32_t b, uint32_t k)
{
    uint32_t rb = ((a & 0xFF00FF) * (256 - k) + (b & 0xFF00FF) * k) >> 8;
    uint32_t g = ((a & 0x00FF00) * (256 - k) + (b & 0x00FF00) * k) >> 8;
    return (rb & 0xFF00FF) | (g & 0x00FF00);
}

static uint32_t strength(uint32_t alpha)
{
    return alpha + (alpha >> 7);
}

static inline void put(uint16_t *p, uint32_t rgb, float cover, uint32_t alpha)
{
    uint32_t k = (uint32_t)(cover * strength(alpha) + 0.5f);
    if (k >= 256) *p = pack(rgb);
    else if (k) *p = pack(blend(unpack(*p), rgb, k));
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

typedef struct {
    const int16_t (*held)[4];
    const uint16_t *calm;
    uint32_t col[5];
    uint16_t solid[4];
    uint16_t core[4];
} row_t;

/* How far contour j lies outside the pixel's inner edge, 1/64 px: 64 and more is inside, 0 and less outside. */
static inline int edge_at(const int16_t *a, int j, int f, int lim)
{
    return a[j] + ((a[j + 4] - a[j]) * f >> 6) - lim;
}

static __attribute__((noinline)) uint16_t mixed_pixel(const row_t *r, uint16_t core, int angle, int radius)
{
    const int16_t *a = r->held[angle / SOL_Q];
    int edge[5], i;
    for (i = 4; i > 0; i--) {
        edge[i] = edge_at(a, i - 1, angle % SOL_Q, radius - SOL_Q / 2);
        if (edge[i] >= SOL_Q) break;
    }
    if (i == 4) return core;
    uint32_t c = r->col[i];
    if (!i) {
        int rim = (int)(SOL_R_DISC * SOL_Q) - radius + SOL_Q / 2;
        if (rim < SOL_Q) c = rim > 0 ? blend(0, c, (uint32_t)rim * 4) : 0;
    }
    for (int j = i + 1; j < 5; j++)
        if (edge[j] > 0) c = blend(c, r->col[j], (uint32_t)edge[j] * 4);
    return pack(c);
}

/* Ring pixels x to end on one side of the row: ix steps by dir, the angle is turn + or - the quadrant's.
   A pixel whole between two contours also gives the colour of the next ones, as far as no contour can reach. */
static inline __attribute__((always_inline)) void ring_run(const row_t *r, const bot_sol_polar_t *p, uint16_t *d, int x, int end, int ix, int iy,
                                                           int dir, int turn, int sign)
{
    const int rim = (int)(SOL_R_DISC * SOL_Q) - SOL_Q / 2;
    uint16_t *const stop = d + (end - x);
    const int phase = x - (int)((uintptr_t)d / 2 & 3);
    while (d < stop) {
        bot_sol_polar_t o;
        if (p) o = *p;
        else o = sol_polar(ix, iy);
        int angle = turn + sign * o.angle, k = angle >> 6, f = angle & (SOL_Q - 1), lim = o.radius - SOL_Q / 2, room, n;
        const int16_t *a = r->held[k];
        int near = edge_at(a, 3, f, lim), e;
        uint32_t c;
        if (near >= SOL_Q) {
            room = near - SOL_Q;
            c = 4;
        } else {
            if ((e = edge_at(a, 2, f, lim)) >= SOL_Q) c = 3, room = e - SOL_Q;
            else {
                if (e > near) near = e;
                if ((e = edge_at(a, 1, f, lim)) >= SOL_Q) c = 2, room = e - SOL_Q;
                else {
                    if (e > near) near = e;
                    if ((e = edge_at(a, 0, f, lim)) >= SOL_Q) c = 1, room = e - SOL_Q;
                    else {
                        if (e > near) near = e;
                        c = 0;
                        room = rim - o.radius;
                    }
                }
            }
            if (near > 0 || room < 0) {
                *d = mixed_pixel(r, r->core[((uintptr_t)d / 2 + phase) & 3], angle, o.radius);
                d++;
                ix += dir;
                if (p) p += dir;
                continue;
            }
            if (-near < room) room = -near;
        }
        n = room > SOL_GUARD ? 1 + (int)((uint32_t)(room - SOL_GUARD) * r->calm[k] >> 16) : 1;
        if (n > SOL_SKIP) n = SOL_SKIP;
        if (n > stop - d) n = (int)(stop - d);
        ix += dir * n;
        if (p) p += dir * n;
        if (c == 4) {
            do *d = r->core[((uintptr_t)d / 2 + phase) & 3], d++;
            while (--n);
        } else {
            c = r->solid[c];
            do *d++ = (uint16_t)c;
            while (--n);
        }
    }
}

static __attribute__((noinline)) void ring_half(const bot_sol_t *s, const row_t *r, uint16_t *d, int x, int end, int iy, bool right, bool low)
{
    int ix = right ? x - SOL_C : SOL_C - 1 - x, half = SOL_TURN / 2;
    if (!s->polar) {
        ring_run(r, NULL, d, x, end, ix, iy, right ? 1 : -1, !right ? half : low ? 0 : SOL_TURN, right == low ? 1 : -1);
        return;
    }
    const bot_sol_polar_t *p = s->polar + s->polar_off[iy] + ix - s->polar_x[iy];
    if (right && low) ring_run(r, p, d, x, end, ix, iy, 1, 0, 1);
    else if (right) ring_run(r, p, d, x, end, ix, iy, 1, SOL_TURN, -1);
    else if (low) ring_run(r, p, d, x, end, ix, iy, -1, half, -1);
    else ring_run(r, p, d, x, end, ix, iy, -1, half, 1);
}

static int within(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static void base_row(const bot_sol_t *s, row_t *r, uint16_t *row, int x1, int x2, int y)
{
    bool low = y >= SOL_C;
    int iy = low ? y - SOL_C : SOL_C - 1 - y;
    int in = s->polar_x[iy], out = in + s->polar_off[iy + 1] - s->polar_off[iy];
    r->col[4] = s->core[y];
    for (int i = 0; i < 4; i++) r->core[i] = dithered(r->col[4], i, y);
    int a = within(SOL_C - out, x1, x2), b = within(SOL_C - in, x1, x2), c = within(SOL_C + in, x1, x2), d = within(SOL_C + out, x1, x2);
    memset(row, 0, (size_t)(a - x1) * sizeof *row);
    if (a < b) ring_half(s, r, row + (a - x1), a, b, iy, false, low);
    fill(row + (b - x1), b, c, r->core);
    if (c < d) ring_half(s, r, row + (c - x1), c, d, iy, true, low);
    memset(row + (d - x1), 0, (size_t)(x2 - d) * sizeof *row);
}

void sol_shape_bounds(const bot_sol_shape_t *p, float *x1, float *y1, float *x2, float *y2)
{
    float q = 1 / SOL_SHAPE_Q, x = p->x0 * q, y = p->y0 * q, rx = p->rx * q + 1, ry = p->ry * q + 1;
    *x1 = x, *x2 = x, *y1 = y, *y2 = y;
    if (p->kind == SOL_STROKE) {
        *x1 = fminf(x, fminf(p->x1 * q, p->x2 * q));
        *x2 = fmaxf(x, fmaxf(p->x1 * q, p->x2 * q));
        ry = rx;
        float dy = p->y0 - 2.0f * p->y1 + p->y2, k = dy != 0 ? (p->y0 - p->y1) / dy : 0;
        float turn = k > 0 && k < 1 ? ((1 - k) * (1 - k) * p->y0 + 2 * k * (1 - k) * p->y1 + k * k * p->y2) * q : y;
        *y1 = fminf(fminf(y, turn), p->y2 * q);
        *y2 = fmaxf(fmaxf(y, turn), p->y2 * q);
    }
    *x1 -= rx;
    *x2 += rx;
    *y1 -= ry;
    *y2 += ry;
}

typedef struct {
    uint16_t *px;
    int stride, x1, y1, x2, y2;
} view_t;

static bool narrow(view_t *v, const bot_sol_shape_t *p)
{
    float x1, y1, x2, y2;
    sol_shape_bounds(p, &x1, &y1, &x2, &y2);
    int l = (int)floorf(x1), t = (int)floorf(y1), r = (int)ceilf(x2), b = (int)ceilf(y2);
    if (t < v->y1) t = v->y1;
    if (l < v->x1) l = v->x1;
    if (r > v->x2) r = v->x2;
    if (b > v->y2) b = v->y2;
    if (l >= r || t >= b) return false;
    *v = (view_t){ v->px + (ptrdiff_t)(t - v->y1) * v->stride + (l - v->x1), v->stride, l, t, r, b };
    return true;
}

/* Coverage at (dx, dy) from the centre of the ellipse with 1/a2, 1/b2: 0 and 1 without the root. */
static inline float oval_cover(float dx, float dy, float ia, float ib)
{
    float gx = dx * ia, gy = dy * ib, f = 1 - dx * gx - dy * gy, n2 = 4 * (gx * gx + gy * gy);
    if (4 * f * f >= n2) return f > 0;
    return f * sol_rsqrt(n2) + 0.5f;
}

static void draw_oval(view_t v, const bot_sol_shape_t *p)
{
    float cx = p->x0 / SOL_SHAPE_Q, cy = p->y0 / SOL_SHAPE_Q, a = p->rx / SOL_SHAPE_Q, b = p->ry / SOL_SHAPE_Q;
    float ia = 1 / (a * a), ib = 1 / (b * b), core_a = a - 1.5f, core_b = b - 1.5f, icb = core_b > 0 ? 1 / (core_b * core_b) : 0, mid = cx - 0.5f;
    uint32_t rgb = (uint32_t)p->r << 16 | (uint32_t)p->g << 8 | p->b;
    const uint16_t ink = pack(rgb), px[4] = { ink, ink, ink, ink };
    for (int y = v.y1; y < v.y2; y++) {
        uint16_t *row = v.px + (ptrdiff_t)(y - v.y1) * v.stride - v.x1;
        float dy = y + 0.5f - cy, room = core_a > 0 && core_b > 0 ? 1 - dy * dy * icb : 0;
        float half = room > 0 ? core_a * room * sol_rsqrt(room) : 0;
        int from = sol_ceil(mid - half), to = sol_floor(mid + half) + 1;
        for (int x = from < v.x2 ? from - 1 : v.x2 - 1; x >= v.x1; x--) {
            float cover = oval_cover(x - mid, dy, ia, ib);
            if (cover <= 0) break;
            put(&row[x], rgb, cover, p->alpha);
        }
        for (int x = to > v.x1 ? to : v.x1; x < v.x2; x++) {
            float cover = oval_cover(x - mid, dy, ia, ib);
            if (cover <= 0) break;
            put(&row[x], rgb, cover, p->alpha);
        }
        if (from < v.x1) from = v.x1;
        if (to > v.x2) to = v.x2;
        if (from >= to) continue;
        if (room > 0 && p->alpha == 255) fill(row + from, from, to, px);
        else
            for (int x = from; x < to; x++) put(&row[x], rgb, room > 0 ? 1 : oval_cover(x - mid, dy, ia, ib), p->alpha);
    }
}

static void draw_stroke(view_t v, const bot_sol_shape_t *p)
{
    float px[STROKE_SEGS + 1], py[STROKE_SEGS + 1], near[STROKE_W], hw = p->rx / SOL_SHAPE_Q, reach = hw + 0.5f;
    uint32_t rgb = (uint32_t)p->r << 16 | (uint32_t)p->g << 8 | p->b;
    float bx = (p->x0 - 2 * p->x1 + p->x2) / SOL_SHAPE_Q, by = (p->y0 - 2 * p->y1 + p->y2) / SOL_SHAPE_Q;
    int segs = 1;
    while (segs < STROKE_SEGS && (bx * bx + by * by) * (STROKE_SEGS * STROKE_SEGS * STROKE_SEGS * STROKE_SEGS) >
                                     STROKE_BEND * STROKE_BEND * (segs * segs * segs * segs)) segs++;
    for (int i = 0; i <= segs; i++) {
        float k = (float)i / segs, a = (1 - k) * (1 - k), b = 2 * k * (1 - k), c = k * k;
        px[i] = (a * p->x0 + b * p->x1 + c * p->x2) / SOL_SHAPE_Q;
        py[i] = (a * p->y0 + b * p->y1 + c * p->y2) / SOL_SHAPE_Q;
    }
    int w = v.x2 - v.x1;
    if (w > STROKE_W) return;
    for (int y = v.y1; y < v.y2; y++) {
        uint16_t *row = v.px + (ptrdiff_t)(y - v.y1) * v.stride;
        float cy = y + 0.5f;
        for (int x = 0; x < w; x++) near[x] = reach * reach;
        for (int i = 0; i < segs; i++) {
            if (cy < fminf(py[i], py[i + 1]) - reach || cy > fmaxf(py[i], py[i + 1]) + reach) continue;
            float vx = px[i + 1] - px[i], vy = py[i + 1] - py[i], l2 = vx * vx + vy * vy, inv = l2 > 0 ? 1 / l2 : 0;
            int from = (int)floorf(fminf(px[i], px[i + 1]) - reach) - v.x1;
            int to = (int)ceilf(fmaxf(px[i], px[i + 1]) + reach) - v.x1;
            for (int x = from > 0 ? from : 0; x < w && x < to; x++) {
                float wx = v.x1 + x + 0.5f - px[i], wy = cy - py[i], k = (wx * vx + wy * vy) * inv;
                k = k > 0 ? (k < 1 ? k : 1) : 0;
                float dx = wx - k * vx, dy = wy - k * vy, d2 = dx * dx + dy * dy;
                if (d2 < near[x]) near[x] = d2;
            }
        }
        for (int x = 0; x < w; x++) {
            if (near[x] >= reach * reach) continue;
            float cover = hw > 0.5f && near[x] <= (hw - 0.5f) * (hw - 0.5f) ? 1 : reach - near[x] * sol_rsqrt(near[x]);
            put(&row[x], rgb, cover, p->alpha);
        }
    }
}

void bot_sol_draw(const bot_sol_t *s, const bot_sol_target_t *dst, const bot_sol_box_t *clip)
{
    if (!s->started || !dst->px) return;
    int x1 = dst->x > 0 ? dst->x : 0, y1 = dst->y > 0 ? dst->y : 0;
    int x2 = dst->x + dst->w, y2 = dst->y + dst->h;
    if (clip) {
        if (clip->x > x1) x1 = clip->x;
        if (clip->y > y1) y1 = clip->y;
        if (clip->x + clip->w < x2) x2 = clip->x + clip->w;
        if (clip->y + clip->h < y2) y2 = clip->y + clip->h;
    }
    if (x2 > BOT_SOL_SIZE) x2 = BOT_SOL_SIZE;
    if (y2 > BOT_SOL_SIZE) y2 = BOT_SOL_SIZE;
    if (x1 >= x2 || y1 >= y2) return;
    view_t v = { dst->px + (ptrdiff_t)(y1 - dst->y) * dst->stride + (x1 - dst->x), dst->stride, x1, y1, x2, y2 };
    const uint32_t *aura = s->night ? NIGHT : DAY;
    row_t r = { .held = s->held, .calm = s->calm, .col = { aura[0], aura[1], aura[2], aura[3] } };
    for (int i = 0; i < 4; i++) r.solid[i] = pack(r.col[i]);
    for (int y = y1; y < y2; y++) base_row(s, &r, v.px + (ptrdiff_t)(y - y1) * v.stride, x1, x2, y);
    for (int i = 0; i < BOT_SOL_SHAPES; i++) {
        view_t part = v;
        if (s->shape[i].kind == SOL_NONE || !narrow(&part, &s->shape[i])) continue;
        if (s->shape[i].kind == SOL_OVAL) draw_oval(part, &s->shape[i]);
        else draw_stroke(part, &s->shape[i]);
    }
}
