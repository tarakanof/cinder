#include "emulate.h"

void comet_start(void);
void sol_start(void);
int comet_step(int us, int mood, int text);
int sol_step(int us, int mood, int text);
int comet_paint(int i, int n);
int sol_paint(int i, int n);
int iris_start(int same);
int raster_outline(int triangle);
int raster_eye(void);
int raster_row(int eye, int y);
int iris_ring(int from, int to);
int iris_paint(int i, int n, int wire);
uint16_t *target_px(void);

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

#define LEVELS 3

static long s_wrong;

static int off(int a, int b) { return abs(a - b) > LEVELS; }

static int compare(int px, int own)
{
    if (px <= 0) return px;
    const uint16_t *a = MEM(call(NULL, SYM_target_px, 0, 0, 0)), *c = target_px();
    if (px != own) s_wrong += px;
    else
        for (int k = 0; k < px; k++) s_wrong += off(a[k] >> 11, c[k] >> 11) || off(a[k] >> 5 & 63, c[k] >> 5 & 63) || off(a[k] & 31, c[k] & 31);
    return px;
}

static int paint(sum_t *s, bool sol, int i, int n)
{
    int px = (int)call(s, sol ? SYM_sol_paint : SYM_comet_paint, i, n, 0);
    return compare(px, sol ? sol_paint(i, n) : comet_paint(i, n));
}

static int step_both(sum_t *s, bool sol, int us, int mood, int text)
{
    int n = (int)call(s, sol ? SYM_sol_step : SYM_comet_step, us, mood, text), own = sol ? sol_step(us, mood, text) : comet_step(us, mood, text);
    s_wrong += n != own;
    return n;
}

typedef struct { const char *name; bool sol; int us, mood, text; double most_ms, most_areas; } scene_t;

static bool scene(const scene_t *k, bool judge)
{
    static sum_t step, draw, full;
    int t = 0, steps = 3600000 / k->us;
    double worst = 0;
    step = draw = full = (sum_t){0};
    call(NULL, k->sol ? SYM_sol_start : SYM_comet_start, 0, 0, 0);
    if (k->sol) sol_start();
    else comet_start();
    s_wrong = 0;
    step_both(NULL, k->sol, 0, k->mood, k->text);
    for (int n = 0, px; (px = paint(&full, k->sol, 0, n)) > 0; n++) full.px += px;
    for (int i = 0; i < 40; i++) step_both(NULL, k->sol, t += k->us, k->mood, k->text);
    for (int i = 0; i < steps; i++) {
        double was = step.cyc + draw.cyc;
        int areas = step_both(&step, k->sol, t += k->us, k->mood, k->text);
        draw.areas += areas;
        for (int a = 0; a < areas; a++)
            for (int n = 0, px; (px = paint(&draw, k->sol, a, n)) > 0; n++) draw.px += px;
        if (step.cyc + draw.cyc - was > worst) worst = step.cyc + draw.cyc - was;
    }
    double ms = draw.cyc / 240e3 / steps, areas = draw.areas / steps;
    printf("| %s | %.1f | %.2f | %.0f | %.2f | %.2f | %.2f | %.0f | %.1f |\n", k->name, 1e6 / k->us, areas, draw.px / steps, step.cyc / 240e3 / steps, ms,
           worst / 240e3, draw.px > 0 ? draw.cyc / draw.px : 0, full.cyc / 240e3);
    if (getenv("COST_FUNCTIONS")) top_functions(&draw);
    if (s_wrong) {
        printf("cost: FAIL %s: %ld pixels differ from the same code run natively, so the cycles are wrong too\n", k->name, s_wrong);
        return false;
    }
    if (!judge || (ms <= k->most_ms && areas <= k->most_areas)) return true;
    printf("cost: FAIL %s: %.2f ms of drawing (at most %.2f), %.2f areas (at most %.2f)\n", k->name, ms, k->most_ms, areas, k->most_areas);
    return false;
}

/* A step of the iris's ring at 60 fps: mixing it on one core. */
static bool ring(int from, int to, int same, int wire, double most_ms, bool judge)
{
    sum_t mix = {0};
    int sends = 0;
    s_wrong = 0;
    call(NULL, SYM_iris_start, same, 0, 0);
    iris_start(same);
    int n = (int)call(NULL, SYM_iris_ring, from, to, 0);
    s_wrong += n != iris_ring(from, to);
    for (int i = 0; i < n; i++)
        for (int k = 0, px; (px = compare((int)call(&mix, SYM_iris_paint, i, k, wire), iris_paint(i, k, wire))) > 0; k++) mix.px += px, sends++;
    double ms = mix.cyc / 240e3;
    printf("| Iris %d to %d px, %d%% equal%s | %.0f | %d | %.2f | %.1f |\n", from, to, same * 100 / 32, wire ? ", bytes swapped" : "", mix.px, sends, ms, mix.cyc / mix.px);
    if (s_wrong) printf("cost: FAIL the iris differs from the same code run natively (%ld px)\n", s_wrong);
    else if (judge && ms > most_ms) printf("cost: FAIL the iris mixes for %.2f ms (at most %.2f)\n", ms, most_ms);
    return !s_wrong && (!judge || ms <= most_ms);
}

