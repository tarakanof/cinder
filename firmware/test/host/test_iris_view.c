#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

#include "bot_behavior.h"
#include "bot_view.h"
#include "esp_log.h"
#include "iris.h"
#include "iris_fx.h"
#include "lvgl.h"
#include "display/lv_display_private.h"
#include "page_canvas.h"
#include "page_fx.h"
#include "span_stats.h"
#include "two_core.h"
#include "wire.h"

#define W IRIS_W
#define H IRIS_H
#define FRAMES 64
enum { BOT, WEATHER, POMO, PAGES_HERE };

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint16_t s_fb[W * H], s_was[W * H], s_inc[W * H], s_canvas[W * H];
static uint8_t s_pool[PAGE_CANVAS_BYTES];
static int s_sends, s_px, s_odd;
static lv_display_t *s_disp;
static lv_obj_t *s_bot_page, *s_canvas_obj;
static pages_nav_t s_nav = {.order = {BOT, WEATHER, POMO}, .n = PAGES_HERE};
static const char *s_shots;

bool bot_face_named(void) { return false; }

void esp_log_host(esp_log_level_t level, const char *tag, const char *fmt, ...) { (void)level, (void)tag, (void)fmt; }
static int s_sweeps;
void timing_add(int span, int64_t us) {
    (void)us;
    if (span == SPAN_SWEEP) s_sweeps++;
}

int64_t esp_timer_get_time(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (int64_t)tv.tv_sec * 1000000 + tv.tv_usec;
}

static uint32_t tick_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static struct {
    pthread_mutex_t m;
    pthread_cond_t c;
    lv_area_t a;
    const uint16_t *px;
    uint32_t sum;
    lv_display_t as;
} s_wire = {.m = PTHREAD_MUTEX_INITIALIZER, .c = PTHREAD_COND_INITIALIZER};

static int s_wire_us = 60, s_swapped;
static bool s_hasty;
static atomic_int s_changed;

static uint32_t sum_of(const uint16_t *px, uint32_t n)
{
    uint32_t sum = n;
    while (n--) sum = sum * 31 + *px++;
    return sum;
}

static void flush_cb(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    int w = lv_area_get_width(a), stride = (int)d->buf_act->header.stride / 2;
    CHECK(stride == w, "the draw buffer's stride is the area's: the adapter packs rows by it (%d, %d)", stride, w);
    s_sends++;
    s_px += (int)lv_area_get_size(a);
    s_swapped += d->color_format == LV_COLOR_FORMAT_RGB565_SWAPPED;
    s_odd += a->x1 & 1 || a->y1 & 1 || !(a->x2 & 1) || !(a->y2 & 1);
    pthread_mutex_lock(&s_wire.m);
    CHECK(!s_wire.px, "a transfer starts while the last one is still on the wire");
    s_wire.a = *a;
    s_wire.as.color_format = d->color_format;
    s_wire.sum = sum_of((const uint16_t *)px, lv_area_get_size(a));
    s_wire.px = (const uint16_t *)px;
    pthread_cond_broadcast(&s_wire.c);
    pthread_mutex_unlock(&s_wire.m);
}

/* Reads the buffer some time after it was handed over, as the panel's DMA does. */
static void *wire_run(void *arg)
{
    pthread_mutex_lock(&s_wire.m);
    for (;;) {
        while (!s_wire.px) pthread_cond_wait(&s_wire.c, &s_wire.m);
        pthread_mutex_unlock(&s_wire.m);
        if (s_wire_us) usleep((useconds_t)s_wire_us);
        s_changed += sum_of(s_wire.px, lv_area_get_size(&s_wire.a)) != s_wire.sum;
        int w = lv_area_get_width(&s_wire.a);
        for (int y = s_wire.a.y1; y <= s_wire.a.y2; y++) wire_row(&s_wire.as, &s_fb[y * W + s_wire.a.x1], s_wire.px + (y - s_wire.a.y1) * w, w);
        pthread_mutex_lock(&s_wire.m);
        s_wire.px = NULL;
        lv_display_flush_ready(arg);
        pthread_cond_broadcast(&s_wire.c);
    }
    return NULL;
}

