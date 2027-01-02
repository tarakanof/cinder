#include "bot_paint.h"

#include <limits.h>
#include <string.h>

#include "draw/sw/lv_draw_sw_mask_private.h"
#include "esp_attr.h"
#include "lvgl.h"

static int low(int a, int b) { return a < b ? a : b; }
static int high(int a, int b) { return a > b ? a : b; }

void bp_ring_scan(bp_ring_t *ring, const uint16_t *px, int x, int y, int w, int h)
{
    ring->y = y;
    ring->n = (h + BP_ROWS - 1) / BP_ROWS;
    for (int k = 0; k < ring->n; k++) ring->edge[k] = (bp_edge_t){{INT16_MAX, INT16_MAX}, {-1, -1}};
    for (int j = 0; j < h; j++, px += w) {
        bp_edge_t *e = &ring->edge[j / BP_ROWS];
        for (int s = 0; s < 2; s++) {
            int a = s ? high(IRIS_CX - x, 0) : 0, b = s ? w - 1 : low(IRIS_CX - x, w) - 1;
            while (a <= b && !px[a]) a++;
            while (b >= a && !px[b]) b--;
            if (a > b) continue;
            e->x1[s] = (int16_t)low(e->x1[s], x + a);
            e->x2[s] = (int16_t)high(e->x2[s], x + b);
        }
    }
}

typedef uint32_t __attribute__((may_alias)) word_t;

static void lay(uint16_t *out, const uint8_t *a, int n, uint16_t color)
{
    const uint8_t *end = a + n;
    while (a < end) {
        int step = 4 - (int)((uintptr_t)a & 3);
        if (step == 4 && end - a >= 4) {
            const uint32_t four = *(const word_t *)a;
            if (!four || four == UINT32_MAX) {
                if (four) out[0] = out[1] = out[2] = out[3] = color;
                a += 4, out += 4;
                continue;
            }
        }
        for (; step > 0 && a < end; step--, a++, out++)
            if (*a) *out = *a == 255 ? color : lv_color_16_16_mix(color, *out, *a);
    }
}

void bp_mask_row(const bp_mask_t *m, uint16_t *out, int y, int x1, int x2)
{
    if (!m->a || y < m->y || y >= m->y + m->h) return;
    x1 = high(x1, m->x);
    x2 = low(x2, m->x + m->w - 1);
    if (x1 > x2) return;
    lay(out + x1, m->a + (y - m->y) * m->w + x1 - m->x, x2 - x1 + 1, m->color);
}

void bp_glyph(const bp_glyph_t *g, uint16_t color, uint8_t opa, uint16_t *out, int stride, const iris_rect_t *clip)
{
    const int x1 = high(clip->x1, g->x), x2 = low(clip->x2, g->x + g->w - 1), y1 = high(clip->y1, g->y), y2 = low(clip->y2, g->y + g->h - 1);
    uint8_t mix[16];
    if (x1 > x2 || y1 > y2 || opa <= LV_OPA_MIN) return;
    for (int i = 0; i < 16; i++) mix[i] = opa >= LV_OPA_MAX ? (uint8_t)(i * 17) : LV_OPA_MIX2(i * 17, opa);
    for (int y = y1; y <= y2; y++) {
        uint16_t *row = out + y * stride;
        int at = (y - g->y) * g->w + x1 - g->x;
        for (int x = x1; x <= x2; x++, at++) {
            const int a = at & 1 ? g->a[at >> 1] & 15 : g->a[at >> 1] >> 4;
            if (a) row[x] = lv_color_16_16_mix(color, row[x], mix[a]);
        }
    }
}

static void disc_row(const bp_disc_t *d, uint16_t *out, int y, int x1, int x2)
{
    if (d->d <= 0 || y < d->y || y >= d->y + d->d) return;
    x1 = high(x1, d->x);
    x2 = low(x2, d->x + d->d - 1);
    if (x1 > x2) return;
    lv_opa_t a[x2 - x1 + 1] __attribute__((aligned(4)));
    void *list[] = {(void *)d->mask, NULL};
    int half = d->d / 2, row = y - d->y < half ? y : 2 * d->y + d->d - 1 - y;
    memset(a, 255, sizeof a);
    if (lv_draw_sw_mask_apply(list, a, x1, row, x2 - x1 + 1) == LV_DRAW_SW_MASK_RES_TRANSP) return;
    lay(out + x1, a, x2 - x1 + 1, d->color);
}

