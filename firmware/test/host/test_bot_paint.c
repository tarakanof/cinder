#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "../../main/bot_paint.c"

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint32_t s_seed = 1;
static uint32_t rnd(uint32_t n)
{
    s_seed = s_seed * 1664525 + 1013904223;
    return (s_seed >> 8) % n;
}

/* Runs of empty, full and mixed alpha, as edges, letters and discs have them. */
static void alpha_fill(uint8_t *a, int n)
{
    for (int i = 0, run = 0, kind = 0; i < n; i++) {
        if (!run--) run = (int)rnd(11), kind = (int)rnd(3);
        a[i] = kind == 2 ? (uint8_t)rnd(256) : kind ? 255 : 0;
    }
}

static void test_mask_row(void)
{
    enum { ROW = 96 };
    static uint8_t a[3 * ROW + 4] __attribute__((aligned(4)));
    uint16_t was[ROW], out[ROW], want[ROW];
    int laid = 0;
    for (int k = 0; k < 40000 && failures < 5; k++) {
        const int w = 1 + (int)rnd(50), x = (int)rnd(40), y = (int)rnd(3), x1 = (int)rnd(ROW), x2 = (int)rnd(ROW);
        const bp_mask_t m = {x, 0, w, 3, a + rnd(4), (uint16_t)rnd(65536)};
        alpha_fill(a, sizeof a);
        for (int i = 0; i < ROW; i++) was[i] = out[i] = want[i] = (uint16_t)rnd(65536);
        for (int i = x1; i <= x2; i++) {
            if (i < x || i >= x + w) continue;
            const uint8_t v = m.a[y * w + i - x];
            if (v) want[i] = v == 255 ? m.color : lv_color_16_16_mix(m.color, was[i], v);
            laid += v > 0;
        }
        bp_mask_row(&m, out, y, x1, x2);
        CHECK(!memcmp(out, want, sizeof out), "mask %d: %d px wide at %d, row from %d to %d", k, w, x, x1, x2);
    }
    CHECK(laid > 100000, "%d px laid", laid);
}

static void test_ink(void)
{
    enum { IW = 61, IH = 23 };
    static uint32_t src[IW * IH];
    static uint16_t px[IW * IH];
    static uint8_t a[IW * IH];
    bp_ink_t ink[IH], part[IH];
    int empty = 0;
    for (int k = 0; k < 6000 && failures < 5; k++) {
        iris_rect_t want = {IW, IH, -1, -1};
        const uint32_t share = rnd(4) * 40;
        for (int y = 0; y < IH; y++) {
            const bool none = rnd(3) == 0;
            for (int x = 0; x < IW; x++) src[y * IW + x] = (none || rnd(160) >= share ? 0 : (1 + rnd(255)) << 24) | rnd(1 << 24);
        }
        const iris_rect_t box = bp_ink_scan(ink, src, IW, IH);
        for (int y = 0; y < IH; y++) {
            int first = INT16_MAX, last = -1;
            for (int x = 0; x < IW; x++)
                if (src[y * IW + x] >> 24) first = low(first, x), last = x;
            CHECK(ink[y].x1 == first && ink[y].x2 == last, "row %d: ink %d to %d, not %d to %d", y, ink[y].x1, ink[y].x2, first, last);
            if (last >= 0) want = (iris_rect_t){low(want.x1, first), low(want.y1, y), high(want.x2, last), y};
        }
        CHECK(!memcmp(&box, &want, sizeof box), "image %d: box %d,%d to %d,%d", k, box.x1, box.y1, box.x2, box.y2);
        empty += box.x1 > box.x2;
        const int x = (int)rnd(IW), y = (int)rnd(IH);
        const iris_rect_t r = {x, y, x + (int)rnd((uint32_t)(IW - x)), y + (int)rnd((uint32_t)(IH - y))};
        const int w = r.x2 - r.x1 + 1, h = r.y2 - r.y1 + 1;
        memset(px, 0xA5, sizeof px);
        memset(a, 0xA5, sizeof a);
        bp_ink_copy(px, a, part, src, IW, ink, &r);
        for (int i = 0; i < w * h; i++) {
            const uint32_t c = src[(r.y1 + i / w) * IW + r.x1 + i % w];
            const uint16_t rgb = lv_color_to_u16(lv_color_hex(c & 0xFFFFFF));
            CHECK(a[i] == c >> 24, "image %d, px %d: alpha %d, not %d", k, i, a[i], (int)(c >> 24));
            CHECK(px[i] == (c >> 24 ? rgb : 0xA5A5), "image %d, px %d: colour %04x", k, i, px[i]);
            CHECK(!a[i] || (i % w >= part[i / w].x1 && i % w <= part[i / w].x2), "image %d, px %d outside its row's ink", k, i);
        }
        CHECK(w * h == IW * IH || a[w * h] == 0xA5, "image %d: written past its end", k);
    }
    CHECK(empty > 100, "%d empty images", empty);
}