static void refresh_wait(void)
{
    pthread_mutex_lock(&s_wire.m);
    while (s_wire.px) pthread_cond_wait(&s_wire.c, &s_wire.m);
    pthread_mutex_unlock(&s_wire.m);
}

/* Whoever saw the flushing flag clear may write to the buffer. The sanitizer knows locks, not that flag: a transfer that is not over still races. */
static void waited_cb(lv_event_t *e)
{
    (void)e;
    pthread_mutex_lock(&s_wire.m);
    pthread_mutex_unlock(&s_wire.m);
}

/* LVGL draws into buf_act at once in its next refresh, whatever is still on the wire. */
static void refresh(void)
{
    lv_refr_now(s_disp);
    const uint8_t *next = s_disp->buf_act->data;
    pthread_mutex_lock(&s_wire.m);
    const uint8_t *sent = (const uint8_t *)s_wire.px;
    CHECK(!s_disp->buf_2 || !sent || sent < next || sent >= next + s_disp->buf_act->data_size, "LVGL's next buffer is still on the wire");
    pthread_mutex_unlock(&s_wire.m);
    CHECK(s_disp->color_format == LV_COLOR_FORMAT_RGB565, "LVGL has its own byte order back");
    if (!s_hasty) refresh_wait();
}

static void round_cb(lv_event_t *e)
{
    lv_area_t *a = lv_event_get_param(e);
    a->x1 &= ~1, a->y1 &= ~1, a->x2 |= 1, a->y2 |= 1;
}

static void paint(int page)
{
    uint16_t *px = page_canvas_take(page == WEATHER ? PAGE_CANVAS_WEATHER : PAGE_CANVAS_POMO);
    CHECK(px, "page %d has the shared canvas", page);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            int r = (int)hypot(x - 236, y - 233);
            px[y * W + x] = page == WEATHER ? (uint16_t)((y / 15) << 11 | (x / 8 & 63) << 5 | 9) : r > 200 && r < 216 ? 0xFB8A : (x / 6 + y / 6) & 1 ? 0x2104 : 0xFFFF;
        }
    lv_canvas_set_buffer(s_canvas_obj, px, W, H, LV_COLOR_FORMAT_RGB565);
    lv_obj_remove_flag(s_canvas_obj, LV_OBJ_FLAG_HIDDEN);
    lv_obj_invalidate(s_canvas_obj);
}

static void show(int page)
{
    lv_obj_add_flag(s_canvas_obj, LV_OBJ_FLAG_HIDDEN);
    if (page_canvas_owner() != PAGE_CANVAS_FREE) {
        memset(s_pool, 0x5A, sizeof s_pool);
        page_canvas_give(page_canvas_owner());
    }
    if (page == BOT) lv_obj_remove_flag(s_bot_page, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_bot_page, LV_OBJ_FLAG_HIDDEN);
    s_nav.page = page;
    if (page != BOT) paint(page);
}

bool pages_step(pages_nav_t *nav, int steps)
{
    nav->pos = (nav->pos + steps + nav->n) % nav->n;
    show(nav->order[nav->pos]);
    return true;
}

bool pages_goto(pages_nav_t *nav, int pos)
{
    nav->pos = pos;
    show(nav->order[pos]);
    return true;
}

static void clip_cb(lv_event_t *e)
{
    (void)e;
    CHECK(page_fx_clip_areas(NULL, NULL, 0, 0) == 0, "the strip clip stays out of an iris");
}

static bool s_drawn, s_asleep, s_done;
static double s_lap_at;

