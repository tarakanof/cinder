#include "bot_sol_priv.h"

#include <math.h>

#define STROKE_SEGS 10
#define STROKE_W 128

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

static void put(uint16_t *p, uint32_t rgb, float cover, uint32_t alpha)
{
    uint32_t k = (uint32_t)(cover * (alpha + (alpha >> 7)) + 0.5f);
    if (k >= 256) *p = pack(rgb);
    else if (k) *p = pack(blend(unpack(*p), rgb, k));
}

static uint16_t aura_pixel(const bot_sol_t *s, const uint32_t col[5], const uint16_t solid[5], int angle, int radius)
{
    int k = angle / SOL_Q, f = angle % SOL_Q, edge[5], i;
    const int16_t *a = s->held[k], *b = s->held[k + 1];
    for (i = 4; i > 0; i--) {
        edge[i] = a[i - 1] + (b[i - 1] - a[i - 1]) * f / SOL_Q - radius + SOL_Q / 2;
        if (edge[i] >= SOL_Q) break;
    }
    uint32_t c = col[i];
    bool mixed = false;
    if (!i) {
        int rim = (int)(SOL_R_DISC * SOL_Q) - radius + SOL_Q / 2;
        if (rim < SOL_Q) {
            c = rim > 0 ? blend(0, c, (uint32_t)rim * 4) : 0;
            mixed = true;
        }
    }
    for (int j = i + 1; j < 5; j++) {
        if (edge[j] <= 0) continue;
        c = blend(c, col[j], (uint32_t)edge[j] * 4);
        mixed = true;
    }
    return mixed ? pack(c) : solid[i];
}

static void base_row(const bot_sol_t *s, uint16_t *row, int x1, int x2, int y)
{
    int iy = y >= SOL_C ? y - SOL_C : SOL_C - 1 - y;
    int in = s->polar_x[iy], out = in + s->polar_off[iy + 1] - s->polar_off[iy];
    const uint32_t *aura = s->night ? NIGHT : DAY;
    const uint32_t col[5] = { aura[0], aura[1], aura[2], aura[3], s->core[y] };
    uint16_t solid[5], core[4];
    for (int i = 0; i < 4; i++) {
        solid[i] = pack(col[i]);
        core[i] = dithered(col[4], i, y);
    }
    const bot_sol_polar_t *polar = s->polar ? s->polar + s->polar_off[iy] : NULL;
    for (int x = x1; x < x2;) {
        if (x >= SOL_C - in && x < SOL_C + in) {
            int end = SOL_C + in < x2 ? SOL_C + in : x2;
            while (x < end) *row++ = core[x & 3], x++;
            continue;
        }
        int ix = x >= SOL_C ? x - SOL_C : SOL_C - 1 - x;
        if (ix >= out) {
            *row++ = 0;
            x++;
            continue;
        }
        bot_sol_polar_t p = polar ? polar[ix - in] : sol_polar(ix, iy);
        int angle = p.angle;
        if (x < SOL_C) angle = SOL_TURN / 2 - angle;
        if (y < SOL_C) angle = SOL_TURN - angle;
        if (angle >= SOL_TURN) angle -= SOL_TURN;
        solid[4] = core[x & 3];
        *row++ = aura_pixel(s, col, solid, angle, p.radius);
        x++;
    }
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

static void draw_oval(view_t v, const bot_sol_shape_t *p)
{
    float cx = p->x0 / SOL_SHAPE_Q, cy = p->y0 / SOL_SHAPE_Q, a = p->rx / SOL_SHAPE_Q, b = p->ry / SOL_SHAPE_Q;
    float ia = 1 / (a * a), ib = 1 / (b * b), core_a = a - 1.5f, core_b = b - 1.5f;
    uint32_t rgb = (uint32_t)p->r << 16 | (uint32_t)p->g << 8 | p->b;
    for (int y = v.y1; y < v.y2; y++) {
        uint16_t *row = v.px + (ptrdiff_t)(y - v.y1) * v.stride;
        float dy = y + 0.5f - cy, flat = -1;
        if (core_a > 0 && core_b > 0 && fabsf(dy) < core_b) flat = core_a * sqrtf(1 - dy * dy / (core_b * core_b));
        for (int x = v.x1; x < v.x2; x++) {
            float dx = x + 0.5f - cx, cover = 1;
            if (fabsf(dx) >= flat) {
                float f = 1 - dx * dx * ia - dy * dy * ib;
                float g = 2 * sqrtf(dx * dx * ia * ia + dy * dy * ib * ib);
                cover = g > 0 ? f / g + 0.5f : 1;
                if (cover <= 0) continue;
                if (cover > 1) cover = 1;
            }
            put(&row[x - v.x1], rgb, cover, p->alpha);
        }
    }
}

static void draw_stroke(view_t v, const bot_sol_shape_t *p)
{
    float px[STROKE_SEGS + 1], py[STROKE_SEGS + 1], near[STROKE_W], hw = p->rx / SOL_SHAPE_Q, reach = hw + 0.5f;
    uint32_t rgb = (uint32_t)p->r << 16 | (uint32_t)p->g << 8 | p->b;
    for (int i = 0; i <= STROKE_SEGS; i++) {
        float k = (float)i / STROKE_SEGS, a = (1 - k) * (1 - k), b = 2 * k * (1 - k), c = k * k;
        px[i] = (a * p->x0 + b * p->x1 + c * p->x2) / SOL_SHAPE_Q;
        py[i] = (a * p->y0 + b * p->y1 + c * p->y2) / SOL_SHAPE_Q;
    }
    int w = v.x2 - v.x1;
    if (w > STROKE_W) return;
    for (int y = v.y1; y < v.y2; y++) {
        uint16_t *row = v.px + (ptrdiff_t)(y - v.y1) * v.stride;
        float cy = y + 0.5f;
        for (int x = 0; x < w; x++) near[x] = reach * reach;
        for (int i = 0; i < STROKE_SEGS; i++) {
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
            float cover = hw > 0.5f && near[x] <= (hw - 0.5f) * (hw - 0.5f) ? 1 : reach - sqrtf(near[x]);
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
    for (int y = y1; y < y2; y++) base_row(s, v.px + (ptrdiff_t)(y - y1) * v.stride, x1, x2, y);
    for (int i = 0; i < BOT_SOL_SHAPES; i++) {
        view_t part = v;
        if (s->shape[i].kind == SOL_NONE || !narrow(&part, &s->shape[i])) continue;
        if (s->shape[i].kind == SOL_OVAL) draw_oval(part, &s->shape[i]);
        else draw_stroke(part, &s->shape[i]);
    }
}
