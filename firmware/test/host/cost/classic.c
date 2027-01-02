#include "emulate.h"

int classic_start(int badge);
int classic_boxes(void);
int classic_bounds(void);
int classic_label(void);
int classic_paint(int from);
uint16_t *classic_px(void);

enum { W = 472, H = 466 };

static bool judge(const char *name, const sum_t *s, double most_ms, long wrong)
{
    double ms = s->cyc / 240e3;
    printf("| %s | %.0f | %.3f |\n", name, s->px, ms);
    if (getenv("COST_FUNCTIONS"))
        for (int i = 0; i < NFN; i++)
            if ((double)s->of[i] > 0.03 * s->cyc) printf("   %s %.0f%%\n", FN[i], 100 * (double)s->of[i] / s->cyc);
    if (wrong) printf("cost: FAIL %s: %ld results differ from the same code run natively\n", name, wrong);
    else if (ms > most_ms) printf("cost: FAIL %s takes %.3f ms (at most %.3f)\n", name, ms, most_ms);
    return !wrong && ms <= most_ms;
}

static bool one(const char *name, uint32_t fn, int native, double most_ms)
{
    sum_t s = {0};
    return judge(name, &s, most_ms, call(&s, fn, 0, 0, 0) != (uint32_t)native);
}

static bool paint(const char *name, double most_ms)
{
    sum_t s = {0};
    long wrong = 0;
    for (int y = 0, px; (px = (int)call(&s, SYM_classic_paint, y, 0, 0)) > 0; y += 8) {
        wrong += px != classic_paint(y);
        s.px += px - 1;
    }
    const uint16_t *a = MEM(call(NULL, SYM_classic_px, 0, 0, 0)), *c = classic_px();
    for (int i = 0; i < W * H; i++) wrong += a[i] != c[i];
    return judge(name, &s, most_ms, wrong);
}

int main(int argc, char **argv)
{
    bool ok = true;
    const double free = argc > 1 ? 1e9 : 0;
    (void)argv;
    load();
    printf("| Classic's outline swap | px | ms, one core |\n|---|---|---|\n");
    for (int badge = 1; badge >= 0; badge--) {
        call(NULL, SYM_classic_start, badge, 0, 0);
        classic_start(badge);
        ok &= one("Areas of a new outline of the same shape", SYM_classic_boxes, classic_boxes(), free + 0.54);
        ok &= one("Bounds of the finished letters", SYM_classic_bounds, classic_bounds(), free + 0.7);
        ok &= one("Letters to the shown label", SYM_classic_label, classic_label(), free + 0.49);
        ok &= paint(badge ? "Outline, label, eyes and badge" : "Outline, label and eyes", free + (badge ? 5.1 : 3.2));
    }
    return !ok;
}