static void bot_frame(double t, double lid)
{
    bot_pose_t live = {.mood = BOT_WORKING, .face = BOT_WORKING, .eyes = BOT_EYES_DASH, .gaze_x = -0.3, .gaze_y = 0.2, .scale_x = 1, .scale_y = 1}, p;
    if (s_asleep) {
        live.mood = live.face = BOT_SLEEPY;
        live.asleep = true;
        live.lid_l = live.lid_r = 1;
    }
    if (s_done) {
        live.mood = live.face = BOT_DONE;
        live.eyes = BOT_EYES_HAPPY;
        live.gaze_x = 0.5, live.gaze_y = 0.5;
        live.badge = 1;
        live.lap = true;
        live.lap_at = s_lap_at;
    }
    p = live;
    bot_arrive_lids(&p, &live, lid);
    int32_t y1 = 0, y2 = H - 1;
    if (!page_fx_clip_rows(&y1, &y2)) y1 = 0, y2 = -1;
    int open;
    uint16_t *frame = iris_fx_frame(&open);
    bot_view_direct(frame, open, iris_fx_painted, iris_fx_later);
    bot_view_sweep(page_fx_wipe_start() ? NULL : iris_fx_sweep, &(lv_area_t){0, 0, -1, -1});
    bot_view_rim_feed(p.mood, p.asleep, true);
    bot_view_rim_pose(&p, t);
    if (!s_drawn && page_fx_wipe_start()) s_drawn = bot_view_update_rows(&p, t, y1, y2);
    else bot_view_update(&p, t);
    if (lid > 0 && page_fx_wipe_start()) {
        bot_pose_t next = p;
        bot_arrive_lids(&next, &live, page_fx_lid(t + 1.0 / 60));
        bot_view_prepare(&next);
    }
    bot_view_tick(t, false);
}

typedef struct {
    double t, lid;
    int radius, page;
    uint16_t px[W * H];
} frame_t;
static frame_t s_frame[FRAMES];
static int s_frames;
static int s_max_px, s_max_sends, s_sum_px;

static void step(double t, bool loading)
{
    page_fx_frame(t, loading);
    if (s_nav.page == BOT) bot_frame(t, page_fx_lid(t));
    s_sends = s_px = 0;
    refresh();
}

static void keep(double t, double since)
{
    frame_t *f = &s_frame[s_frames++];
    f->t = t;
    f->lid = since < 0 ? 0 : iris_lid(since);
    f->radius = iris_radius(since);
    f->page = s_nav.page;
    memcpy(f->px, s_fb, sizeof s_fb);
    if (s_px > s_max_px) s_max_px = s_px;
    if (s_sends > s_max_sends) s_max_sends = s_sends;
    s_sum_px += s_px;
}

static bool in_glass(int i) { return hypot(i % W + 0.5 - 236, i / W + 0.5 - 233) < 233; }

static int glass_diff(const uint16_t *a, const uint16_t *b)
{
    int n = 0;
    for (int i = 0; i < W * H; i++) n += in_glass(i) && a[i] != b[i];
    return n;
}

static void whole(void)
{
    lv_obj_invalidate(lv_screen_active());
    refresh();
}

static void compare(const char *what)
{
    int bad = 0, seam = 0, worst = -1;
    for (int k = 0; k < s_frames; k++) {
        const frame_t *f = &s_frame[k];
        if (f->page == BOT) bot_frame(f->t, f->lid);
        whole();
        int off = 0;
        for (int i = 0; i < W * H; i++) {
            if (!in_glass(i)) continue;
            double w = (f->radius - hypot(i % W + 0.5 - 236, i / W + 0.5 - 233)) / IRIS_BAND;
            w = f->radius >= IRIS_END ? 1 : w < 0 ? 0 : w > 1 ? 1 : w;
            uint16_t a = s_fb[i], b = s_was[i], c = f->px[i];
            seam += (w <= 0 && c != b) || (w >= 1 && c != a);
            off += fabs((a >> 11) * w + (b >> 11) * (1 - w) - (c >> 11)) > 1.25 ||
                   fabs((a >> 5 & 63) * w + (b >> 5 & 63) * (1 - w) - (c >> 5 & 63)) > 2 ||
                   fabs((a & 31) * w + (b & 31) * (1 - w) - (c & 31)) > 1.25;
        }
        if (off && worst < 0) worst = k;
        bad += off;
    }
    CHECK(!bad && !seam, "%s: %d px off the reference mix (first in frame %d), %d outside the feather", what, bad, worst, seam);
}