void bp_row(const bp_layers_t *l, uint16_t *out, int y, int x1, int x2)
{
    if (x1 > x2) return;
    memset(out + x1, 0, (size_t)(x2 - x1 + 1) * sizeof *out);
    if (y < l->page.y1 || y > l->page.y2) return;
    x1 = high(x1, l->page.x1);
    x2 = low(x2, l->page.x2);
    int k = (y - l->ring->y) / BP_ROWS;
    if (y >= l->rim.y && y < l->rim.y + l->rim.h && k < l->ring->n) {
        const uint16_t *px = l->rim.px + (y - l->rim.y) * l->rim.w - l->rim.x;
        for (int s = 0; s < 2; s++) {
            int a = high(x1, l->ring->edge[k].x1[s]), b = low(x2, l->ring->edge[k].x2[s]);
            if (a <= b) memcpy(out + a, px + a, (size_t)(b - a + 1) * sizeof *out);
        }
    }
    bp_mask_row(&l->hint, out, y, x1, x2);
    bp_mask_row(&l->glint, out, y, x1, x2);
    for (int i = 0; i < 2; i++) disc_row(&l->disc[i], out, y, x1, x2);
    for (int i = 0; i < 2; i++) bp_mask_row(&l->eye[i], out, y, x1, x2);
    if (!l->label.px || y < l->label.y || y >= l->label.y + l->label.h) return;
    const int at = (y - l->label.y) * l->label.w - l->label.x;
    const bp_ink_t *ink = &l->label.ink[y - l->label.y];
    x1 = high(x1, l->label.x + ink->x1);
    x2 = low(x2, l->label.x + ink->x2);
    for (int x = x1; x <= x2; x++) {
        uint8_t a = l->label.a[at + x];
        if (a) out[x] = a == 255 ? l->label.px[at + x] : lv_color_16_16_mix(l->label.px[at + x], out[x], a);
    }
}

iris_rect_t bp_ink_scan(bp_ink_t *ink, const uint32_t *src, int w, int h)
{
    iris_rect_t box = {w, h, -1, -1};
    for (int y = 0; y < h; y++, src += w) {
        int a = 0, b = w - 1;
        while (a + 4 <= w && !((src[a] | src[a + 1] | src[a + 2] | src[a + 3]) >> 24)) a += 4;
        while (a < w && !(src[a] >> 24)) a++;
        while (b - 3 > a && !((src[b] | src[b - 1] | src[b - 2] | src[b - 3]) >> 24)) b -= 4;
        while (b > a && !(src[b] >> 24)) b--;
        ink[y] = a < w ? (bp_ink_t){(int16_t)a, (int16_t)b} : (bp_ink_t){INT16_MAX, -1};
        if (a == w) continue;
        box = (iris_rect_t){low(box.x1, a), low(box.y1, y), high(box.x2, b), y};
    }
    return box;
}

void bp_ink_copy(uint16_t *px, uint8_t *a, bp_ink_t *to, const uint32_t *src, int stride, const bp_ink_t *ink, const iris_rect_t *r)
{
    const int w = r->x2 - r->x1 + 1;
    for (int y = r->y1; y <= r->y2; y++, px += w, a += w, to++) {
        const uint32_t *from = src + y * stride + r->x1;
        memset(a, 0, (size_t)w);
        *to = (bp_ink_t){INT16_MAX, -1};
        const int x1 = high(ink[y].x1, r->x1) - r->x1, x2 = low(ink[y].x2, r->x2) - r->x1;
        if (x1 > x2) continue;
        *to = (bp_ink_t){(int16_t)x1, (int16_t)x2};
        for (int x = x1; x <= x2; x++) {
            const uint32_t c = from[x];
            if (!(c >> 24)) continue;
            px[x] = (uint16_t)(((c >> 8) & 0xF800) | ((c >> 5) & 0x07E0) | ((c >> 3) & 0x001F));
            a[x] = (uint8_t)(c >> 24);
        }
    }
}

static int cost(const iris_rect_t *r)
{
    int px = (r->x2 - r->x1 + 1) * (r->y2 - r->y1 + 1);
    return px + (px + IRIS_SEND_MAX - 1) / IRIS_SEND_MAX * IRIS_SEND_PX;
}

static iris_rect_t hull(const iris_rect_t *a, const iris_rect_t *b)
{
    return (iris_rect_t){low(a->x1, b->x1), low(a->y1, b->y1), high(a->x2, b->x2), high(a->y2, b->y2)};
}

void bp_box(bp_boxes_t *b, iris_rect_t r)
{
    r = (iris_rect_t){high(r.x1, 0) & ~1, high(r.y1, 0) & ~1, low(r.x2, IRIS_W - 1) | 1, low(r.y2, IRIS_H - 1) | 1};
    if (r.x1 > r.x2 || r.y1 > r.y2) return;
    for (int i = 0; i < b->n; i++) {
        iris_rect_t both = hull(&b->r[i], &r);
        if (cost(&both) > cost(&b->r[i]) + cost(&r) && !(b->n == BP_BOXES && i == b->n - 1)) continue;
        b->r[i] = both;
        return;
    }
    b->r[b->n++] = r;
}

