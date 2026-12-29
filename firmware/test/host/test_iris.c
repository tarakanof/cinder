#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "iris.h"

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static double weight(int x, int y, int d)
{
    double w = (d - hypot(x + 0.5 - IRIS_CX, y + 0.5 - IRIS_CY)) / IRIS_BAND;
    return w < 0 ? 0 : w > 1 ? 1 : w;
}

static void test_timing(void)
{
    CHECK(iris_radius(-1) == 0 && iris_radius(0) == 0 && iris_radius(0.21) == 138 && iris_radius(0.42) == IRIS_END && iris_radius(9) == IRIS_END,
          "the radius runs 0, 138, 275");
    CHECK(iris_lid(0) == 0.78 && fabs(iris_lid(0.148) - 0.78) < 1e-9 && fabs(iris_lid(0.248) - 0.39) < 1e-9 && fabs(iris_lid(0.348)) < 1e-9 &&
              iris_lid(5) == 0,
          "the lids open from 148 to 348 ms");
    /* design/motion/motion.js, wipe("wake", 60) */
    static const int SIM[] = {0, 0, 1, 4, 9, 16, 25, 37, 51, 68, 86, 105, 125, 146, 166, 185, 204, 220, 235, 248, 258, 265, 270, 273, 275};
    for (int i = 0; i < (int)(sizeof SIM / sizeof SIM[0]); i++) {
        int d = iris_radius(i / 60.0);
        CHECK(d == SIM[i], "frame %d: %d, the simulator has %d", i, d, SIM[i]);
    }
}

static uint16_t s_old[IRIS_W * IRIS_H], s_new[IRIS_W * IRIS_H], s_px[IRIS_W * IRIS_H], s_in[IRIS_W * IRIS_H];
static uint8_t s_hit[IRIS_W * IRIS_H];

static int channel_gap(uint16_t c, uint16_t a, uint16_t b, double w)
{
    const int shift[] = {11, 5, 0}, mask[] = {31, 63, 31};
    const double slack[] = {1.25, 2, 1.25};
    int bad = 0;
    for (int k = 0; k < 3; k++) {
        double want = ((a >> shift[k]) & mask[k]) * w + ((b >> shift[k]) & mask[k]) * (1 - w);
        bad += fabs(((c >> shift[k]) & mask[k]) - want) > slack[k];
    }
    return bad;
}

static void test_rects(int from, int to)
{
    iris_rect_t r[IRIS_RECTS];
    int n = iris_rects(from, to, r), missed = 0, twice = 0, odd = 0, area = 0;
    CHECK(n <= IRIS_RECTS, "%d rectangles", n);
    memset(s_hit, 0, sizeof s_hit);
    for (int i = 0; i < n; i++) {
        odd += r[i].x1 & 1 || r[i].y1 & 1 || !(r[i].x2 & 1) || !(r[i].y2 & 1) || r[i].x1 < 0 || r[i].y1 < 0 || r[i].x2 >= IRIS_W || r[i].y2 >= IRIS_H;
        area += (r[i].x2 - r[i].x1 + 1) * (r[i].y2 - r[i].y1 + 1);
        for (int y = r[i].y1; y <= r[i].y2; y++)
            for (int x = r[i].x1; x <= r[i].x2; x++) twice += s_hit[y * IRIS_W + x]++;
    }
    for (int y = 0; y < IRIS_H; y++)
        for (int x = 0; x < IRIS_W; x++)
            if (hypot(x + 0.5 - IRIS_CX, y + 0.5 - IRIS_CY) < IRIS_R - 1)
                missed += weight(x, y, from) != weight(x, y, to) && !s_hit[y * IRIS_W + x];
    CHECK(!missed && !twice && !odd, "%d to %d: %d changed px missed, %d twice, %d off the panel's grid", from, to, missed, twice, odd);
    CHECK(area <= IRIS_W * IRIS_H, "area %d", area);
}

static uint8_t s_map[IRIS_MAP_BYTES];

static void test_blend(int d)
{
    const iris_pages_t p = {s_new, s_old, s_map}, q = {s_new, s_in, s_map};
    iris_rect_t r[IRIS_RECTS];
    int n = iris_rects(0, d, r), bad = 0, seam = 0;
    memcpy(s_px, s_old, sizeof s_px);
    static uint16_t buf[IRIS_W * 60];
    for (int i = 0; i < n; i++) {
        int w = r[i].x2 - r[i].x1 + 1;
        iris_mix(buf, w, &p, &r[i], d);
        for (int y = r[i].y1; y <= r[i].y2; y++) memcpy(s_px + y * IRIS_W + r[i].x1, buf + (y - r[i].y1) * w, (size_t)w * 2);
    }
    memcpy(s_in, s_old, sizeof s_in);
    for (int i = 0; i < n; i++) iris_mix(s_in + r[i].y1 * IRIS_W + r[i].x1, IRIS_W, &q, &r[i], d);
    CHECK(!memcmp(s_in, s_px, sizeof s_in), "radius %d: mixing into the old frame gives the same", d);
    for (int y = 0; y < IRIS_H; y++)
        for (int x = 0; x < IRIS_W; x++) {
            int i = y * IRIS_W + x;
            if (hypot(x + 0.5 - IRIS_CX, y + 0.5 - IRIS_CY) >= IRIS_H / 2) continue;
            double w = d >= IRIS_END ? 1 : weight(x, y, d);
            bad += channel_gap(s_px[i], s_new[i], s_old[i], w) > 0;
            seam += (w <= 0 && s_px[i] != s_old[i]) || (w >= 1 && s_px[i] != s_new[i]);
        }
    CHECK(!bad && !seam, "radius %d: %d px off the reference mix, %d outside the feather", d, bad, seam);
}

int main(void)
{
    test_timing();
    static const int FPS[] = {60, 50, 45, 40};
    for (int k = 0; k < 4; k++)
        for (int i = 1, from = 0; from < IRIS_END; i++) {
            int to = iris_radius((double)i / FPS[k]);
            test_rects(from, to);
            from = to;
        }
    test_rects(0, IRIS_END);
    test_rects(1, 150);
    test_rects(130, IRIS_END);
    iris_map(s_map);
    srand(334);
    for (int i = 0; i < IRIS_W * IRIS_H; i++) {
        bool flat = (i / IRIS_W / 32) & 1;
        s_old[i] = flat ? 0xFFFF : (uint16_t)rand();
        s_new[i] = flat ? 0 : (uint16_t)rand();
    }
    static const int D[] = {0, 1, 2, 20, 41, 42, 43, 100, 138, 200, 232, 233, 234, 250, 274, 275};
    for (size_t i = 0; i < sizeof D / sizeof D[0]; i++) test_blend(D[i]);
    memcpy(s_new, s_old, sizeof s_new);
    test_blend(138);
    CHECK(!memcmp(s_px, s_old, sizeof s_px), "equal pages mix to themselves: no pulse");
    if (failures) return 1;
    printf("iris: ok\n");
    return 0;
}