static void settle(double t)
{
    for (int i = 0; i < 40; i++) {
        if (s_nav.page == BOT) bot_frame(t, 0);
        refresh();
        if (s_nav.page != BOT) break;
        usleep(3000);
    }
    page_fx_frame(t, false);
    refresh();
    whole();
}

static void go(int dir, double t)
{
    memcpy(s_was, s_fb, sizeof s_fb);
    int sends = s_sends;
    s_drawn = false;
    s_frames = s_max_px = s_max_sends = s_sum_px = 0;
    page_go(&s_nav, dir, t);
    refresh_wait();
    CHECK(s_sends == sends && !memcmp(s_was, s_fb, sizeof s_fb), "keeping the old page sends nothing");
}

static void finish(const char *what)
{
    memcpy(s_inc, s_fb, sizeof s_fb);
    whole();
    CHECK(!glass_diff(s_inc, s_fb), "%s: the finished page is a full redraw's (%d px differ)", what, glass_diff(s_inc, s_fb));
}

static double s_t = 100;

static double start_on(int page)
{
    double t0 = s_t += 10;
    s_nav.pos = page;
    show(page);
    settle(t0 - 5);
    settle(t0);
    CHECK(!page_fx_wipe_start(), "a settled page");
    return t0;
}

static void run(int from, int dir, int fps, const char *what)
{
    double t0 = start_on(from);
    go(dir, t0);
    int n = 0;
    for (int i = 0; !i || page_fx_wipe_start(); i++, n++) {
        double t = t0 + (double)i / fps;
        step(t, false);
        keep(t, t - t0);
    }
    printf("%s at %d fps: %d frames, %d px in the largest refresh, %d transfers at most, %d px in all\n", what, fps, n, s_max_px, s_max_sends,
           s_sum_px);
    CHECK(n >= 0.39 * fps && n <= 0.42 * fps + 2, "%s at %d fps: %d frames", what, fps, n);
    CHECK(s_max_px < 140000 && s_max_sends <= 24, "%s at %d fps: the work is bounded", what, fps);
    finish(what);
    compare(what);
}

/* Frames that start while the last stripe of the one before is still on the wire. */
static void test_hasty(int from, int dir)
{
    double t0 = start_on(from);
    go(dir, t0);
    s_hasty = true;
    for (int i = 0; !i || page_fx_wipe_start(); i++) step(t0 + i / 60.0, false);
    s_hasty = false;
    refresh_wait();
    finish("frames without a pause");
}

static void shots(const char *name)
{
    if (!s_shots) return;
    for (int k = 0; k < s_frames; k++) {
        char path[600];
        snprintf(path, sizeof path, "%s/%s-%02d.ppm", s_shots, name, k);
        FILE *f = fopen(path, "wb");
        if (!f) return;
        fprintf(f, "P6\n%d %d\n255\n", W, H);
        for (int i = 0; i < W * H; i++) {
            uint16_t c = in_glass(i) ? s_frame[k].px[i] : 0;
            uint8_t rgb[3] = {(uint8_t)((c >> 11) * 255 / 31), (uint8_t)((c >> 5 & 63) * 255 / 63), (uint8_t)((c & 31) * 255 / 31)};
            fwrite(rgb, 1, 3, f);
        }
        fclose(f);
    }
}

static void test_reversal(int from, int first, double turn)
{
    double t0 = start_on(from);
    go(first, t0);
    for (int i = 0; i / 60.0 < turn; i++) step(t0 + i / 60.0, false);
    double t1 = t0 + turn;
    go(-first, t1);
    for (int i = 0; !i || page_fx_wipe_start(); i++) {
        step(t1 + i / 60.0, false);
        keep(t1 + i / 60.0, i / 60.0);
    }
    finish("reversal");
    compare("reversal");
}