static bool cell(const bp_ring_t *ring, int row, int side, iris_rect_t *r)
{
    int top = row * BP_ROWS, k0 = (top - ring->y) / BP_ROWS, any = 0;
    if (!ring->n || top + BP_ROWS <= ring->y) return false;
    for (int k = high(k0, 0); k <= k0 + 1 && k < ring->n; k++) {
        int y1 = ring->y + k * BP_ROWS;
        if (y1 >= top + BP_ROWS || ring->edge[k].x1[side] > ring->edge[k].x2[side]) continue;
        iris_rect_t c = {ring->edge[k].x1[side] & ~1, top, ring->edge[k].x2[side] | 1, low(top + BP_ROWS, IRIS_H) - 1};
        *r = any++ ? hull(r, &c) : c;
    }
    return any;
}

#define CELLS (IRIS_H / BP_ROWS + 1)

static int cut(const iris_rect_t *c, const bool *on, uint8_t from[CELLS + 1])
{
    int best[CELLS + 1] = {0};
    for (int end = 1; end <= CELLS; end++) {
        best[end] = best[end - 1];
        from[end] = (uint8_t)end;
        if (!on[end - 1]) continue;
        iris_rect_t run = c[end - 1];
        best[end] = INT_MAX;
        for (int b = end - 1; b >= 0 && on[b]; b--) {
            run = hull(&run, &c[b]);
            int own = cost(&run), all = best[b] + own;
            if (own >= best[end]) break;
            if (all < best[end]) best[end] = all, from[end] = (uint8_t)b;
        }
    }
    return best[CELLS];
}

static void take(const iris_rect_t *c, const uint8_t from[CELLS + 1], bp_boxes_t *out)
{
    for (int end = CELLS; end > 0;) {
        int b = from[end];
        if (b == end) {
            end--;
            continue;
        }
        iris_rect_t run = c[b];
        for (int k = b + 1; k < end; k++) run = hull(&run, &c[k]);
        if (out->n < BP_BOXES) out->r[out->n++] = run;
        else out->r[BP_BOXES - 1] = hull(&out->r[BP_BOXES - 1], &run);
        end = b;
    }
}

static bool same_shape(const bp_ring_t *a, const bp_ring_t *b)
{
    return a->y == b->y && a->n == b->n && !memcmp(a->edge, b->edge, (size_t)a->n * sizeof *a->edge);
}

void bp_ring_boxes(const bp_ring_t *was, const bp_ring_t *is, bp_boxes_t *out)
{
    const bool same = same_shape(was, is);
    static EXT_RAM_BSS_ATTR iris_rect_t c[3][CELLS];
    static EXT_RAM_BSS_ATTR bool on[3][CELLS];
    static EXT_RAM_BSS_ATTR uint8_t from[3][CELLS + 1];
    out->n = 0;
    for (int side = 0; side < 2; side++) {
        for (int k = 0; k < CELLS; k++) {
            on[2][k] = cell(is, k, side, &c[2][k]);
            if (same) continue;
            on[0][k] = cell(was, k, side, &c[0][k]);
            on[1][k] = on[2][k];
            c[1][k] = c[2][k];
            on[2][k] = on[0][k] || on[1][k];
            c[2][k] = !on[0][k] ? c[1][k] : !on[1][k] ? c[0][k] : hull(&c[0][k], &c[1][k]);
        }
        int apart = same ? INT_MAX : cut(c[0], on[0], from[0]) + cut(c[1], on[1], from[1]);
        if (cut(c[2], on[2], from[2]) <= apart) {
            take(c[2], from[2], out);
        } else {
            take(c[0], from[0], out);
            take(c[1], from[1], out);
        }
    }
    for (int i = 1; i < out->n; i++) {
        iris_rect_t r = out->r[i];
        int k = i;
        for (; k > 0 && out->r[k - 1].y1 > r.y1; k--) out->r[k] = out->r[k - 1];
        out->r[k] = r;
    }
}

int bp_ring_spans(const bp_ring_t *was, const bp_ring_t *is, int y, int x1[4], int x2[4])
{
    int n = 0;
    for (int side = 0; side < 2; side++) {
        int first = n;
        for (int k = 0; k < 2; k++) {
            const bp_ring_t *ring = k ? is : was;
            int row = y < ring->y ? -1 : (y - ring->y) / BP_ROWS;
            if (row < 0 || row >= ring->n || ring->edge[row].x1[side] > ring->edge[row].x2[side]) continue;
            int a = ring->edge[row].x1[side] & ~1, b = ring->edge[row].x2[side] | 1;
            if (n > first && a <= x2[first] + 1 && b >= x1[first] - 1) {
                x1[first] = low(x1[first], a);
                x2[first] = high(x2[first], b);
                continue;
            }
            x1[n] = a;
            x2[n++] = b;
        }
    }
    return n;
}
