#include <stdio.h>

#include "bot_sol_draw.c"

#define N 128

static double exact(const bot_sol_shape_t *p, double x, double y)
{
    double best = 1e9;
    for (int i = 0; i <= 4000; i++) {
        double k = i / 4000.0, a = (1 - k) * (1 - k), b = 2 * k * (1 - k), c = k * k;
        double dx = (a * p->x0 + b * p->x1 + c * p->x2) / SOL_SHAPE_Q - x, dy = (a * p->y0 + b * p->y1 + c * p->y2) / SOL_SHAPE_Q - y;
        best = fmin(best, dx * dx + dy * dy);
    }
    return fmin(fmax(p->rx / SOL_SHAPE_Q + 0.5 - sqrt(best), 0), 1);
}

int main(void)
{
    static uint16_t px[N * N];
    double worst = 0;
    for (int bend = 0; bend <= (int)STROKE_BEND; bend += 3) {
        double off = 0;
        for (int side = -1; side <= 1; side += 2) {
            const int q = (int)SOL_SHAPE_Q, mid = 64 * q, rise = side * bend * q / 2;
            const bot_sol_shape_t p = {.kind = SOL_STROKE, .x0 = 34 * q, .x1 = 64 * q, .x2 = 94 * q, .y0 = mid + rise / 2, .y1 = mid - rise / 2,
                                       .y2 = mid + rise / 2 + 3, .rx = 6 * q, .alpha = 255, .r = 255, .g = 255, .b = 255};
            view_t v = {px, N, 0, 0, N, N};
            memset(px, 0, sizeof px);
            if (narrow(&v, &p)) draw_stroke(v, &p);
            for (int y = 0; y < N; y++)
                for (int x = 0; x < N; x++) off = fmax(off, fabs((px[y * N + x] >> 5 & 63) / 63.0 - exact(&p, x + 0.5, y + 0.5)));
        }
        printf("stroke bent by %2d px: coverage off by %.3f at most\n", bend, off);
        worst = fmax(worst, off);
    }
    if (worst < 0.27) return 0;
    printf("FAIL a chord leaves its curve by more than a quarter pixel: %.3f\n", worst);
    return 1;
}
