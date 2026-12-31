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

#include "../../main/temp_face.c"

#define W IRIS_W
#define H IRIS_H
#define FPS 60
#define IRIS_PEAK_PX 28320
#define WHOLE_PX 200000
#define BAKE_FRAMES 17
#define OPENING_FRAMES ((int)((WX_ARRIVE_S + SUB_FADE_S) * FPS))
enum { BOT, WEATHER, PAGES_HERE };

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint16_t s_fb[W * H], s_inc[W * H];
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

/* The bake task reports its time right before it publishes the bake: it waits here until the test lets the bake land. */
void timing_add(int span, int64_t us)
{
    (void)us;
    if (span != SPAN_WX_BAKE) return;
    pthread_mutex_lock(&s_gate.m);
    s_gate.baked++;
    while (s_gate.let < s_gate.baked) pthread_cond_wait(&s_gate.c, &s_gate.m);
    pthread_mutex_unlock(&s_gate.m);
}

static uint32_t tick_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static void flush_cb(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    int w = lv_area_get_width(a);
    for (int y = a->y1; y <= a->y2; y++) memcpy(&s_fb[y * W + a->x1], (uint16_t *)px + (y - a->y1) * w, (size_t)w * 2);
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
    show_obj(s_old_page, page == BOT);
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

typedef struct {
    int px;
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
    f.px = s_px;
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

static int glass_diff(void)
{
    int n = 0;
    for (int i = 0; i < W * H; i++) n += s_inc[i] != s_fb[i] && hypot(i % W + 0.5 - 236, i / W + 0.5 - 233) < 233;
    return n;
}

static bool at_rest(void) { return s_t >= WX_ARRIVE_S && !lv_obj_has_flag(s_root, LV_OBJ_FLAG_HIDDEN); }

static bool marker_off_ring(void)
{
    if (!at_rest() || lv_obj_has_flag(s_marker, LV_OBJ_FLAG_HIDDEN) || lv_obj_has_flag(s_lo, LV_OBJ_FLAG_HIDDEN)) return false;
    if (s_rain || s_cast || s_wind || s_days || s_sun || s_air) return false;
    int value = atoi(lv_label_get_text(s_value)), lo = atoi(lv_label_get_text(s_lo)), hi = atoi(lv_label_get_text(s_hi));
    float x, y;
    wx_gauge_xy(fminf(fmaxf((float)(value - lo) / (float)(hi - lo), 0), 1), &x, &y);
    return fabsf(lv_obj_get_x(s_marker) + WX_MARKER / 2 - x) > 1 || fabsf(lv_obj_get_y(s_marker) + WX_MARKER / 2 - y) > 1;
}

typedef struct {
    int at;
    const wx_obs_t *obs;
} change_t;

typedef struct {
    int peak, after, bakes, whole, off, waits;
    bool black;
    char waiting[8];
} visit_t;

static visit_t follow(const change_t *c, int n, const char *what)
{
    visit_t v = {.bakes = -bakes()};
    int ready = -1, end = -1;
    for (int i = 0; i < 6 * FPS; i++) {
        for (int k = 0; k < n; k++)
            if (ready == c[k].at) s_obs = c[k].obs;
        frame_t f = frame();
        if (ready >= 0 || !temp_face_loading()) ready++;
        v.off += marker_off_ring();
        if (at_rest() && wx_job_late(&s_job)) {
            v.waits++;
            snprintf(v.waiting, sizeof v.waiting, "%s", lv_label_get_text(s_value));
        }
        if (f.iris) {
            if (f.px > v.peak) v.peak = f.px;
            if (ready > 0 && lv_obj_has_flag(s_root, LV_OBJ_FLAG_HIDDEN)) v.black = true;
            continue;
        }
        if (end < 0) end = i;
        if (i - end < (int)(WX_ARRIVE_S * FPS) && f.px > v.after) v.after = f.px;
        if (f.px >= WHOLE_PX && !v.whole) v.whole = i - end + 1;
    }
    v.bakes += bakes();
    memcpy(s_inc, s_fb, sizeof s_fb);
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(s_disp);
    CHECK(!glass_diff(), "%s: the page is a full redraw's (%d px differ)", what, glass_diff());
    printf("%s: %d px at most in an iris frame, %d in one of the arrival, %d bake%s, first whole redraw %d frames after the iris\n", what,
           v.peak, v.after, v.bakes, v.bakes == 1 ? "" : "s", v.whole);
    CHECK(v.peak <= IRIS_PEAK_PX, "%s: an iris frame draws no more of the page than the bands ahead (%d px)", what, v.peak);
    CHECK(!v.black, "%s: the face stays on while the iris opens over it", what);
    CHECK(v.after < WHOLE_PX, "%s: the redraw does not move into the arrival (%d px)", what, v.after);
    CHECK(!v.off, "%s: the marker is where the value belongs between the two ends on screen (%d frames off)", what, v.off);
    return v;
}

static visit_t visit(const wx_obs_t *first, const change_t *c, int n, const char *what)
{
    home();
    s_obs = first;
    go(1);
    return follow(c, n, what);
}

static bool shows_air(void) { return s_air && !strcmp(s_shown.value, "62") && !strcmp(lv_label_get_text(s_unit), "AQI"); }

static void test_new_scene(void)
{
    wx_obs_t bad = air(62), cool = temp(14);
    visit_t v = visit(&bad, NULL, 0, "steady air");
    CHECK(v.bakes == 1 && !v.whole && shows_air(), "steady air: one bake");
    for (int at = 0; at <= 30; at += at < 20 ? 5 : 1) {
        char what[64];
        snprintf(what, sizeof what, "no data, then air in frame %d", at);
        v = visit(NULL, &(change_t){at, &bad}, 1, what);
        CHECK(v.bakes == 2 && shows_air(), "%s: the new data shows in the end", what);
        CHECK(v.whole >= OPENING_FRAMES && v.whole <= OPENING_FRAMES + 6, "%s: right after the arrival (%d frames)", what, v.whole);
    }
    v = visit(&cool, &(change_t){21, &bad}, 1, "temperature, then air");
    CHECK(v.bakes == 2 && shows_air(), "temperature, then air: the new data shows in the end");
    v = visit(NULL, (change_t[]){{5, &cool}, {12, &bad}}, 2, "two changes");
    CHECK(v.bakes == 2 && shows_air(), "two changes: only the newest is baked");
    v = visit(&bad, (change_t[]){{5, &cool}, {12, &bad}}, 2, "there and back");
    CHECK(v.bakes == 1 && !v.whole && shows_air(), "there and back: nothing to bake");
}

static void leave_and_return(const wx_obs_t *baking, const wx_obs_t *then)
{
    s_never_land = true;
    s_obs = baking;
    frame();
    while (job() != WX_JOB_RUNNING) sched_yield();
    go(-1);
    settle(0.1);
    s_obs = then;
    go(1);
    frame();
    CHECK(job() == WX_JOB_RUNNING && !temp_face_loading(), "back while the ring bakes: the face is still there");
    settle(0.1);
    land();
    s_never_land = false;
    int px = frame().px;
    CHECK(page_fx_wipe_start() && job() == WX_JOB_DONE && s_io.key.hi == 14 && px <= IRIS_PEAK_PX, "a ring finished in the iris waits (%d px)", px);
}

static void test_ring(void)
{
    wx_obs_t a = temp(14), b = temp(24), c = reading(18, 24);
    visit_t v = visit(&a, &(change_t){10, &b}, 1, "a new range");
    CHECK(v.bakes == 2 && s_io.key.hi == 24 && s_io.kind == WX_BAKE_RING, "a new range: the ring follows");
    CHECK(v.waits > 0, "a new range: the old ring is seen at rest");

    v = visit(&a, &(change_t){10, &c}, 1, "a new range and value");
    CHECK(v.waits > 0 && !strcmp(v.waiting, "18\xC2\xB0"), "a new range and value: the new value does not wait (%s)", v.waiting);

    visit(&a, NULL, 0, "steady temperature");
    s_obs = &b;
    int off = 0, baking = 0;
    for (int i = 0; i < FPS; i++) {
        frame();
        baking += job() != WX_JOB_IDLE;
        off += marker_off_ring();
    }
    CHECK(baking && s_io.key.hi == 24 && !off, "a new range on an open page: the marker moves with the ring (%d frames off)", off);

    visit(&a, NULL, 0, "steady temperature");
    leave_and_return(&c, &c);
    v = follow(NULL, 0, "a ring landing in the iris");
    CHECK(v.whole >= OPENING_FRAMES && s_io.key.hi == 24 && job() == WX_JOB_IDLE, "a ring landing in the iris: shown after the arrival");
    CHECK(v.waits > 0 && !strcmp(v.waiting, "18\xC2\xB0"), "a ring landing in the iris: the newest value meanwhile (%s)", v.waiting);

    visit(&a, NULL, 0, "steady temperature");
    leave_and_return(&b, &a);
    CHECK(!wx_job_late(&s_job), "the range back as it was: nothing is put off");
    v = follow(NULL, 0, "a ring landing in the iris after the range went back");
    CHECK(v.whole >= OPENING_FRAMES, "after the range went back: the finished ring stays out of the opening (%d frames)", v.whole);
    CHECK(s_io.key.hi == 14 && !strcmp(lv_label_get_text(s_hi), "14\xC2\xB0") && job() == WX_JOB_IDLE, "after the range went back: its ring in the end");
}

static void open_late(const wx_obs_t *then)
{
    home();
    s_obs = NULL;
    go(1);
    while (temp_face_loading()) frame();
    s_obs = then;
    settle(0.1);
    CHECK(page_fx_wipe_start() && wx_job_late(&s_job) && job() == WX_JOB_IDLE, "a change waits for the iris");
}

static void test_waiting_scene_keeps_its_values(void)
{
    wx_obs_t cool = temp(14), grey = reading(18, 24);
    grey.cloud = 100;
    open_late(&cool);
    int rest = 0, other = 0;
    while (wx_job_late(&s_job)) {
        rest += at_rest();
        other += strcmp(lv_label_get_text(s_value), "--\xC2\xB0") != 0;
        frame();
    }
    CHECK(rest && !other, "a face without data shows no number until the new one is baked (%d of the frames did, %d at rest)", other, rest);
    settle(2);
    CHECK(!strcmp(lv_label_get_text(s_value), "12\xC2\xB0"), "then the number (%s)", lv_label_get_text(s_value));

    visit_t v = visit(&cool, &(change_t){10, &grey}, 1, "another sky and value");
    CHECK(v.waits && !strcmp(v.waiting, "12\xC2\xB0"), "another sky: the old one keeps its value (%s)", v.waiting);
    CHECK(!strcmp(lv_label_get_text(s_value), "18\xC2\xB0"), "another sky: the new one has the new value");
}

static void test_leaving(void)
{
    wx_obs_t bad = air(62), cool = temp(14);
    open_late(&cool);
    int n = bakes();
    go(-1);
    settle(2);
    CHECK(!s_job.bufs && bakes() == n, "leaving drops the change and frees the memory");
    s_obs = &bad;
    go(1);
    visit_t v = follow(NULL, 0, "the next visit");
    CHECK(v.bakes == 1 && shows_air(), "the next visit opens on the newest data");

    open_late(&bad);
    n = bakes();
    for (int i = 0; i < 20; i++) {
        s_clock += 1.0 / FPS;
        atomic_store(&s_now_us, (long long)(s_clock * 1e6));
        page_fx_pause();
        temp_face_hold(true);
    }
    CHECK(bakes() == n && job() == WX_JOB_IDLE, "an update screen starts no bake");
    temp_face_hold(false);
    settle(4);
    CHECK(bakes() == n + 1 && shows_air(), "after it the change is taken");
}

static void test_turn(void)
{
    wx_obs_t bad = air(62), cool = temp(14);
    home();
    s_obs = &bad;
    go(1);
    while (temp_face_loading()) frame();
    settle(0.1);
    s_obs = &cool;
    frame();
    CHECK(page_fx_wipe_start() && wx_job_late(&s_job), "a change waits");
    temp_face_turn(2);
    frame();
    CHECK(s_face == WXF_RAIN && job() != WX_JOB_IDLE && s_io.in.face == s_face, "a turn does not: the picked face bakes at once");
    settle(4);
    CHECK(s_io.key.face == s_face && s_job.opa == 255 && !wx_job_late(&s_job), "and shows");
}

static void test_scene_end(void)
{
    static wx_feed_t f;
    wx_obs_t bad = air(62), o;
    home();
    wx_feed_put(&f, &bad, true, NULL, 0, s_clock);
    CHECK(!wx_feed_get(&f, true, s_clock, &o), "a scene without weather shows none");
    CHECK(wx_feed_get(&f, false, s_clock, &o), "the scene over, before Ember's view is applied again: the real weather");
    visit_t v = visit(&o, NULL, 0, "back from a scene");
    CHECK(v.bakes == 1 && !v.whole && shows_air(), "back from a scene: the page opens on the real weather");
}

int main(void)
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
    test_new_scene();
    test_ring();
    test_waiting_scene_keeps_its_values();
    test_leaving();
    test_turn();
    test_scene_end();
    if (failures) printf("temp_view: %d FAILURES\n", failures);
    else printf("temp_view: ok\n");
    return failures != 0;
}
