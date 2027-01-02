/* What an arrival of the weather page costs on the knob, estimated from what each frame draws (docs/workflow.md, Display regression checks). Runs this version's page or an older one's; checks nothing. */
#include <time.h>

#include "temp_view.h"

#define FRAME_S 0.016
#define AREA_MS 2.1
#define LVGL_MS 0.31e-3
#define SHEETS_MS 0.42e-3
#define BASE_MS 2.2
#define SETTERS_MS 4.1
#define FADE_MS 3.2
#define PAINT_PREP_MS 0.6
#ifdef WEATHER_BY_LVGL
#define MERCURY_MS 10.8
#else
#define MERCURY_MS 1.2
#endif
#define SEND_MS 0.133
#define SWEEP_MS 0.108e-3
#define PAINTER_MS 0.071e-3

static int s_areas, s_lv_px;

static void areas_cb(lv_event_t *e)
{
    (void)e;
    if (iris_fx_capturing()) return;
    for (uint32_t i = 0; i < s_disp->inv_p; i++) {
        if (s_disp->inv_area_joined[i] || s_disp->inv_areas[i].x2 <= 1) continue;
        s_areas++;
        s_lv_px += (int)lv_area_get_size(&s_disp->inv_areas[i]);
    }
}

typedef struct {
    double work;
    bool drew;
} cost_t;

static cost_t paced_frame(double dt)
{
    s_clock += dt;
    atomic_store(&s_now_us, (long long)(s_clock * 1e6));
    page_fx_frame(s_clock, temp_face_loading());
    int merc = s_shown.merc_q, sprites = s_shown.sprite_opa, px, sends;
    temp_face_update(s_obs, false, dt);
    s_areas = s_lv_px = 0;
    lv_refr_now(s_disp);
    iris_fx_sent(&px, &sends);
    bool mercury = merc != s_shown.merc_q, fade = sprites != s_shown.sprite_opa;
    cost_t c = {.work = BASE_MS + (mercury ? MERCURY_MS : 0), .drew = s_lv_px || px};
    if (s_lv_px) c.work += SETTERS_MS + (fade ? FADE_MS : 0) + AREA_MS * s_areas + (s_rain && s_lv_px > 30000 ? SHEETS_MS : LVGL_MS) * s_lv_px;
    if (px) c.work += PAINT_PREP_MS + AREA_MS + SEND_MS * sends + (SWEEP_MS + PAINTER_MS) * px;
    if (getenv("WEATHER_FRAMES")) printf("  %.3f: LVGL %6d in %d, painted %6d in %d, %5.1f ms%s\n", s_t, s_lv_px, s_areas, px, sends, c.work, c.drew ? "" : ", nothing changed");
    return c;
}

static int by_size(const void *a, const void *b) { return (*(const double *)a > *(const double *)b) - (*(const double *)a < *(const double *)b); }

static void arrivals(const char *name, const wx_obs_t *obs, int face, int visits)
{
    static double gap[20000];
    int n = 0, late = 0, shown = 0;
    double busy = 0;
    double next = 0, after = 0, sum = 0, work = 0, span = 0;
    for (int v = 0; v < visits; v++) {
        home();
        s_obs = obs;
        go(1);
        s_faces.pick = face;
        while (temp_face_loading()) frame();
        s_clock += 0.004 * v / visits;
        while (page_fx_wipe_start()) frame();
        double t = s_clock, done = t + 0.0087, last = done;
        bool rests = false;
        for (int k = 0; s_t < WX_ARRIVE_S;) {
            double dt = fmax(FRAME_S, done + 0.001 - t);
            cost_t c = paced_frame(dt);
            t += dt;
            done = t + c.work / 1000;
            work = fmax(work, c.work);
            if (!c.drew) {
                rests = true;
                continue;
            }
            double g = (done - last) * 1000;
            last = done;
            k++;
            if (k == 1) next = fmax(next, g);
            if (k == 2) after = fmax(after, g);
            gap[n++] = g;
            sum += g;
            if (!rests) busy = fmax(busy, g), late += g > 40;
            rests = false;
            shown++;
        }
        span += WX_ARRIVE_S;
    }
    qsort(gap, (size_t)n, sizeof *gap, by_size);
    printf("| %s | %.0f | %.0f | %.1f / %.1f / %.1f | %.1f | %.1f | %.1f | %.1f |\n", name, next, after, sum / n, gap[n * 95 / 100], gap[n - 1], busy, (double)late / visits, shown / span, work);
}

static double host_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

static double s_keep[1000];

static double keeping(int visits)
{
    qsort(s_keep, (size_t)visits, sizeof *s_keep, by_size);
    return s_keep[visits / 2];
}

static void keep(int v)
{
    double t0 = host_ms();
    CHECK(iris_fx_capture(), "the page is kept");
    s_keep[v] = host_ms() - t0;
}

/* Milliseconds on this computer, not the knob: compare builds, looks and moments with each other. */
static void departures(const look_t *l, int visits)
{
    static const double AFTER[] = {0.4, 6};
    printf("| %s |", l->name);
    for (int i = 0; i < 2; i++) {
        for (int v = 0; v < visits; v++) {
            open_look(l);
            settle(AFTER[i] + 0.2 * v / visits);
            keep(v);
        }
        printf(" %.3f |", keeping(visits));
    }
    wx_obs_t next = l->obs;
    next.cloud = next.cloud > 50 ? 3 : 100;
    next.has_now_rain = !next.has_now_rain;
    bool fades = l->face == WXF_TEMP || l->face == WXF_RAIN;
    for (int v = 0; v < visits && fades; v++) {
        open_look(l);
        settle(3);
        s_obs = &next;
        for (int k = 0; k < 2 * FPS && s_shown.face_opa != 170; k++) frame();
        CHECK(s_shown.face_opa == 170, "%s: new weather fades the page", l->name);
        keep(v);
    }
    if (fades) printf(" %.3f |\n", keeping(visits));
    else printf(" |\n");
}

int main(int argc, char **argv)
{
    int visits = argc > 1 ? atoi(argv[1]) : 20;
    view_init();
    if (getenv("WEATHER_EXITS")) {
        printf("| Page kept, host ms | in the arrival | at rest | in a fade |\n|---|---:|---:|---:|\n");
        for (int i = 0; i < LOOKS; i++) departures(&looks()[i], visits < 1000 ? visits : 1000);
        return failures != 0;
    }
    lv_display_add_event_cb(s_disp, areas_cb, LV_EVENT_RENDER_START, NULL);
    printf("| Arrival | first gap ms | second | gap mean / p95 / max | without a rest: max | over 40 | refreshes a second | longest frame ms |\n|---|---:|---:|---:|---:|---:|---:|---:|\n");
    for (int i = 0; i < LOOKS; i++) arrivals(looks()[i].name, &looks()[i].obs, looks()[i].face, visits);
    return 0;
}
