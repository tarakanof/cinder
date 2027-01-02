#include "emulate.h"

int weather_start(int opa, int face);
int weather_mercury(int q);
int weather_drop(int q);
int weather_paint(int scene, int i, int n);
uint16_t *weather_px(void);

static long differ(int px)
{
    const uint16_t *a = MEM(call(NULL, SYM_weather_px, 0, 0, 0)), *c = weather_px();
    long n = 0;
    for (int i = 0; i < px; i++) n += a[i] != c[i];
    return n;
}

static bool judge(const char *name, double px, double cyc, double most_ms, long wrong)
{
    double ms = cyc / 240e3;
    printf("| %s | %.0f | %.2f | %.1f |\n", name, px, ms, cyc / px);
    if (wrong) printf("cost: FAIL %s: %ld pixels differ from the same code run natively\n", name, wrong);
    else if (ms > most_ms) printf("cost: FAIL %s takes %.2f ms (at most %.2f)\n", name, ms, most_ms);
    return !wrong && ms <= most_ms;
}

static bool frame(const char *name, int scene, int opa, int face, double most_ms)
{
    sum_t s = {0};
    long wrong = call(NULL, SYM_weather_start, opa, face, 0) != (uint32_t)weather_start(opa, face);
    for (int i = 0, px = 1; px >= 0; i++)
        for (int n = 0; (px = (int)call(&s, SYM_weather_paint, scene, i, n)) > 0; n++) {
            wrong += px != weather_paint(scene, i, n);
            wrong += differ(px);
            s.px += px;
        }
    return judge(name, s.px, s.cyc, most_ms, wrong);
}

static bool prepare(const char *name, uint32_t fn, int from, int to, int px, double most_ms)
{
    double most = 0;
    for (int q = from; q <= to; q += 3) {
        sum_t s = {0};
        call(&s, fn, q, 0, 0);
        most = fmax(most, s.cyc);
    }
    return judge(name, px, most, most_ms, 0);
}

int main(void)
{
    bool ok = true;
    load();
    printf("| Weather | px | ms, one core | cycles a px |\n|---|---|---|---|\n");
    ok &= frame("Arrival, clouds step", 0, 170, 255, 10.8);
    ok &= frame("Arrival, between the steps", 1, 170, 255, 1.9);
    ok &= frame("Whole page, a step of its fade", 2, 255, 170, 26);
    ok &= frame("Whole page, kept for the iris", 3, 255, 255, 10.6);
    ok &= frame("Whole page, kept in a fade", 3, 255, 170, 26);
    ok &= prepare("Mercury", SYM_weather_mercury, 200, 368, 3192, 1.4);
    ok &= prepare("Forecast drop", SYM_weather_drop, 0, 1440, 1156, 1.6);
    return !ok;
}