static void outline(bp_ring_t *r, int cx, int cy, double rx, double ry)
{
    r->y = cy - (int)ry;
    r->n = (2 * (int)ry + BP_ROWS) / BP_ROWS;
    for (int k = 0; k < r->n; k++) {
        const double t = (k * BP_ROWS - ry) / ry, half = rx * sqrt(t * t < 1 ? 1 - t * t : 0);
        r->edge[k] = (bp_edge_t){{(int16_t)(cx - half), (int16_t)(cx + half - 24)}, {(int16_t)(cx - half + 24), (int16_t)(cx + half)}};
        for (int s = 0; s < 2; s++)
            if (r->edge[k].x1[s] > r->edge[k].x2[s]) r->edge[k].x1[s] = INT16_MAX, r->edge[k].x2[s] = -1;
    }
}

/* All three searches, whatever the shapes. */
static void boxes_in_full(const bp_ring_t *was, const bp_ring_t *is, bp_boxes_t *out)
{
    iris_rect_t c[3][CELLS];
    bool on[3][CELLS];
    uint8_t from[3][CELLS + 1];
    out->n = 0;
    for (int side = 0; side < 2; side++) {
        for (int k = 0; k < CELLS; k++) {
            on[0][k] = cell(was, k, side, &c[0][k]);
            on[1][k] = cell(is, k, side, &c[1][k]);
            on[2][k] = on[0][k] || on[1][k];
            c[2][k] = !on[0][k] ? c[1][k] : !on[1][k] ? c[0][k] : hull(&c[0][k], &c[1][k]);
        }
        const int apart = cut(c[0], on[0], from[0]) + cut(c[1], on[1], from[1]);
        const bool one = cut(c[2], on[2], from[2]) <= apart;
        for (int i = one ? 2 : 0; i < (one ? 3 : 2); i++) take(c[i], from[i], out);
    }
    for (int i = 1; i < out->n; i++)
        for (int k = i; k > 0 && out->r[k - 1].y1 > out->r[k].y1; k--) {
            const iris_rect_t r = out->r[k];
            out->r[k] = out->r[k - 1];
            out->r[k - 1] = r;
        }
}

static void test_ring_boxes(void)
{
    static bp_ring_t was, is;
    static bp_boxes_t got, want;
    int same = 0, apart = 0;
    for (int k = 0; k < 3000 && failures < 5; k++) {
        const int cx = 232 + (int)rnd(9), cy = 229 + (int)rnd(9);
        const double rx = 190 + rnd(14), ry = 190 + rnd(14);
        memset(&was, (int)rnd(256), sizeof was);
        memset(&is, (int)rnd(256), sizeof is);
        outline(&was, cx, cy, rx, ry);
        if (k % 3) outline(&is, cx, cy, rx, ry);
        else outline(&is, cx, cy - (int)rnd(40), 190 + rnd(14), 190 + rnd(14));
        if (k % 3 == 2) is.edge[rnd((uint32_t)is.n)].x2[rnd(2)] += 2;
        bp_ring_boxes(&was, &is, &got);
        boxes_in_full(&was, &is, &want);
        same += same_shape(&was, &is);
        apart += !same_shape(&was, &is);
        CHECK(got.n == want.n && !memcmp(got.r, want.r, (size_t)want.n * sizeof *want.r), "outlines %d: %d boxes, not the %d of the full search", k, got.n, want.n);
    }
    CHECK(same >= 1000 && apart >= 1900, "%d pairs of one shape, %d of two", same, apart);
}

int main(void)
{
    test_mask_row();
    test_ink();
    test_ring_boxes();
    if (failures) return 1;
    printf("bot paint: ok\n");
    return 0;
}