/* Core 1's outline, and an eye. */
static bool raster(const char *name, int shape, double most_ms, bool judge)
{
    sum_t sum = {0};
    s_wrong = 0;
    if (shape < 2) call(&sum, SYM_raster_outline, shape, 0, 0), raster_outline(shape);
    else call(&sum, SYM_raster_eye, 0, 0, 0), raster_eye();
    for (int y = 0; compare((int)call(NULL, SYM_raster_row, shape == 2, y, 0), raster_row(shape == 2, y)) > 0; y++) {}
    double ms = sum.cyc / 240e3;
    printf("| %s | %.2f |\n", name, ms);
    if (getenv("COST_FUNCTIONS")) top_functions(&sum);
    if (s_wrong) printf("cost: FAIL %s differs from the same code run natively (%ld px)\n", name, s_wrong);
    else if (judge && ms > most_ms) printf("cost: FAIL %s takes %.2f ms (at most %.2f)\n", name, ms, most_ms);
    return !s_wrong && (!judge || ms <= most_ms);
}

/* A face in an iris, at 50 fps. */
static bool blocks(bool sol, int rows, int off, double most_ms, bool judge)
{
    const int start = sol ? SYM_sol_start : SYM_comet_start, step = sol ? SYM_sol_step : SYM_comet_step, paint = sol ? SYM_sol_blocks : SYM_comet_blocks;
    const char *name = sol ? "Sol" : "Comet";
    sum_t sum = {0};
    enum { STEPS = 60 };
    int t = 0, calls = 0;
    call(NULL, start, 0, 0, 0);
    for (int i = 0; i < 40; i++) call(NULL, step, t += 20000, 2, 2);
    for (int i = 0; i < STEPS; i++) {
        call(NULL, step, t += 20000, 2, 2);
        calls += (int)call(&sum, paint, rows, off, 0);
    }
    double ms = sum.cyc / 240e3 / STEPS;
    printf("| %s in blocks of %d rows, page %d px lower | %.1f | %.2f |\n", name, rows, off, (double)calls / STEPS, ms);
    if (getenv("COST_FUNCTIONS")) top_functions(&sum);
    if (judge && ms > most_ms) printf("cost: FAIL %s in blocks of %d rows takes %.2f ms (at most %.2f)\n", name, rows, ms, most_ms);
    return !judge || ms <= most_ms;
}

int main(int argc, char **argv)
{
    static const scene_t SCENES[] = {
        {"Comet working, 60 fps", false, 16667, 2, 1, 7.6, 2.8}, {"Comet working, knob's 19 fps", false, 52000, 2, 1, 8.8, 3.3},
        {"Comet idle", false, 16667, 0, 0, 2.4, 1.4},            {"Comet done", false, 16667, 5, 1, 5.1, 1.0},
        {"Comet arriving, 60 fps", false, 16667, 2, 2, 8.2, 17},  {"Comet arriving, 45 fps", false, 22222, 2, 2, 8.2, 17},
        {"Sol working, 60 fps", true, 16667, 2, 1, 7.1, 2},      {"Sol working, knob's 31 fps", true, 32300, 2, 1, 6.6, 2},
        {"Sol idle", true, 16667, 0, 0, 7.1, 2},                 {"Sol error", true, 16667, 4, 1, 8.5, 2},
        {"Sol arriving, 60 fps", true, 16667, 2, 2, 7.1, 1},
    };
    bool ok = true;
    load();
    printf("| Scene | fps | areas | px a step | step ms | draw ms | worst step + draw ms | cycles a px | full redraw ms |\n|---|---|---|---|---|---|---|---|---|\n");
    for (size_t i = 0; i < sizeof SCENES / sizeof *SCENES; i++) ok &= scene(&SCENES[i], argc < 2);
    static const struct { int from, to, same; double most_ms, wire_ms; } RINGS[] = {{146, 166, 0, 6.4, 7.2}, {146, 166, 16, 4.3, 5.2}, {220, 235, 0, 9.4, 10.6}, {220, 235, 16, 6.4, 7.7}, {265, 270, 16, 3.8, 4.4}};
    printf("| Ring | px | transfers | mix ms, one core | cycles a px |\n|---|---|---|---|---|\n");
    for (size_t i = 0; i < sizeof RINGS / sizeof *RINGS; i++) {
        ok &= ring(RINGS[i].from, RINGS[i].to, RINGS[i].same, 0, RINGS[i].most_ms, argc < 2);
        ok &= ring(RINGS[i].from, RINGS[i].to, RINGS[i].same, 1, RINGS[i].wire_ms, argc < 2);
    }
    printf("| In an iris | calls a step | ms, one core |\n|---|---|---|\n");
    ok &= blocks(false, 24, 0, 6.45, argc < 2);
    ok &= blocks(false, 24, 4, 6.65, argc < 2);
    ok &= blocks(true, 24, 0, 0.8, argc < 2);
    ok &= blocks(true, 24, 4, 0.8, argc < 2);
    printf("| Rasteriser | ms |\n|---|---|\n");
    ok &= raster("Round outline", 0, 48, argc < 2);
    ok &= raster("Error triangle", 1, 44, argc < 2);
    ok &= raster("Happy eye", 2, 5.2, argc < 2);
    (void)argv;
    return !ok;
}
