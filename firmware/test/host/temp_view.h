#pragma once

/* The weather page with its LVGL, iris and bake task on the host, for test_temp_view.c and paced_weather.c. Includes this firmware's own or, from paced.sh, an older temp_face.c. */

#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "display/lv_display_private.h"
#include "iris.h"
#include "iris_fx.h"
#include "span_stats.h"
#include "two_core.h"
#include "wire.h"

#include "../../main/temp_face.c"

#define W IRIS_W
#define H IRIS_H
#define FPS 60
#define BAKE_FRAMES 17
enum { BOT, WEATHER };
#define PAGES_HERE 7

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint16_t s_fb[W * H];
static uint8_t s_pool[PAGE_CANVAS_BYTES];
static lv_display_t *s_disp;
static lv_obj_t *s_old_page;
static pages_nav_t s_nav = {.order = {BOT, WEATHER}, .n = PAGES_HERE};
static atomic_llong s_now_us;

static struct {
    pthread_mutex_t m;
    pthread_cond_t c;
    int baked, let;
} s_gate = {.m = PTHREAD_MUTEX_INITIALIZER, .c = PTHREAD_COND_INITIALIZER};

int64_t esp_timer_get_time(void) { return atomic_load(&s_now_us); }
uint32_t esp_random(void) { return 7; }
void esp_log_host(esp_log_level_t level, const char *tag, const char *fmt, ...) { (void)level, (void)tag, (void)fmt; }

static void (*s_span_hook)(int span, int64_t us);

/* The bake task reports its time right before it publishes the bake: it waits here until the test lets the bake land. */
void timing_add(int span, int64_t us)
{
    if (span != SPAN_WX_BAKE) {
        if (s_span_hook) s_span_hook(span, us);
        return;
    }
    pthread_mutex_lock(&s_gate.m);
    s_gate.baked++;
    while (s_gate.let < s_gate.baked) pthread_cond_wait(&s_gate.c, &s_gate.m);
    pthread_mutex_unlock(&s_gate.m);
}

static uint32_t tick_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static void flush_cb(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    int w = lv_area_get_width(a);
    for (int y = a->y1; y <= a->y2; y++) wire_row(d, &s_fb[y * W + a->x1], (uint16_t *)px + (y - a->y1) * w, w);
    lv_display_flush_ready(d);
}

static void round_cb(lv_event_t *e)
{
    lv_area_t *a = lv_event_get_param(e);
    a->x1 &= ~1, a->y1 &= ~1, a->x2 |= 1, a->y2 |= 1;
}

static int s_px;

static void drawn_cb(lv_event_t *e)
{
    (void)e;
    if (iris_fx_capturing()) return;
    for (uint32_t i = 0; i < s_disp->inv_p; i++)
        if (!s_disp->inv_area_joined[i]) s_px += (int)lv_area_get_size(&s_disp->inv_areas[i]);
}

static void show(int page)
{
    page_weather_show(page == WEATHER);
    if (page == BOT) lv_obj_remove_flag(s_old_page, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_old_page, LV_OBJ_FLAG_HIDDEN);
    s_nav.page = page;
}

bool pages_step(pages_nav_t *nav, int steps)
{
    nav->pos = (nav->pos + steps + nav->n) % nav->n;
    show(nav->order[nav->pos]);
    return true;
}

bool pages_goto(pages_nav_t *nav, int pos) { return pages_step(nav, pos - nav->pos); }

static wx_obs_t air(int aqi)
{
    return (wx_obs_t){.valid = true, .enabled = true, .has_temp = true, .temp_c = 12, .now_min = -1, .rise_min = -1, .set_min = -1,
                      .has_today = true, .min_c = 6, .max_c = 14, .has_cloud = true, .cloud = 30, .has_aqi = true, .aqi = aqi};
}

static wx_obs_t temp(int hi)
{
    wx_obs_t o = air(20);
    o.max_c = hi;
    return o;
}

static wx_obs_t reading(int value, int hi)
{
    wx_obs_t o = temp(hi);
    o.temp_c = value;
    return o;
}

static double s_clock = 100;
static const wx_obs_t *s_obs;
static int s_land_in;
static bool s_never_land;

static int job(void) { return atomic_load(&s_job.state); }

static void land(void)
{
    pthread_mutex_lock(&s_gate.m);
    s_gate.let++;
    pthread_cond_broadcast(&s_gate.c);
    pthread_mutex_unlock(&s_gate.m);
    while (job() != WX_JOB_DONE) sched_yield();
    s_land_in = 0;
}

static int bakes(void)
{
    pthread_mutex_lock(&s_gate.m);
    int n = s_gate.let + (s_gate.baked > s_gate.let);
    pthread_mutex_unlock(&s_gate.m);
    return n;
}

/* px: drawn by LVGL or painted; painted: of those, straight to the panel. */
typedef struct {
    int px, painted;
    bool iris, loading;
} frame_t;