static void test_waiting(int from)
{
    double t0 = start_on(from);
    go(1, t0);
    int sent = 0;
    for (int i = 0; i < 18; i++) {
        step(t0 + i / 60.0, true);
        sent += s_sends;
    }
    CHECK(!sent && !memcmp(s_was, s_fb, sizeof s_fb), "a loading page leaves the panel alone (%d transfers)", sent);
    double held = 18 / 60.0;
    for (int i = 18; page_fx_wipe_start(); i++) {
        step(t0 + i / 60.0, false);
        keep(t0 + i / 60.0, i / 60.0 - held);
    }
    CHECK(s_frames >= 24, "the wait takes nothing from the reveal: %d frames", s_frames);
    finish("after a wait");
    compare("after a wait");
}

static void test_pending(void)
{
    double t0 = start_on(BOT);
    lv_obj_t *late = lv_obj_create(lv_layer_top());
    lv_obj_set_size(late, 80, 40);
    lv_obj_set_pos(late, 196, 300);
    memcpy(s_inc, s_fb, sizeof s_fb);
    page_go(&s_nav, 1, t0);
    refresh_wait();
    CHECK(memcmp(s_inc, s_fb, sizeof s_fb), "an update still due shows before the old page is kept");
    memcpy(s_was, s_fb, sizeof s_fb);
    lv_obj_delete(late);
    s_frames = 0;
    for (int i = 0; !i || page_fx_wipe_start(); i++) {
        step(t0 + i / 60.0, false);
        keep(t0 + i / 60.0, i / 60.0);
    }
    finish("after a due update");
    compare("after a due update");
}

static void test_late(void)
{
    static const double AT[] = {0, 0.05, 0.24, 0.39, 0.7};
    double t0 = start_on(WEATHER);
    go(-1, t0);
    for (int i = 0; i < 5; i++) {
        step(t0 + AT[i], false);
        keep(t0 + AT[i], AT[i]);
    }
    CHECK(!page_fx_wipe_start(), "late frames keep the clock");
    finish("late frames");
    compare("late frames");
}

static void test_cancel(void)
{
    double t0 = start_on(BOT);
    go(1, t0);
    for (int i = 0; i < 12; i++) step(t0 + i / 60.0, false);
    page_fx_pause();
    refresh();
    memcpy(s_inc, s_fb, sizeof s_fb);
    whole();
    CHECK(!memcmp(s_inc, s_fb, sizeof s_fb), "the OTA face's first refresh is whole and unmixed");
    page_fx_frame(t0 + 1, false);
    s_sends = 0;
    refresh();
    CHECK(!s_sends && !page_fx_lid(t0 + 0.2), "nothing of the reveal is left");
}

static void test_sweep(void)
{
    double t = start_on(BOT) + 2;
    for (int k = 0; k < 4; k++) {
        int before = s_sweeps;
        s_done = !(k & 1);
        s_lap_at = t + 100;
        for (int i = 0; i < 400 && s_sweeps < before + 1; i++, usleep(1000)) step(t += 1 / 60.0, false);
        CHECK(s_sweeps > before, "a new outline is swept");
        for (int i = 0; i < 20; i++) {
            step(t += 1 / 60.0, false);
            memcpy(s_inc, s_fb, sizeof s_fb);
            whole();
            CHECK(!memcmp(s_inc, s_fb, sizeof s_fb), "the panel after a sweep equals a full redraw");
        }
    }
    s_done = false;
}

