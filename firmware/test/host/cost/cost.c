#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LO 0x41fff000u
#define STOP 0x7ffffff0u
#define A(i) R[b + (i)]
#define MEM(a) mem_at(a)

static uint8_t mem[4 << 20];
static uint32_t R[4096], sar, b, callinc, top, lbeg, lend, lcount;
static float f[16];
static uint8_t B[16];

static inline void *mem_at(uint32_t a)
{
    if (a - LO >= sizeof mem) {
        printf("bad address %x\n", a);
        exit(1);
    }
    return mem + (a - LO);
}

static inline float F(uint32_t v) { float x; memcpy(&x, &v, 4); return x; }
static inline uint32_t U(float x) { uint32_t v; memcpy(&v, &x, 4); return v; }
static inline int32_t clampi(float x) { return x != x || x >= 2147483648.f ? INT32_MAX : x <= -2147483648.f ? INT32_MIN : (int32_t)x; }
static inline uint32_t clampu(float x) { return x != x || x >= 4294967296.f ? UINT32_MAX : x < 0 ? (uint32_t)clampi(x) : (uint32_t)x; }

#include <gen.h>

typedef struct { double px, steps, areas, ins, cyc; uint64_t of[NFN]; } sum_t;

static uint32_t call(sum_t *s, uint32_t fn, int x, int y, int z)
{
    memset(ins, 0, sizeof ins);
    memset(cyc, 0, sizeof cyc);
    b = 0;
    callinc = 8;
    R[1] = LO + sizeof mem - 64;
    R[8] = (STOP & 0x3fffffff) | 2u << 30;
    R[10] = (uint32_t)x;
    R[11] = (uint32_t)y;
    R[12] = (uint32_t)z;
    run(fn);
    for (int i = 0; s && i < NFN; i++) s->ins += (double)ins[i], s->cyc += (double)cyc[i], s->of[i] += cyc[i];
    return R[10];
}

static void top_functions(const sum_t *s)
{
    bool seen[NFN] = {false};
    printf("  ");
    for (int n = 0; n < 6; n++) {
        int most = -1;
        for (int i = 0; i < NFN; i++)
            if (!seen[i] && (most < 0 || s->of[i] > s->of[most])) most = i;
        seen[most] = true;
        if ((double)s->of[most] * 50 > s->cyc) printf(" %s %.0f%%", FN[most], 100 * (double)s->of[most] / s->cyc);
    }
    printf("\n");
}

typedef struct { const char *name; bool sol; int us, mood, text; double most_ms, most_areas; } scene_t;

static bool scene(const scene_t *k, bool judge)
{
    static sum_t step, draw, full;
    uint32_t st = k->sol ? SYM_sol_step : SYM_comet_step, pt = k->sol ? SYM_sol_paint : SYM_comet_paint;
    int t = 0, steps = 3600000 / k->us;
    double worst = 0;
    step = draw = full = (sum_t){0};
    call(NULL, k->sol ? SYM_sol_start : SYM_comet_start, 0, 0, 0);
    call(NULL, st, 0, k->mood, k->text);
    for (int n = 0, px; (px = (int)call(&full, pt, 0, n, 0)) > 0; n++) full.px += px;
    for (int i = 0; i < 40; i++) call(NULL, st, t += k->us, k->mood, k->text);
    for (int i = 0; i < steps; i++) {
        double was = step.cyc + draw.cyc;
        int areas = (int)call(&step, st, t += k->us, k->mood, k->text);
        draw.areas += areas;
        for (int a = 0; a < areas; a++)
            for (int n = 0, px; (px = (int)call(&draw, pt, a, n, 0)) > 0; n++) draw.px += px;
        if (step.cyc + draw.cyc - was > worst) worst = step.cyc + draw.cyc - was;
    }
    double ms = draw.cyc / 240e3 / steps, areas = draw.areas / steps;
    printf("| %s | %.1f | %.2f | %.0f | %.2f | %.2f | %.2f | %.0f | %.1f |\n", k->name, 1e6 / k->us, areas, draw.px / steps, step.cyc / 240e3 / steps, ms,
           worst / 240e3, draw.px > 0 ? draw.cyc / draw.px : 0, full.cyc / 240e3);
    if (getenv("COST_FUNCTIONS")) top_functions(&draw);
    if (!judge || (ms <= k->most_ms && areas <= k->most_areas)) return true;
    printf("cost: FAIL %s: %.2f ms of drawing (at most %.2f), %.2f areas (at most %.2f)\n", k->name, ms, k->most_ms, areas, k->most_areas);
    return false;
}

int main(int argc, char **argv)
{
    static const scene_t SCENES[] = {
        {"Comet working, 60 fps", false, 16667, 2, 1, 5.4, 2.8}, {"Comet working, knob's 19 fps", false, 52000, 2, 1, 6.6, 3.3},
        {"Comet idle", false, 16667, 0, 0, 1.5, 1.4},            {"Comet done", false, 16667, 5, 1, 5.1, 1.0},
        {"Sol working, 60 fps", true, 16667, 2, 1, 7.1, 2},      {"Sol working, knob's 31 fps", true, 32300, 2, 1, 6.6, 2},
        {"Sol idle", true, 16667, 0, 0, 7.1, 2},                 {"Sol error", true, 16667, 4, 1, 8.5, 2},
    };
    bool ok = true;
    load();
    printf("| Scene | fps | areas | px a step | step ms | draw ms | worst step + draw ms | cycles a px | full redraw ms |\n|---|---|---|---|---|---|---|---|---|\n");
    for (size_t i = 0; i < sizeof SCENES / sizeof *SCENES; i++) ok &= scene(&SCENES[i], argc < 2);
    (void)argv;
    return !ok;
}