static frame_t frame(void)
{
    s_clock += 1.0 / FPS;
    atomic_store(&s_now_us, (long long)(s_clock * 1e6));
    bool busy = job() == WX_JOB_QUEUED || job() == WX_JOB_RUNNING;
    if (busy && !s_land_in) s_land_in = BAKE_FRAMES;
    else if (busy && !s_never_land && --s_land_in == 0) land();
    frame_t f = {.loading = temp_face_loading()};
    page_fx_frame(s_clock, f.loading);
    f.iris = page_fx_wipe_start() || page_fx_finishing(s_clock);
    temp_face_update(s_obs, false, 1.0 / FPS);
    s_px = 0;
    lv_refr_now(s_disp);
    int px, sends;
    f.px = s_px;
    if (!iris_fx_sent(&px, &sends)) f.px += f.painted = px;
    return f;
}

static void go(int steps) { page_go(&s_nav, steps, s_clock); }

static void settle(double s)
{
    for (int i = 0; i < s * FPS; i++) frame();
}

static void home(void)
{
    if (s_nav.page == WEATHER) go(-1);
    s_never_land = false;
    settle(1.5);
    CHECK(s_nav.page == BOT && !page_fx_wipe_start() && !s_job.bufs, "back on the other page with weather's memory free");
}

#define NOW 1782042600LL
#define DAY_S 86400

static wx_obs_t weather(int value, int cloud)
{
    wx_obs_t o = reading(value, 24);
    o.cloud = cloud;
    o.now_min = 720;
    o.observed_at = NOW;
    o.has_obs_age = o.has_utc_offset = o.has_rain = o.has_wind = o.has_pop = true;
    o.wind_kmh = 38;
    o.pop = 24;
    o.sunrise = NOW - 17400;
    o.sunset = NOW + 25800;
    o.utc_offset = 3600;
    o.aqi = 62;
    o.day_n = WX_DAYS;
    for (int i = 0; i < WX_DAYS; i++)
        o.day[i] = (wx_day_t){.t = NOW + 40200 + DAY_S * i, .end = NOW + 40200 + DAY_S * (i + 1), .pop = (signed char)(20 * i), .min_c = (short)(i - 3), .max_c = (short)(12 + i)};
    return o;
}

typedef struct {
    const char *name;
    int face;
    wx_obs_t obs;
} look_t;

#define LOOKS 9

static const look_t *looks(void)
{
    static look_t l[LOOKS];
    if (l[0].name) return l;
    wx_obs_t cloudy = weather(12, 70), rain = weather(12, 100), soon = weather(12, 100);
    rain.has_now_rain = true;
    rain.now_rain = 1;
    soon.rain_n = 1;
    soon.rain_spell[0] = (wx_spell_t){.start = NOW + 7200, .end = NOW + 14400, .intensity = 2};
    const look_t all[LOOKS] = {{"Temperature, cloudy", WXF_TEMP, cloudy}, {"Temperature, overcast", WXF_TEMP, weather(12, 100)}, {"Temperature, clear", WXF_TEMP, weather(21, 3)},
                               {"Rain now", WXF_RAIN, rain}, {"Rain forecast", WXF_CAST, soon}, {"Wind", WXF_WIND, cloudy}, {"Next days", WXF_DAYS, cloudy},
                               {"Sun", WXF_SUN, cloudy}, {"Air", WXF_AIR, cloudy}};
    memcpy(l, all, sizeof l);
    return l;
}

static void open_look(const look_t *l)
{
    home();
    s_obs = &l->obs;
    go(1);
    s_faces.pick = l->face;
    while (temp_face_loading() || page_fx_wipe_start()) frame();
}

static void view_init(void)
{
    lv_init();
    lv_tick_set_cb(tick_ms);
    static uint16_t buf[2][W * 60];
    s_disp = lv_display_create(W, H);
    lv_display_set_flush_cb(s_disp, flush_cb);
    lv_display_add_event_cb(s_disp, round_cb, LV_EVENT_INVALIDATE_AREA, NULL);
    lv_display_set_buffers(s_disp, buf[0], buf[1], sizeof buf[0], LV_DISPLAY_RENDER_MODE_PARTIAL);
    CHECK(two_core_init(), "the second core helps");
    iris_fx_init(s_disp);
    lv_display_add_event_cb(s_disp, drawn_cb, LV_EVENT_RENDER_START, NULL);
    page_canvas_init(s_pool, sizeof s_pool);
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    s_old_page = lv_obj_create(scr);
    lv_obj_remove_style_all(s_old_page);
    lv_obj_set_size(s_old_page, W, H);
    lv_obj_set_style_bg_color(s_old_page, lv_color_hex(0x305070), 0);
    lv_obj_set_style_bg_opa(s_old_page, LV_OPA_COVER, 0);
    temp_face_create(scr);
    page_fx_create();
    show(BOT);
}