int main(int argc, char **argv)
{
    s_shots = argc > 1 ? argv[1] : NULL;
    lv_init();
    lv_tick_set_cb(tick_ms);
    static uint16_t buf[2][W * 60];
    s_disp = lv_display_create(W, H);
    lv_display_set_flush_cb(s_disp, flush_cb);
    pthread_t wire;
    CHECK(!pthread_create(&wire, NULL, wire_run, s_disp), "the panel's wire");
    lv_display_add_event_cb(s_disp, round_cb, LV_EVENT_INVALIDATE_AREA, NULL);
    lv_display_add_event_cb(s_disp, waited_cb, LV_EVENT_FLUSH_WAIT_FINISH, NULL);
    iris_fx_init(s_disp);
    lv_display_add_event_cb(s_disp, clip_cb, LV_EVENT_RENDER_START, NULL);
    page_canvas_init(s_pool, sizeof s_pool);
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    s_bot_page = lv_obj_create(scr);
    lv_obj_remove_style_all(s_bot_page);
    lv_obj_set_size(s_bot_page, lv_pct(100), lv_pct(100));
    lv_obj_remove_flag(s_bot_page, LV_OBJ_FLAG_SCROLLABLE);
    bot_view_create(s_bot_page);
    ember_host_info_t host = {.color = -1, .tool = EMBER_TOOL_CLAUDE};
    ember_host_lead_info("", "m4", 1, "cinder", 1, 0, &host);
    bot_view_set_host(&host);
    s_canvas_obj = lv_canvas_create(scr);
    lv_canvas_set_buffer(s_canvas_obj, s_canvas, W, H, LV_COLOR_FORMAT_RGB565);
    page_fx_create();
    show(BOT);
    for (int buffers = 1; buffers <= 2; buffers++) {
        lv_display_set_buffers(s_disp, buf[0], buffers == 2 ? buf[1] : NULL, sizeof buf[0], LV_DISPLAY_RENDER_MODE_PARTIAL);
        run(BOT, 1, 60, "one core, bot to weather");
        run(WEATHER, -1, 45, "one core, weather to bot");
    }
    CHECK(two_core_init(), "the second core helps");
    static const int WIRE_US[] = {0, 400, 2500};
    lv_display_set_buffers(s_disp, buf[0], buf[1], sizeof buf[0], LV_DISPLAY_RENDER_MODE_PARTIAL);
    for (int k = 0; k < 3; k++) {
        s_wire_us = WIRE_US[k];
        run(WEATHER, -1, 45, "weather to bot over another wire");
        test_hasty(BOT, 1);
        test_hasty(WEATHER, -1);
    }
    s_wire_us = 60;
    for (int buffers = 1; buffers <= 2; buffers++) {
        lv_display_set_buffers(s_disp, buf[0], buffers == 2 ? buf[1] : NULL, sizeof buf[0], LV_DISPLAY_RENDER_MODE_PARTIAL);
        printf("%d draw buffer%s\n", buffers, buffers == 2 ? "s" : "");
        static const int FPS[] = {60, 50, 45, 40};
        for (int k = 0; k < (buffers == 2 ? 4 : 1); k++) {
            run(BOT, 1, FPS[k], "bot to weather");
            if (buffers == 2 && !k) shots("leave");
            run(WEATHER, 1, FPS[k], "weather to timer");
            run(POMO, -1, FPS[k], "timer to weather");
            run(WEATHER, -1, FPS[k], "weather to bot");
            if (buffers == 2 && !k) shots("return");
        }
        test_reversal(BOT, 1, 0.2);
        test_reversal(BOT, 1, 0.02);
        test_reversal(WEATHER, -1, 0.25);
        test_reversal(WEATHER, 1, 0.3);
        test_waiting(BOT);
        test_waiting(WEATHER);
        test_late();
        test_pending();
        s_asleep = true;
        start_on(BOT);
        run(WEATHER, -1, 60, "weather to the sleeping bot");
        s_asleep = false;
        s_done = true;
        for (int i = 0; i < 3; i++) {
            start_on(BOT);
            s_lap_at = s_t + 10 - 0.2 * i;
            run(WEATHER, -1, 60, "weather to the done bot's lap");
        }
        s_done = false;
        start_on(BOT);
        test_sweep();
        start_on(BOT);
        test_cancel();
        run(WEATHER, -1, 60, "weather to bot");
        CHECK(s_nav.page == BOT, "back on the bot");
    }
    CHECK(!s_changed, "%d transfers were written to while on the wire", atomic_load(&s_changed));
    CHECK(s_swapped > 1000, "the iris swaps the bytes itself: %d transfers", s_swapped);
    CHECK(!s_odd, "%d transfers off the panel's 2 px grid", s_odd);
    if (failures) return 1;
    printf("iris view: ok\n");
    return 0;
}
