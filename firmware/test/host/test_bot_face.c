#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

#include "bot_face.h"
#include "bot_sol.h"
#include "bot_view.h"
#include "comet.h"
#include "config_store.h"
#include "core/lv_refr_private.h"
#include "display/lv_display_private.h"
#include "esp_log.h"
#include "iris.h"
#include "iris_fx.h"
#include "join_view.h"
#include "lvgl.h"
#include "moment_view.h"
#include "music_view.h"
#include "page_fx.h"
#include "span_stats.h"
#include "two_core.h"
#include "wire.h"
#include "wx_shift.h"

#ifdef OUTLINE_STALE
#define bot_view_direct(frame, radius, painted, later) bot_view_direct(frame, radius, painted)
#endif

#define W IRIS_W
#define H IRIS_H
#define LIMIT 4096

static int failures, s_builds, s_rebuilds;
static char s_built[2 * BOT_MSG_MAX + 2];
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint16_t s_fb[W * H], s_inc[W * H], s_keep[W * H];
static lv_display_t *s_disp;
static lv_obj_t *s_page, *s_other;
static bot_t s_bot;
static ember_host_info_t s_host = {.color = -1};
static bool s_offline, s_drawn, s_bot_shown = true, s_lids;
static int s_wants, s_want = -1, s_live, s_fail_from = -1, s_sends, s_px, s_steps;
static pthread_mutex_t s_heap = PTHREAD_MUTEX_INITIALIZER;
static pages_nav_t s_nav = {.order = {0, 1}, .n = 2};
static double s_t = 100, s_turn;
static bool s_no_refresh;

static int s_new_px, s_lv_px, s_lv_areas, s_asked_areas;
static wx_shift_t s_drift;
static int s_drifts;
static char s_warned[200];
static int s_ahead, s_face_px, s_face_draws, s_painted;
static bool s_painted_ever;
static int s_labels, s_outlines, s_sweeps, s_lates, s_late_jobs, s_early;
static double s_label_ms, s_ahead_ms;
static bool s_lettered;

#define LABEL_COPY 0.25
static double label_ms(void) { return bot_face_styled() ? 16.3 : 21.8; }
static void step(double t);
static int s_passes = -1;
static bool s_rim_ready;
static pthread_mutex_t s_gate_m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_gate_c = PTHREAD_COND_INITIALIZER;

static void outline_done(void)
{
    pthread_mutex_lock(&s_gate_m);
    int nth = ++s_outlines;
    pthread_cond_broadcast(&s_gate_c);
    while (s_passes >= 0 && nth > s_passes) pthread_cond_wait(&s_gate_c, &s_gate_m);
    pthread_mutex_unlock(&s_gate_m);
}

static void outlines_hold(bool on)
{
    pthread_mutex_lock(&s_gate_m);
    s_outlines = 0;
    s_passes = on ? 0 : -1;
    pthread_cond_broadcast(&s_gate_c);
    pthread_mutex_unlock(&s_gate_m);
}

static void outline_wait(void)
{
    step(s_t);
    for (int i = 0; i < 5000 && !s_rim_ready; i++) {
        usleep(200);
        step(s_t);
    }
    CHECK(s_rim_ready, "the outline is ready");
}

static bool outline_begun(int most_ms)
{
    bool begun = false;
    for (int i = 0; !begun && i <= most_ms * 10; i++) {
        if (i) usleep(100);
        pthread_mutex_lock(&s_gate_m);
        begun = s_outlines > s_passes;
        pthread_mutex_unlock(&s_gate_m);
    }
    return begun;
}

static void outline_pass(void)
{
    if (!outline_begun(s_passes >= 3 && page_fx_wipe_start() ? 2 : 2000)) return;
    pthread_mutex_lock(&s_gate_m);
    s_passes++;
    pthread_cond_broadcast(&s_gate_c);
    pthread_mutex_unlock(&s_gate_m);
    usleep(1500);
}

void esp_log_host(esp_log_level_t level, const char *tag, const char *fmt, ...)
{
    if (level != ESP_LOG_WARN || strcmp(tag, "face")) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s_warned, sizeof s_warned, fmt, ap);
    va_end(ap);
}
void timing_add(int span, int64_t us)
{
    if (span == SPAN_FACE_STEP) s_steps++;
    if (span == SPAN_FACE_PX) s_face_px = (int)us;
    if (span == SPAN_FACE_DRAW) s_face_draws++;
    if (span == SPAN_FACE_LATE) s_lates++, s_late_jobs++;
    if (span == SPAN_IRIS_NEW_PX) s_new_px = (int)us;
    if (span == SPAN_LABEL_AHEAD) s_ahead_ms += label_ms() * (1 - LABEL_COPY), s_lettered = true;
    if (span == SPAN_HOST_LABEL) s_labels++, s_label_ms += s_lettered ? label_ms() * LABEL_COPY : label_ms(), s_lettered = false;
    if (span == SPAN_RIM) outline_done();
    if (span == SPAN_SWEEP) s_sweeps++;
}
void config_store_want_bot_style(int style) { s_wants++, s_want = style; }

static size_t s_asked;

int host_heap_fail(size_t n)
{
    s_asked += n;
    return s_fail_from >= 0 && (int)n >= s_fail_from;
}
static void count(int d)
{
    pthread_mutex_lock(&s_heap);
    s_live += d;
    pthread_mutex_unlock(&s_heap);
}
void *host_heap_alloced(void *p)
{
    count(p != NULL);
    return p;
}
void host_heap_freed(void *p) { count(-(p != NULL)); }

int64_t esp_timer_get_time(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (int64_t)tv.tv_sec * 1000000 + tv.tv_usec;
}

static uint32_t tick_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static void flush_cb(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    int w = lv_area_get_width(a);
    s_sends++;
    s_px += (int)lv_area_get_size(a);
    for (int y = a->y1; y <= a->y2; y++) wire_row(d, &s_fb[y * W + a->x1], (uint16_t *)px + (y - a->y1) * w, w);
    lv_display_flush_ready(d);
}

/* Registered after iris_fx's: what the refresh really draws. The bands of a reveal and its 2 x 2 px corner are no areas of their own. */
static void areas_cb(lv_event_t *e)
{
    (void)e;
    for (uint32_t i = 0; i < s_disp->inv_p; i++) {
        const lv_area_t *a = &s_disp->inv_areas[i];
        int px = (int)lv_area_get_size(a);
        if (s_disp->inv_area_joined[i] || px <= 4) continue;
        s_lv_px += px;
        s_lv_areas += lv_area_get_width(a) < W;
    }
}

/* Before LVGL joins them: past LV_INV_BUF_SIZE it redraws the screen. */
static void asked_cb(lv_event_t *e)
{
    (void)e;
    s_asked_areas = (int)s_disp->inv_p;
}

static void round_cb(lv_event_t *e)
{
    lv_area_t *a = lv_event_get_param(e);
    a->x1 &= ~1, a->y1 &= ~1, a->x2 |= 1, a->y2 |= 1;
}

static void show_page(int page)
{
    s_nav.page = page;
    if (page) bot_face_leave();
    if (!page && lv_obj_has_flag(s_page, LV_OBJ_FLAG_HIDDEN)) lv_obj_remove_flag(s_page, LV_OBJ_FLAG_HIDDEN);
    if (page) lv_obj_add_flag(s_page, LV_OBJ_FLAG_HIDDEN);
    if (page) lv_obj_remove_flag(s_other, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_other, LV_OBJ_FLAG_HIDDEN);
    s_bot_shown = !page;
    s_drawn = false;
}

bool pages_step(pages_nav_t *nav, int steps)
{
    nav->pos = (nav->pos + steps + nav->n) % nav->n;
    show_page(nav->order[nav->pos]);
    return true;
}

bool pages_goto(pages_nav_t *nav, int pos)
{
    nav->pos = pos;
    show_page(nav->order[pos]);
    return true;
}

static int s_ring_px, s_box_px, s_inner_px;

static void painted_cb(const lv_area_t *a)
{
    s_box_px += (int)lv_area_get_size(a);
    for (int y = a->y1; y <= a->y2; y++)
        for (int x = a->x1; x <= a->x2; x++) {
            int dx = x - W / 2, dy = y - H / 2, r = dx * dx + dy * dy;
            s_ring_px += r > 185 * 185 && r < 212 * 212;
            s_inner_px += r <= 185 * 185;
        }
    page_fx_painted(a);
}

static bool s_paced;
static double s_eyes_drawn;
static bool s_eyes_ahead;

static void paced_eyes(const bot_pose_t *fresh, double t, double dt, bool revealing)
{
    static bot_pose_t last;
    static double lids_at;
    bot_pose_t shown = *fresh;
    const bot_pose_t *p = &shown;
    if (page_fx_wipe_start() == t) lids_at = 0;
    bool caught_up = s_lids && page_fx_lid(t) <= 0;
    bool still = revealing && !caught_up && p->face == last.face && p->mood == last.mood && p->eyes == last.eyes && p->asleep == last.asleep && p->lap == last.lap &&
                 !p->hide && !last.hide && !p->hop_dy && !last.hop_dy;
    if (still) shown = last;
    if (s_lids) bot_arrive_lids(&shown, fresh, page_fx_lid(t) > 0 ? page_fx_lid(fabs(t - lids_at) < 0.006 ? lids_at : t) : 0);
    bool pose = !s_drawn || !bot_pose_same(p, &last, bot_view_radius_px());
    if (pose) {
        int32_t y1 = 0, y2 = H - 1;
        if (!page_fx_clip_rows(&y1, &y2)) y1 = 0, y2 = -1;
        if (!s_drawn && page_fx_wipe_start()) s_drawn = bot_view_update_rows(p, t, y1, y2);
        else bot_view_update(p, t), s_drawn = true;
        last = *p;
        s_eyes_drawn = t;
        s_eyes_ahead = still;
    }
    if (s_lids && still && s_drawn && page_fx_wipe_start()) {
        bot_pose_t next = shown;
        lids_at = t + fmin(dt, 0.03);
        bot_arrive_lids(&next, fresh, page_fx_lid(lids_at));
        if (!bot_pose_same(&next, p, bot_view_radius_px())) bot_view_prepare(&next);
    }
}

static void classic_frame(const bot_pose_t *p, double t)
{
    static bot_mood_t was;
    static double last;
    int open;
    double dt = t - last;
    last = t;
    bool revealing = (page_fx_wipe_start() && page_fx_wipe_start() != t) || page_fx_finishing(t);
    if (!revealing || p->mood != BOT_WORKING || was != BOT_WORKING) bot_view_set_host(&s_host);
    was = p->mood;
    bot_view_set_offline(s_offline);
    bot_view_direct(iris_fx_frame(&open), open, painted_cb, iris_fx_later);
    lv_area_t dots;
    bool bare = !page_fx_wipe_start() && page_fx_clear(&dots);
    bot_view_sweep(bare ? iris_fx_sweep : NULL, &dots);
    bot_view_chase(moment_view_busy(), false);
    if (s_paced) paced_eyes(p, t, dt, revealing);
    else bot_view_update(p, t);
    bot_view_tick(t, s_paced && page_fx_wipe_start());
}

static void drift(double dt)
{
    if (!wx_shift_tick(&s_drift, &WX_SHIFT_ORBIT, page_fx_drift_dt(dt))) return;
    int dx, dy;
    wx_shift_xy(&s_drift, &WX_SHIFT_ORBIT, &dx, &dy);
    lv_obj_set_style_translate_x(s_page, dx, 0);
    lv_obj_set_style_translate_y(s_page, dy, 0);
    s_drifts++;
}

static void step(double t)
{
    page_fx_frame(t, false);
    static double last;
    if (s_bot_shown) drift(t - last);
    last = t;
    if (s_bot_shown && page_fx_wipe_start() == t) s_lids = page_fx_lid(t) > 0 && bot_arrive(&s_bot, t, t + IRIS_S);
    else if (!page_fx_wipe_start() && !page_fx_finishing(t)) s_lids = false;
    bool styled = bot_face_styled();
    s_rim_ready = bot_view_rim_feed(s_bot.mood, s_bot.asleep, s_bot_shown && !styled);
    bot_rim_ready(&s_bot, s_rim_ready || styled);
    bot_pose_t p = bot_pose(&s_bot, t);
    bot_view_rim_pose(&p, t);
    if (s_bot_shown && styled) {
        bot_face_in_t in = {.iris_at = page_fx_iris_at(), .t = t, .pose = &p, .lid = s_lids ? page_fx_lid(t) : 0, .revealing = page_fx_wipe_start() || page_fx_finishing(t), .turn = s_turn,
                            .gaze = s_bot.acting || s_bot.gaze_hold > t, .act_eyes = s_bot.acting ? s_bot.act_eyes : -1, .offline = s_offline,
                            .age = "5 min ago", .host = &s_host, .show_host = true, .music = music_view_busy()};
        s_face_px = s_face_draws = 0;
        bot_face_frame(&in);
        s_painted = s_face_draws ? s_face_px : 0;
        s_early = s_face_draws;
        s_painted_ever |= s_painted > 0;
    } else if (s_bot_shown) {
        s_ring_px = s_box_px = s_inner_px = s_face_px = 0;
        classic_frame(&p, t);
        s_painted = s_ring_px;
        s_painted_ever |= s_painted > 0;
    }
    if (s_bot_shown) {
        music_view_poll(t);
        music_view_frame(t);
        moment_view_poll(t);
        moment_view_frame(t);
    }
    bot_face_tick(t, false);
    s_sends = s_px = s_new_px = s_lv_px = s_lv_areas = 0;
    int jobs = s_late_jobs;
    if (!s_no_refresh) lv_refr_now(s_disp);
    if (s_bot_shown && styled && s_late_jobs > jobs) s_painted = s_face_px, s_painted_ever = true;
}

static int whole_diff(int *at)
{
    memcpy(s_inc, s_fb, sizeof s_fb);
    int px = s_px, sends = s_sends;
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(s_disp);
    s_px = px, s_sends = sends;
    int n = 0;
    *at = -1;
    for (int i = 0; i < W * H; i++)
        if (s_inc[i] != s_fb[i] && !n++) *at = i;
    return n;
}

static void same(const char *what, double t)
{
    int at, n = whole_diff(&at);
    CHECK(!n, "%s, %s at %.3f: %d px differ from a full redraw, first %d,%d", bot_style_name(bot_face_style()), what, t, n, at % W, at / W);
}

static void to_style(bot_style_t s)
{
    while (bot_face_style() != s) bot_face_swipe(1, s_t);
    bot_face_leave();
}

static lv_obj_t *line(int i) { return lv_obj_get_child(lv_obj_get_child(s_page, 1), 1 + i); }

static bool line_shown(int i) { return !lv_obj_has_flag(line(i), LV_OBJ_FLAG_HIDDEN); }

static void save(const char *dir, const char *name)
{
    if (!dir) return;
    char path[600];
    snprintf(path, sizeof path, "%s/%s-%s.ppm", dir, bot_style_name(bot_face_style()), name);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    for (int i = 0; i < W * H; i++) {
        uint16_t c = hypot(i % W + 0.5 - 236, i / W + 0.5 - 233) < 233 ? s_fb[i] : 0;
        uint8_t rgb[3] = {(uint8_t)((c >> 11) * 255 / 31), (uint8_t)((c >> 5 & 63) * 255 / 63), (uint8_t)((c & 31) * 255 / 31)};
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
}

static void settle(double t)
{
    for (int i = 0; i < 60; i++) {
        step(t);
        usleep(2000);
    }
}

static int by_int(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }

typedef struct {
    int px[4000], sends, n, drawn;
} load_t;

static void load_add(load_t *l)
{
    if (l->n < 4000) l->px[l->n++] = s_px;
    l->sends += s_sends;
    l->drawn += s_px > 0;
}

static void load_print(const char *what, double fps, load_t *l)
{
    long sum = 0;
    qsort(l->px, (size_t)l->n, sizeof l->px[0], by_int);
    for (int i = 0; i < l->n; i++) sum += l->px[i];
    printf("load %-8s %-8s %2.0f fps: %3d%% of frames draw, %6ld px mean, %6d p95, %6d max, %.1f transfers\n", bot_style_name(bot_face_style()), what,
           fps, 100 * l->drawn / l->n, sum / l->n, l->px[l->n * 95 / 100], l->px[l->n - 1], (double)l->sends / l->n);
    memset(l, 0, sizeof *l);
}

static const struct { bot_mood_t mood; const char *name; } MOODS[] = {{BOT_IDLE, "idle"}, {BOT_WORKING, "working"}, {BOT_WAITING, "waiting"},
                                                                       {BOT_DONE, "done"}, {BOT_ERROR, "error"}, {BOT_SLEEPY, "sleepy"}};

static void test_moods(double fps, const char *dir)
{
    static load_t l;
    for (int k = 0; k < 6; k++) {
        if (MOODS[k].mood == BOT_SLEEPY) bot_sleep(&s_bot, s_t);
        else bot_set_mood(&s_bot, MOODS[k].mood, s_t);
        double from = s_t;
        for (int i = 0; s_t < from + 3; i++) {
            s_t = from + i / fps;
            if (i == (int)(1.5 * fps)) {
                bot_push(&s_bot, s_t);
                bot_face_push(s_t);
            }
            if (i == (int)(2 * fps)) {
                s_turn += 0.5;
                bot_look(&s_bot, 0.8, 0.3, s_t);
            }
            step(s_t);
            if (s_t > from + 1 && s_t < from + 1.5) load_add(&l);
            if (bot_face_styled()) same(MOODS[k].name, s_t);
            if (i == (int)fps && fps == 60) save(dir, MOODS[k].name);
        }
        load_print(MOODS[k].name, fps, &l);
        if (MOODS[k].mood == BOT_SLEEPY) bot_wake(&s_bot, s_t);
    }
    CHECK(!bot_face_styled() || !line_shown(0), "a resting face has no text");
}

static void run_for(double s, const char *what)
{
    double from = s_t;
    for (int i = 1; i <= (int)(s * 60); i++) {
        s_t = from + i / 60.0;
        step(s_t);
        same(what, s_t);
    }
}

static void test_offline(const char *dir)
{
    bot_set_mood(&s_bot, BOT_IDLE, s_t);
    run_for(1, "online");
    s_offline = true;
    run_for(1, "offline");
    CHECK(line_shown(0) && !strcmp(lv_label_get_text(line(0)), "Offline") && !strcmp(lv_label_get_text(line(1)), "5 min ago"), "offline in words");
    save(dir, "offline");
    join_view_show(JOIN_NOT_PAIRED, "123456");
    run_for(0.1, "join label");
    join_view_show(JOIN_NONE, "");
    s_offline = false;
    run_for(1, "online again");
    CHECK(!line_shown(0), "the text goes with the link's return");
}

static void test_drift(void)
{
    static const int OFF[][2] = {{2, 0}, {4, 4}, {-4, 2}, {-4, -4}, {4, -4}, {0, 0}};
    bot_set_mood(&s_bot, BOT_WORKING, s_t);
    run_for(0.5, "before the drift");
    for (int k = 0; k < 6; k++) {
        lv_obj_set_style_translate_x(s_page, OFF[k][0], 0);
        lv_obj_set_style_translate_y(s_page, OFF[k][1], 0);
        run_for(0.15, "drift");
    }
}

static bool moment_begins(const wxm_moment_t *m)
{
    double at = s_t + (m->quiet ? 0 : WXM_PRE_S);
    for (int i = 0; i < 3000; i++) {
        if (!i || s_t < at) s_t += 1 / 60.0;
        step(s_t);
        if (moment_view_poll(s_t) >= 0) return true;
        usleep(1000);
    }
    return false;
}

static void play(const wxm_moment_t *m, const char *name, const char *top, const char *sub, const char *dir)
{
    CHECK(moment_view_start(m, s_t), "%s starts", name);
    CHECK(moment_begins(m), "%s plays", name);
    bool shown = false;
    for (int i = 0; moment_view_busy() && i < 400; i++) {
        s_t += 1 / 60.0;
        step(s_t);
        same(name, s_t);
        shown |= line_shown(0) && !strcmp(lv_label_get_text(line(0)), top) && !strcmp(lv_label_get_text(line(1)), sub);
        if (i == 120) save(dir, name);
    }
    CHECK(shown, "%s reads \"%s\" / \"%s\", last \"%s\" / \"%s\"", name, top, sub, lv_label_get_text(line(0)), lv_label_get_text(line(1)));
    CHECK(!moment_view_busy(), "%s ends", name);
}

static void test_moments(const char *dir)
{
    wxm_moment_t m;
    bot_set_mood(&s_bot, BOT_IDLE, s_t);
    run_for(1.5, "idle");
    CHECK(wxm_print_moment(WXM_PRINT_ATTENTION, false, "Printer needs you", &m), "attention");
    play(&m, "printer", "Check the", "printer", dir);
    CHECK(wxm_room_moment(WXM_ROOM_STALE, false, 0xFF5050, &m), "room");
    play(&m, "window", "Open a", "window", dir);
    run_for(1, "rest");
    CHECK(!line_shown(0), "the moment's text is gone");
    bot_set_mood(&s_bot, BOT_WORKING, s_t);
    run_for(1, "working");
    CHECK(wxm_print_moment(WXM_PRINT_DONE, true, "Print done \xE2\x80\xA2 12h 05m", &m), "print done");
    play(&m, "print-done", "Print done", "12h 05m", dir);
    run_for(0.5, "working again");
    CHECK(line_shown(0) && !strcmp(lv_label_get_text(line(0)), "Working"), "the status is back after a quiet moment");
    CHECK(moment_view_start(&m, s_t), "one to cut");
    CHECK(moment_begins(&m), "and it plays");
    run_for(1, "playing");
    bot_face_swipe(1, s_t);
    run_for(0.3, "the next face mid-moment");
    bot_face_swipe(-1, s_t);
    run_for(0.3, "back mid-moment");
    moment_view_hold(true);
    run_for(0.3, "the OTA hold");
    CHECK(!moment_view_busy() && !strcmp(lv_label_get_text(line(0)), "Working"), "a held moment leaves the status");
    moment_view_hold(false);
    bot_set_mood(&s_bot, BOT_DONE, s_t);
    run_for(1.5, "done");
    CHECK(music_view_start(s_t), "headphones");
    for (int i = 0; music_view_busy() && i < 600; i++) {
        s_t += 1 / 60.0;
        step(s_t);
        if (i % 4 == 0) same("headphones", s_t);
        if (i == 120) {
            save(dir, "music");
            CHECK(!line_shown(0), "no text under the headphones");
        }
    }
    run_for(0.6, "after the music");
    CHECK(line_shown(0) && !strcmp(lv_label_get_text(line(0)), "Done"), "done is back");
}

static bool in_glass(int i) { return hypot(i % W + 0.5 - 236, i / W + 0.5 - 233) < 233; }

static int glass_diff(void)
{
    int at, n = 0;
    whole_diff(&at);
    for (int i = 0; i < W * H; i++) n += in_glass(i) && s_inc[i] != s_fb[i];
    return n;
}

static void reveal(int dir, double fps, double stop, const char *what, const char *shots)
{
    double t0 = s_t += 1 / 60.0;
    page_go(&s_nav, dir, t0);
    int max_px = 0;
    for (int i = 0; i == 0 || page_fx_wipe_start(); i++) {
        s_t = t0 + i / fps;
        if (stop > 0 && s_t - t0 >= stop) return;
        step(s_t);
        if (s_px > max_px) max_px = s_px;
        if (shots && i == 15) save(shots, what);
    }
    step(s_t += 1 / fps);
    int n = glass_diff();
    printf("reveal %s %s at %.0f fps: %d px in the largest refresh\n", bot_style_name(bot_face_style()), what, fps, max_px);
    CHECK(!n, "%s at %.0f fps: the finished page equals a full redraw (%d px)", what, fps, n);
}

static bool within(int i, int r) { return hypot(i % W + 0.5 - 236, i / W + 0.5 - 233) < r; }

static uint16_t s_whole[W * H];

static void whole_draw(void)
{
    lv_display_t *refreshing = lv_refr_get_disp_refreshing();
    lv_obj_t *canvas = lv_canvas_create(NULL);
    lv_layer_t layer;
    lv_canvas_set_buffer(canvas, s_whole, W, H, LV_COLOR_FORMAT_RGB565);
    lv_canvas_init_layer(canvas, &layer);
    lv_refr_set_disp_refreshing(s_disp);
    lv_obj_redraw(&layer, lv_screen_active());
    lv_obj_redraw(&layer, lv_layer_top());
    lv_canvas_finish_layer(canvas, &layer);
    lv_refr_set_disp_refreshing(refreshing);
    lv_obj_delete(canvas);
}

static void ahead(const char *what)
{
    int open, at = -1, late = -1, n = 0, m = 0;
    uint16_t *page = iris_fx_frame(&open);
    if (!page || !open) return;
    whole_draw();
    for (int i = 0; i < W * H; i++) {
        if (s_fb[i] != page[i] && within(i, open - IRIS_BAND - 1) && !m++) late = i;
        if (s_whole[i] != page[i] && within(i, open) && !n++) at = i;
    }
    CHECK(!n, "%s, open %d: %d px differ from a full redraw of the new page, first %d,%d", what, open, n, at % W, at / W);
    CHECK(!m, "%s, open %d: %d px of the panel are not the new page's, first %d,%d", what, open, m, late % W, late / W);
    s_ahead++;
}

static int panel_diff(int *at)
{
    int n = 0;
    *at = -1;
    whole_draw();
    for (int i = 0; i < W * H; i++)
        if (in_glass(i) && s_whole[i] != s_fb[i] && !n++) *at = i;
    return n;
}

#define BEATS 40
#define BAND_PX (W * 60)
/* Refreshes that draw the new page ahead, from the centre outwards. */
#define BANDS 8

typedef struct {
    int open, drawn, painted, sent, sends, early;
} beat_t;

static int beats(int dir, double fps, beat_t b[BEATS])
{
    double t0 = s_t += 1 / 60.0;
    int n = 0;
    page_go(&s_nav, dir, t0);
    for (int after = 0; after < 2; n++) {
        s_t = t0 + n / fps;
        step(s_t);
        b[n] = (beat_t){iris_radius(s_t - t0), s_new_px, s_painted, s_px, s_sends, s_early};
        if (getenv("BOT_FACE_BEATS"))
            printf("beat %s %s %2.0f %2d: open %3d drawn %6d painted %5d sent %6d in %2d\n", bot_style_name(bot_face_style()), dir > 0 ? "leave" : "return", fps, n,
                   b[n].open, b[n].drawn, b[n].painted, b[n].sent, b[n].sends);
        after += !page_fx_wipe_start() && !page_fx_finishing(s_t);
        if (n == BEATS - 1) break;
    }
    return n;
}

static void test_beats(void)
{
    static const int FPS[] = {60, 50, 45, 40};
    static beat_t b[BEATS];
    bot_style_t style = bot_face_style();
    bot_set_mood(&s_bot, BOT_WORKING, s_t);
    for (int i = 0; i < 120; i++) step(s_t += 1 / 60.0);
    settle(s_t);
    for (int k = 0; k < 16; k++) {
        int fps = FPS[k % 4], early = 0, beside = 0, most_unseen = 0, most_painted = 0, most_wire = 0, most_drawn = 0, most_sent = 0, most_sends = 0;
        beats(1, fps, b);
        for (int i = 0; i < 7 * k; i++) step(s_t += 1 / 60.0);
        int n = beats(-1, fps, b);
        for (int i = 0; i < n - 2; i++) {
            int unseen = style == BOT_STYLE_COMET ? COMET_ORBIT_IN : BOT_SOL_AURA_IN;
            if (i >= BANDS && b[i].open + 6 <= unseen && b[i].drawn + b[i].painted > most_unseen) most_unseen = b[i].drawn + b[i].painted;
            early += b[i].early, beside += b[i].painted > 0;
            if (b[i].painted > most_painted) most_painted = b[i].painted;
            if (b[i].sent + b[i].sends * IRIS_SEND_PX > most_wire) most_wire = b[i].sent + b[i].sends * IRIS_SEND_PX;
            if (b[i].drawn > most_drawn) most_drawn = b[i].drawn;
            if (b[i].sent > most_sent) most_sent = b[i].sent;
            if (b[i].sends > most_sends) most_sends = b[i].sends;
        }
        if (k < 4)
            printf("return to %s at %d fps: at most %d px drawn and %d painted a frame (%d before the outer parts show), %d px sent in %d transfers\n", bot_style_name(style),
                   fps, most_drawn, most_painted, most_unseen, most_sent, most_sends);
        CHECK(style == BOT_STYLE_CLASSIC || (!early && beside > 8), "%s at %d fps is painted while the panel takes other pixels: %d times before, %d frames during it", bot_style_name(style), fps, early, beside);
        CHECK(most_unseen <= 16000, "%s at %d fps draws only the eyes before its outer parts show, not %d px", bot_style_name(style), fps, most_unseen);
        CHECK(most_drawn <= BAND_PX, "%s at %d fps draws %d px in a frame", bot_style_name(style), fps, most_drawn);
        CHECK(most_painted <= (style == BOT_STYLE_COMET ? 40000 : style == BOT_STYLE_CLASSIC ? 10000 : 26000), "%s at %d fps paints %d px in a frame", bot_style_name(style), fps, most_painted);
        CHECK(most_sent <= (style == BOT_STYLE_COMET ? 148000 : 136000) && most_sends <= (style == BOT_STYLE_COMET ? 22 : 18), "%s at %d fps sends %d px in %d transfers", bot_style_name(style), fps, most_sent, most_sends);
        CHECK(most_wire <= (style == BOT_STYLE_COMET ? 192000 : 190000), "%s at %d fps spends as much as %d px on sending", bot_style_name(style), fps, most_wire);
        for (int i = 0; i < 20 + 3 * k; i++) step(s_t += 1 / 60.0);
    }
}

#define WIRE_RETURNS 160

static void test_wire(void)
{
    static const int FPS[] = {60, 50, 45, 40};
    static beat_t b[BEATS];
    int64_t sum = 0;
    bot_set_mood(&s_bot, BOT_WORKING, s_t);
    for (int i = 0; i < 120; i++) step(s_t += 1 / 60.0);
    settle(s_t);
    for (int j = 0; j < WIRE_RETURNS; j++) {
        int most = 0;
        beats(1, FPS[j % 4], b);
        for (int i = 0; i < j * 37 % 216; i++) step(s_t += 1 / 60.0);
        int n = beats(-1, FPS[j % 4], b);
        for (int i = 0; i < n - 2; i++)
            if (b[i].sent + b[i].sends * IRIS_SEND_PX > most) most = b[i].sent + b[i].sends * IRIS_SEND_PX;
        sum += most;
        for (int i = 0; i < 20; i++) step(s_t += 1 / 60.0);
    }
    int mean = (int)(sum / WIRE_RETURNS);
    printf("sending to Comet: the worst frame of a return costs %d px on average over %d returns\n", mean, WIRE_RETURNS);
    CHECK(mean <= 172000, "the worst frame of a return to Comet spends %d px on sending on average", mean);
}

typedef enum { CUT_NONE, CUT_PUSH, CUT_ERROR, CUT_IDLE, CUT_LOOK, CUT_SWIPE, CUT_JOIN, CUT_BACK, CUT_MOMENT, CUT_STALL, CUT_WORK, CUTS } cut_t;

static void test_ahead(void)
{
    static const char *const CUT[] = {"a return", "a push", "an error", "going idle", "a look", "a swipe", "a join label", "a reversal", "a moment", "a stall", "going to work"};
    static const double FPS[] = {60, 50, 45, 40, 26};
    int seen = s_ahead;
    s_nav = (pages_nav_t){.order = {0, 1, 1, 1, 1, 1, 1}, .n = 7};
    dots_refresh(&s_nav);
    for (int k = 0; k < 160; k++) {
        double fps = FPS[k % 5];
        cut_t cut = k < 50 ? CUT_NONE : (cut_t)(k % CUTS);
        bot_set_mood(&s_bot, cut == CUT_WORK ? BOT_WAITING : BOT_WORKING, s_t);
        for (int i = 0; i < 100 + 13 * (k % 17); i++) step(s_t += 1 / 60.0);
        if (cut == CUT_MOMENT) {
            wxm_moment_t m;
            CHECK(wxm_print_moment(WXM_PRINT_DONE, true, "Print done", &m) && moment_view_start(&m, s_t), "a moment to return to");
            for (int i = 0; i < 3000 && moment_view_poll(s_t) < 0; i++) step(s_t), usleep(1000);
        }
        page_go(&s_nav, 1, s_t);
        for (int i = 0; i < 40; i++) step(s_t += 1 / 60.0);
        if (cut != CUT_MOMENT) s_t += 0.06 * k;
        CHECK(moment_view_busy() == (cut == CUT_MOMENT), "a moment plays only when asked");
        double t0 = s_t += 1 / 60.0;
        int before = failures, at = cut == CUT_WORK ? 4 + k / CUTS % 11 : 9 + k % 11;
        page_go(&s_nav, -1, t0);
        for (int i = 0; i == 0 || page_fx_wipe_start(); i++) {
            s_t = t0 + i / fps;
            if (s_t - t0 > 0.016 * at && at > 0) {
                at = 0;
                if (cut == CUT_PUSH) bot_push(&s_bot, s_t), bot_face_push(s_t);
                if (cut == CUT_ERROR) bot_set_mood(&s_bot, BOT_ERROR, s_t);
                if (cut == CUT_IDLE) bot_set_mood(&s_bot, BOT_IDLE, s_t);
                if (cut == CUT_WORK) bot_set_mood(&s_bot, BOT_WORKING, s_t);
                if (cut == CUT_LOOK) bot_look(&s_bot, 0.8, 0.3, s_t);
                if (cut == CUT_SWIPE) bot_face_swipe(3, s_t);
                if (cut == CUT_JOIN) join_view_show(JOIN_NOT_PAIRED, "123456");
                if (cut == CUT_STALL) s_t += k / 10 & 1 ? 0.2 : 0.9, i += (int)((k / 10 & 1 ? 0.2 : 0.9) * fps);
                if (cut == CUT_BACK) {
                    page_go(&s_nav, 1, s_t);
                    step(s_t);
                    ahead(CUT[cut]);
                    page_go(&s_nav, -1, s_t += 0.12);
                    t0 = s_t, i = 0;
                }
            }
            step(s_t);
            ahead(CUT[cut]);
        }
        step(s_t += 1 / fps);
        CHECK(!glass_diff(), "%s ends on the whole page", CUT[cut]);
        CHECK(failures == before, "return %d at %.0f fps with %s", k, fps, CUT[cut]);
        join_view_show(JOIN_NONE, "");
        moment_view_stop();
        bot_face_leave();
        if (failures > 20) break;
    }
    s_nav = (pages_nav_t){.order = {0, 1}, .n = 2};
    dots_refresh(&s_nav);
    s_drift = (wx_shift_t){0};
    lv_obj_set_style_translate_x(s_page, 0, 0);
    lv_obj_set_style_translate_y(s_page, 0, 0);
    step(s_t += 1 / 60.0);
    CHECK(s_ahead - seen > 300, "%d frames compared", s_ahead - seen);
    printf("ahead: %d frames of a new page equal a full redraw\n", s_ahead - seen);
}

static double knob_ms(double paint_ms)
{
    double prep = s_label_ms + s_ahead_ms + 2.1 + (s_face_px ? 0.4 : 0) + (s_face_px > 20000 ? 0.6 : 0);
    double draw = 0.26 + (s_new_px ? 0.75 : 0) + 0.245e-3 * s_new_px + 0.108e-3 * s_px + 0.133 * s_sends;
    return prep + draw + paint_ms * 1e-3 * s_painted;
}

static int by_double(const void *a, const void *b) { return *(const double *)a < *(const double *)b ? -1 : 1; }

static void paced(int returns, double paint_ms)
{
    static double gap[40000];
    static const double LATE[] = {1000 / 60.0, 20, 1000 / 45.0, 25, 1000 / 30.0, 40};
    double sum = 0, slow[32] = {0};
    int n = 0, seen[32] = {0}, over[6] = {0}, bad = 0;
    bot_set_mood(&s_bot, BOT_WORKING, s_t);
    for (int i = 0; i < 120; i++) step(s_t += 1 / 60.0);
    settle(s_t);
    for (int j = 0; j < returns; j++) {
        page_go(&s_nav, 1, s_t += 1 / 60.0);
        for (int i = 0; i < 40; i++) step(s_t += 1 / 60.0);
        s_t += 3.6 * j / returns;
        page_go(&s_nav, -1, s_t += 1 / 60.0);
        step(s_t);
        double end = 0, worst = 0;
        s_t += 0.085;
        for (int i = 0; i < 32; i++) {
            step(s_t);
            double done = s_t + knob_ms(paint_ms) / 1000, ms = (done - end) * 1000;
            if (i && n < 40000) {
                gap[n++] = ms;
                sum += ms, slow[i] += ms, seen[i]++;
                if (ms > worst) worst = ms;
                for (int k = 0; k < 6; k++) over[k] += ms > LATE[k] + 0.01;
            }
            end = done;
            if (!page_fx_wipe_start()) break;
            s_t = fmax(s_t + 0.016, done + 0.001);
        }
        bad += worst > 40;
        for (int i = 0; i < 30; i++) step(s_t += 1 / 60.0);
    }
    qsort(gap, (size_t)n, sizeof *gap, by_double);
    printf("paced %s, %d returns, painting at %.2f ms per 1000 px: gap mean %.2f, p95 %.2f, max %.2f ms; over 60/50/45/40/30/25 Hz", bot_style_name(bot_face_style()),
           returns, paint_ms, sum / n, gap[n * 95 / 100], gap[n - 1]);
    for (int k = 0; k < 6; k++) printf(" %.1f%%", 100.0 * over[k] / n);
    printf("; %d returns over 40 ms\n  by frame:", bad);
    for (int i = 1; i < 32 && seen[i]; i++) printf(" %.1f", slow[i] / seen[i]);
    printf("\n");
}

typedef struct {
    const char *name;
    bot_mood_t from, to;
    bool place, pose;
} scene_t;

static const scene_t SCENES[] = {{"constant", BOT_WORKING, BOT_WORKING, false, false}, {"label only", BOT_WORKING, BOT_WORKING, true, false},
                                 {"mood only", BOT_WAITING, BOT_WORKING, false, false}, {"mood and label", BOT_WAITING, BOT_WORKING, true, false},
                                 {"to waiting", BOT_WORKING, BOT_WAITING, true, false}, {"to error", BOT_WORKING, BOT_ERROR, true, false},
                                 {"idle to waiting", BOT_IDLE, BOT_WAITING, false, true}, {"idle to working", BOT_IDLE, BOT_WORKING, false, true},
                                 {"idle to error", BOT_IDLE, BOT_ERROR, false, true}, {"waiting to idle", BOT_WAITING, BOT_IDLE, false, true},
                                 {"working to idle", BOT_WORKING, BOT_IDLE, false, true}};

#define SCENES_N (int)(sizeof SCENES / sizeof *SCENES)

static ember_host_info_t s_place[2];

typedef struct {
    double ms, end;
    int n, open, labels;
    bool whole;
    beat_t b;
} slot_t;

#define VARIANT_S 0.23

/* From the turn to the first frame that opens. */
static double s_opening = 0.085;

static double scene_return(const scene_t *sc, double late, double outline, double paint_ms, slot_t slot[BEATS], int *n)
{
    double worst = 0, end = 0, t0 = s_t += 1 / 60.0, change = t0 + late;
    bool changed = false, moves = sc->from != sc->to, classic = !bot_face_styled(), stale = false;
    double ready = t0 + VARIANT_S;
    if (moves && classic) outlines_hold(true);
    *n = 0;
    page_go(&s_nav, -1, t0);
    for (int i = -1; i < 32; i++) {
        if (!changed && s_t >= change - 1e-6 && (i >= 0 || !classic)) {
            changed = true;
            stale = moves && classic && outline_begun(20);
            if (moves && !classic) outlines_hold(true);
            ready = change + outline;
            bot_set_mood(&s_bot, sc->to, s_t);
            if (sc->place) s_host = s_place[1];
        }
        if (moves && (classic || changed) && !stale && s_t >= ready) {
            if (changed || outline_begun(20)) outline_pass();
            ready += VARIANT_S;
            moves = classic;
        }
        s_labels = 0;
        s_label_ms = s_ahead_ms = 0;
        step(s_t);
        if (stale) outline_pass(), stale = false;
        if (i < 0) {
            s_t += s_opening;
            continue;
        }
        double done = s_t + knob_ms(paint_ms) / 1000, ms = (done - end) * 1000;
        if (getenv("SCENES_FRAMES"))
            printf("frame %s, %s, %2d at %3.0f ms, open %3d: %5.2f ms, label %4.1f, drawn %6d, painted %5d, sent %6d in %2d\n", bot_style_name(bot_face_style()), sc->name, i,
                   (s_t - t0) * 1000, iris_radius(s_t - t0), i ? ms : 0, s_label_ms + s_ahead_ms, s_new_px, s_painted, s_px, s_sends);
        if (i) {
            slot[(*n)++] = (slot_t){ms, done, i, iris_radius(s_t - t0), s_labels, s_label_ms > label_ms() / 2, {iris_radius(s_t - t0), s_new_px, s_painted, s_px, s_sends, s_early}};
            if (ms > worst) worst = ms;
        }
        end = done;
        if (!page_fx_wipe_start()) break;
        s_t = fmax(s_t + 0.016, done + 0.001);
    }
    if (!changed) bot_set_mood(&s_bot, sc->to, s_t);
    outlines_hold(false);
    return worst;
}

#define WAITED_S 400

static void scene_reset(const scene_t *sc)
{
    for (int i = 0; i < 40; i++) step(s_t += 1 / 60.0);
    page_go(&s_nav, 1, s_t += 1 / 60.0);
    for (int i = 0; i < 40; i++) step(s_t += 1 / 60.0);
    bot_set_mood(&s_bot, sc->from, s_t);
    s_host = s_place[0];
    outline_wait();
    for (int i = 0; i < 60; i++) step(s_t += 1 / 60.0);
    if (sc->from == BOT_WAITING) step(s_t += WAITED_S);
    for (int i = 0; i < 300; i++) step(s_t += 1 / 60.0);
}

static void scene_places(void)
{
    ember_host_lead_info("", "studio", 2, "ember", 1, 0, &s_place[0]);
    ember_host_lead_info("", "m4", 2, "cinder", 1, 0, &s_place[1]);
    s_place[0].tool = s_place[1].tool = getenv("SCENES_ICON") ? EMBER_TOOL_CLAUDE : EMBER_TOOL_NONE;
    bot_style_t style = bot_face_style();
    to_style(BOT_STYLE_CLASSIC);
    step(s_t += 1 / 60.0);
    to_style(style);
}

static double scene_run(const scene_t *sc, int j, int returns, double paint_ms, slot_t slot[BEATS], int *n)
{
    scene_reset(sc);
    s_t += COMET_LAP_S * j / returns;
    return scene_return(sc, j % 3 ? 0.3 * (j % 11) / 11 : 0, 0.2 + 0.28 * (j % 7) / 6, paint_ms, slot, n);
}

static void scenes(int returns, double paint_ms)
{
    static double gap[40000];
    scene_places();
    for (int c = 0; c < SCENES_N; c++) {
        const scene_t *sc = &SCENES[c];
        if (sc->pose && bot_face_style() == BOT_STYLE_CLASSIC) continue;
        slot_t slot[BEATS], top = {0};
        int n = 0, bad = 0, labels = 0, drawn = 0, painted = 0, sent = 0;
        double sum = 0;
        for (int j = 0; j < returns; j++) {
            int m;
            bad += scene_run(sc, j, returns, paint_ms, slot, &m) > 40;
            for (int i = 0; i < m && n < 40000; i++) {
                gap[n++] = slot[i].ms;
                sum += slot[i].ms;
                labels += slot[i].labels;
                if (slot[i].ms > top.ms) top = slot[i];
                if (slot[i].b.drawn > drawn) drawn = slot[i].b.drawn;
                if (slot[i].b.painted > painted) painted = slot[i].b.painted;
                if (slot[i].b.sent > sent) sent = slot[i].b.sent;
            }
        }
        qsort(gap, (size_t)n, sizeof *gap, by_double);
        printf("scene %s, %s, painting at %.2f: gap mean %.2f, p95 %.2f, max %.2f ms, %d of %d returns over 40; %d labels; at most %d px drawn, %d painted, %d sent;"
               " worst frame %d, open %d: %d drawn, %d painted, %d sent in %d, %d labels\n",
               bot_style_name(bot_face_style()), sc->name, paint_ms, sum / n, gap[n * 95 / 100], gap[n - 1], bad, returns, labels, drawn, painted, sent, top.n, top.open,
               top.b.drawn, top.b.painted, top.b.sent, top.b.sends, top.labels);
    }
}

/* Milliseconds the 280 measured returns of 437680e add to the pixels' (docs/features.md, The knob run at 437680e). */
#define AREA_MS 3.0
#define BESIDE_MS 4.0
/* 2b8316d on the knob: face_draw for 1,000 painted px, and how long core 0 waits for the panel for 1,000 sent (wipe_io), of which two thirds count as free for painting. */
#define PAINT_MS 0.172
#define IDLE_MS 0.052
#ifdef RASTER_SLOW
#define OUTLINE_S 0.21
#define EYE_MS 0.70
#define LETTERS_MS 14.3
#else
#define OUTLINE_S 0.085
#define EYE_MS 0.28
#define LETTERS_MS 4.5
#endif

static double replay_ms(double paint_ms)
{
    static const double PREP[] = {[BOT_STYLE_CLASSIC] = 4.6, [BOT_STYLE_SOL] = 3.1, [BOT_STYLE_COMET] = 4.4};
    const bot_style_t style = bot_face_style();
    const bool late = style == BOT_STYLE_CLASSIC && s_lates;
    const double beside_wire = late ? PAINT_MS * 1e-3 * s_face_px : 0;
    double prep = PREP[style] + (s_ahead_ms > 0 ? LETTERS_MS : 0) + (s_label_ms > 10 ? 17 : s_label_ms > 0 ? 2.1 : 0) + paint_ms * 1e-3 * (style == BOT_STYLE_CLASSIC && !s_face_px ? s_inner_px + s_ring_px / 2 : style == BOT_STYLE_CLASSIC ? s_face_px : s_painted) - beside_wire, draw;
    if (style == BOT_STYLE_CLASSIC && s_eyes_drawn == s_t && !s_eyes_ahead) {
        int most = 0;
        for (int e = 0; e < 2; e++) {
            lv_obj_t *eye = lv_obj_get_child(lv_obj_get_child(s_page, 0), 4 + e);
            int px = (int)(lv_obj_get_width(eye) * lv_obj_get_height(eye));
            if (px > most) most = px;
        }
        prep += EYE_MS * 1e-3 * most;
    }
    if (page_fx_wipe_start() || page_fx_finishing(s_t)) {
        draw = 0.26 + (s_lv_px ? 0.75 : 0) + 0.245e-3 * s_lv_px + 0.108e-3 * s_px + 0.133 * s_sends + fmax(0, beside_wire - IDLE_MS * 1e-3 * s_px);
    } else {
        int own = s_px > s_lv_px ? s_px - s_lv_px : 0;
        draw = 0.5 + 0.113e-3 * s_lv_px + 0.108e-3 * own + (own > 4 ? 0.133 * s_sends : 0);
    }
    pthread_mutex_lock(&s_gate_m);
    bool beside = s_passes >= 0 && s_outlines > s_passes;
    pthread_mutex_unlock(&s_gate_m);
    return prep + draw + AREA_MS * s_lv_areas + (beside ? BESIDE_MS : 0);
}

/* Gaps before the outline's swap, in its frame and after it. */
static struct { double sum[3], most[3]; int n[3]; } s_part;

/* When core 1 has the new outline after the page opens, and its next ones; 0: OUTLINE_S after the mood. */
static double s_first_s, s_each_s;

typedef struct {
    double worst, next, after, late_work;
    int gaps, late;
} replay_t;

/* One return as in the knob run: the mood changes `late` s after the page, core 1 takes OUTLINE_S an outline, the next frame starts when the knob would be done, and frames that draw nothing make no gap. */
static replay_t replay_return(const scene_t *sc, double late, double paint_ms, double *gap)
{
    replay_t r = {0};
    double t0 = s_t += 1 / 60.0, end = 0, ready = 1e18;
    int since = 0, part = 0;
    bool changed = false, stale = false, moves = sc->from != sc->to;
    s_paced = true;
    if (moves) outlines_hold(true);
    page_go(&s_nav, -1, t0);
    for (int i = -1; s_t < t0 + 1.0; i++) {
        if (!changed && s_t >= t0 + late - 1e-6) {
            changed = true;
            stale = moves && outline_begun(5);
            ready = s_first_s > 0 ? t0 + s_first_s : s_t + (stale ? 1.5 : 1) * OUTLINE_S;
            bot_set_mood(&s_bot, sc->to, s_t);
            if (sc->place) s_host = s_place[1];
        }
        if (changed && moves && !stale && s_t >= ready) {
            if (outline_begun(5)) outline_pass();
            ready = s_t + (s_first_s > 0 ? s_each_s : OUTLINE_S);
        }
        s_labels = s_lates = 0;
        s_label_ms = s_ahead_ms = 0;
        step(s_t);
        if (stale) outline_pass(), stale = false;
        if (moves && changed) outline_begun(3);
        if (i < 0) {
            s_t = t0 + 0.085;
            continue;
        }
        bool open = page_fx_wipe_start() || page_fx_finishing(s_t);
        double work = replay_ms(paint_ms), done = s_t + work / 1000, ms = (done - end) * 1000;
        if (getenv("SCENES_FRAMES"))
            printf("replay %s, %s, %2d at %3.0f ms, open %3d: gap %5.2f, work %5.2f, label %4.1f, LVGL %6d in %d, painted %5d, sent %6d in %2d\n", bot_style_name(bot_face_style()), sc->name,
                   i, (s_t - t0) * 1000, open ? iris_radius(s_t - t0) : 0, i ? ms : 0, work, s_label_ms + s_ahead_ms, s_lv_px, s_lv_areas, bot_face_styled() ? s_painted : s_face_px ? s_face_px : s_box_px, s_px, s_sends);
        if (s_px > 4) {
            if (i && open) {
                part = s_label_ms > 0 ? 1 : part ? 2 : 0;
                s_part.sum[part] += ms;
                s_part.n[part]++;
                s_part.most[part] = fmax(s_part.most[part], ms);
                gap[r.gaps++] = ms;
                r.worst = fmax(r.worst, ms);
                r.late += ms > 40;
            } else if (i) {
                since++;
                if (since == 1) r.next = ms;
                if (since == 2) r.after = ms;
                r.late_work = fmax(r.late_work, work);
            }
            end = done;
        }
        s_t = fmax(s_t + 0.016, done + 0.001);
    }
    outlines_hold(false);
    s_paced = false;
    return r;
}

static void replay_scene(const scene_t *sc, int returns, double paint_ms, replay_t *sum, double *gap, int *n)
{
    *sum = (replay_t){0};
    *n = 0;
    for (int j = 0; j < returns; j++) {
        scene_reset(sc);
        s_t += COMET_LAP_S * j / returns;
        replay_t r = replay_return(sc, 0.45 * (j * 7 % returns) / returns, paint_ms, gap + *n);
        *n += r.gaps;
        sum->worst = fmax(sum->worst, r.worst);
        sum->late_work = fmax(sum->late_work, r.late_work);
        sum->late += r.late > 0;
        sum->next += r.next > 40;
        sum->after += r.after > 40;
    }
}

static void replays(int returns, double paint_ms)
{
    static double gap[60000];
    static const int PICK[] = {0, 2, 3, 4, 5, 6, 7, 8, 9, 10};
    scene_places();
    for (int c = 0; c < 10; c++) {
        const scene_t *sc = &SCENES[PICK[c]];
        if (sc->pose && bot_face_style() != BOT_STYLE_COMET) continue;
        replay_t sum;
        double all = 0;
        memset(&s_part, 0, sizeof s_part);
        int n;
        replay_scene(sc, returns, paint_ms, &sum, gap, &n);
        qsort(gap, (size_t)n, sizeof *gap, by_double);
        for (int i = 0; i < n; i++) all += gap[i];
        printf("replay %s, %s, painting at %.2f, %d returns: gap mean %.2f, p95 %.2f, max %.2f ms, %d returns over 40; after the reveal: first gap over 40 on %.0f, second on %.0f, longest frame %.2f ms\n",
               bot_style_name(bot_face_style()), sc->name, paint_ms, returns, all / n, gap[n * 95 / 100], gap[n - 1], sum.late, sum.next, sum.after, sum.late_work);
        if (s_part.n[1])
            printf("replay %s, %s: mean / max gap %.1f / %.1f ms before the outline's swap, %.1f / %.1f in its frame (%d), %.1f / %.1f after it\n", bot_style_name(bot_face_style()), sc->name,
                   s_part.sum[0] / fmax(1, s_part.n[0]), s_part.most[0], s_part.sum[1] / s_part.n[1], s_part.most[1], s_part.n[1], s_part.sum[2] / fmax(1, s_part.n[2]), s_part.most[2]);
    }
}

/* The knob run of 2b8316d: the mood changes in the frame that opens the page. OUTLINE_STALE: core 1 first ends an outline of the old mood. */
#ifdef OUTLINE_STALE
#define STALE_S 0.2
#else
#define STALE_S 0
#endif

static void landings(int returns, double paint_ms)
{
    static double gap[60000];
    static const int PICK[] = {2, 5};
    scene_places();
    for (int c = 0; c < 2; c++) {
        scene_t sc = SCENES[PICK[c]];
        double all = 0, next = 0, after = 0, most_next = 0, most_after = 0;
        int n = 0, late = 0, slow = 0;
        sc.from = BOT_WAITING;
        for (int j = 0; j < returns; j++) {
            scene_reset(&sc);
            s_t += 0.01 * (j % 17);
            s_first_s = STALE_S + 0.18 + 0.045 * (j * 5 % 11) / 10;
            s_each_s = 0.1;
            replay_t r = replay_return(&sc, 0, paint_ms, gap + n);
            n += r.gaps;
            late += r.late > 0;
            next += r.next, after += r.after;
            most_next = fmax(most_next, r.next), most_after = fmax(most_after, r.after);
            slow += r.after >= 30;
        }
        s_first_s = 0;
        qsort(gap, (size_t)n, sizeof *gap, by_double);
        for (int i = 0; i < n; i++) all += gap[i];
        printf("landing Classic, waiting %s, %d returns: gap mean %.2f, p95 %.2f, max %.2f ms, %d returns over 40; after the reveal: first gap mean %.2f, max %.2f, second mean %.2f, max %.2f, %d of 30 ms or more\n", sc.name, returns,
               all / n, gap[n * 95 / 100], gap[n - 1], late, next / returns, most_next, after / returns, most_after, slow);
    }
}

static void test_swaps(void)
{
    static const bot_mood_t MOOD[][2] = {{BOT_WAITING, BOT_WORKING}, {BOT_WORKING, BOT_WAITING}, {BOT_DONE, BOT_WORKING}, {BOT_WORKING, BOT_ERROR}, {BOT_ERROR, BOT_DONE}, {BOT_IDLE, BOT_WORKING}};
    static const int OFF[][2] = {{0, 0}, {4, 4}, {-4, 2}, {2, -4}};
    static const double FPS[] = {60, 50, 40, 26};
    int seen = s_ahead, painted = 0;
    s_drift = (wx_shift_t){0};
    ember_host_lead_info("", "studio", 2, "ember", 1, 0, &s_place[0]);
    ember_host_lead_info("", "gjpqy", 5, "gjpqy", 1, 0, &s_place[1]);
    for (int k = 0; k < 144 && failures < 20; k++) {
        const bot_mood_t *mood = MOOD[k % 6];
        double fps = FPS[k / 2 % 4];
        page_go(&s_nav, 1, s_t += 1 / 60.0);
        for (int i = 0; i < 40; i++) step(s_t += 1 / 60.0);
        lv_obj_set_style_translate_x(s_page, OFF[k / 6 % 4][0], 0);
        lv_obj_set_style_translate_y(s_page, OFF[k / 6 % 4][1], 0);
        bot_set_mood(&s_bot, mood[0], s_t);
        s_host = s_place[k & 1];
        bot_view_set_hint(k % 5 == 0);
        outline_wait();
        for (int i = 0; i < 30; i++) step(s_t += 1 / 60.0);
        outlines_hold(true);
        double t0 = s_t += 1 / 60.0;
        bool after = k % 12 == 6;
        bool stale = false;
        int at = 1 + k % 5, due = after ? BEATS : at + 1 + k / 5 % 9, before = failures;
        page_go(&s_nav, -1, t0);
        for (int i = 0; i == 0 || page_fx_wipe_start(); i++) {
            s_t = t0 + i / fps;
            if (i == at) {
                stale = outline_begun(20);
                bot_set_mood(&s_bot, mood[1], s_t);
                if (k % 3) s_host = s_place[~k & 1];
            }
            if (i > at && i >= due && i < due + 4) outline_pass();
            step(s_t);
            if (i == at && stale) outline_pass();
            if (s_painted > 12000) painted++;
            if (k % 4 != 3) ahead("a swap");
        }
        int most = 0, sweeps = s_sweeps, at_px;
        if (after) outline_pass();
        step(s_t += 1 / fps);
        for (int i = 0; after && i < 12; i++) {
            step(s_t += 1 / fps);
            if (s_px > most && !s_bot.hopping) most = s_px;
            CHECK(!panel_diff(&at_px), "a frame after a late swap shows the whole page, first at %d,%d", at_px % W, at_px / W);
        }
        CHECK(!after || (s_sweeps > sweeps && most < 100000), "an outline swapped after the reveal goes out in %d sweeps, %d px at most", s_sweeps - sweeps, most);
        outlines_hold(false);
        CHECK(!glass_diff(), "a swap ends on the whole page");
        CHECK(failures == before, "swap %d, mood %d to %d at frame %d, outline at %d, %.0f fps", k, mood[0], mood[1], at, due, fps);
        for (int i = 0; i < 20; i++) step(s_t += 1 / 60.0);
    }
    lv_obj_set_style_translate_x(s_page, 0, 0);
    lv_obj_set_style_translate_y(s_page, 0, 0);
    step(s_t += 1 / 60.0);
    bot_view_set_hint(false);
    CHECK(painted > 20, "%d outlines painted into the page", painted);
    printf("swaps: %d outlines painted, %d frames of a new page equal a full redraw\n", painted, s_ahead - seen);
}

/* The outline swaps and settles after the reveal, in the second the page dots show, on a page that has drifted next to them. */
static void test_late_swaps(void)
{
    static const bot_mood_t MOOD[][2] = {{BOT_WAITING, BOT_WORKING}, {BOT_WORKING, BOT_ERROR}, {BOT_ERROR, BOT_WAITING}, {BOT_IDLE, BOT_WORKING}};
    static const int OFF[][2] = {{4, 0}, {4, 4}, {0, 0}, {4, -4}, {-4, 2}};
    int frames = 0, sweeps = s_sweeps, beside = 0, most = 0;
    s_nav = (pages_nav_t){.order = {0, 1, 1, 1, 1, 1, 1}, .n = 7};
    dots_refresh(&s_nav);
    s_drift = (wx_shift_t){0};
    for (int k = 0; k < 40 && failures < 20; k++) {
        int before = failures, at;
        lv_obj_set_style_translate_x(s_page, OFF[k % 5][0], 0);
        lv_obj_set_style_translate_y(s_page, OFF[k % 5][1], 0);
        bot_view_set_hint(k % 3 == 0);
        page_go(&s_nav, 1, s_t += 1 / 60.0);
        for (int i = 0; i < 40; i++) step(s_t += 1 / 60.0);
        bot_set_mood(&s_bot, MOOD[k % 4][0], s_t);
        outline_wait();
        for (int i = 0; i < 40; i++) step(s_t += 1 / 60.0);
        page_go(&s_nav, -1, s_t += 1 / 60.0);
        for (int i = 0; !i || page_fx_wipe_start(); i++) step(s_t += 1 / 60.0);
        step(s_t += 1 / 60.0);
        bot_set_mood(&s_bot, MOOD[k % 4][1], s_t);
        for (int i = 0; i < 34; i++) {
            lv_area_t dots;
            int swept = s_sweeps;
            usleep(1500);
            step(s_t += 1 / 60.0);
            frames++;
            if (s_sweeps == swept) {
                CHECK(s_px < 120000 || s_bot.hopping, "a frame without a sweep sends %d px", s_px);
            } else {
                beside += page_fx_clear(&dots) && dots.x1 <= dots.x2;
                if (s_px > most) most = s_px;
            }
            int n = panel_diff(&at);
            CHECK(!n, "%d px of the panel are not the page's, first %d,%d", n, at % W, at / W);
        }
        CHECK(failures == before, "late swap %d, mood %d to %d", k, MOOD[k % 4][0], MOOD[k % 4][1]);
    }
    bot_view_set_hint(false);
    s_nav = (pages_nav_t){.order = {0, 1}, .n = 2};
    dots_refresh(&s_nav);
    CHECK(s_sweeps - sweeps > 60 && beside > 40, "%d sweeps, %d beside the page dots", s_sweeps - sweeps, beside);
    CHECK(most < 130000, "a sweep's frame sends %d px", most);
    printf("late swaps: %d sweeps, %d beside the page dots, at most %d px a frame, %d frames equal a full redraw\n", s_sweeps - sweeps, beside, most, frames);
}

/* The knob run of 2b8316d: the mood changes in the frame that opens the page, so the badge still fades when the reveal ends. */
static void test_landings(void)
{
    static const bot_mood_t TO[] = {BOT_WORKING, BOT_ERROR, BOT_DONE};
    static const int OFF[][2] = {{0, 0}, {-4, 2}, {2, -4}, {4, 4}};
    static const double FPS[] = {60, 50, 45, 40};
    int seen = s_ahead, frames = 0, lates = 0, draws = 0, fading = 0, skipped = 0;
    s_paced = true;
    s_nav = (pages_nav_t){.order = {0, 1, 1, 1, 1, 1, 1}, .n = 7};
    dots_refresh(&s_nav);
    s_drift = (wx_shift_t){0};
    for (int k = 0; k < 48 && failures < 20; k++) {
        int before = failures, at, after = 0;
        bool beside = OFF[k / 4 % 4][0] > 2, hopped = false;
        double fps = FPS[k % 4];
        lv_obj_set_style_translate_x(s_page, OFF[k / 4 % 4][0], 0);
        lv_obj_set_style_translate_y(s_page, OFF[k / 4 % 4][1], 0);
        page_go(&s_nav, 1, s_t += 1 / 60.0);
        for (int i = 0; i < 40; i++) step(s_t += 1 / 60.0);
        bot_set_mood(&s_bot, k & 1 ? BOT_WAITING : BOT_DONE, s_t);
        outline_wait();
        for (int i = 0; i < 60 + k; i++) step(s_t += 1 / 60.0);
        s_lates = s_face_draws = 0;
        double t0 = s_t += 1 / 60.0;
        outlines_hold(true);
        page_go(&s_nav, -1, t0);
        bot_set_mood(&s_bot, TO[k % 3] == BOT_DONE && !(k & 1) ? BOT_WORKING : TO[k % 3], t0);
        double ready = t0 + 0.16 + 0.02 * (k % 5);
        for (int i = 0; after < 14; i++) {
            s_no_refresh = k % 5 == 4 && i % 7 == 5 && page_fx_wipe_start();
            step(s_t = t0 + i / fps);
            if (s_t >= ready) outline_pass(), ready += 0.1;
            if (s_no_refresh) {
                s_no_refresh = false;
                skipped++;
                continue;
            }
            if (page_fx_wipe_start()) {
                ahead("a landing");
                continue;
            }
            if (page_fx_finishing(s_t)) continue;
            after++;
            frames++;
            const bot_tween_t *badge = &s_bot.badge;
            bool fades = badge->from != badge->to && s_t < badge->start + badge->dur && !s_bot.hopping && !hopped && !beside;
            hopped = s_bot.hopping;
            fading += fades;
            CHECK(!fades || s_lv_areas <= 1, "LVGL draws %d areas beside a moving badge, frame %d after the reveal", s_lv_areas, after);
            int n = panel_diff(&at);
            CHECK(!n, "%d px of the panel are not the page's %d frames after the reveal, first %d,%d", n, after, at % W, at / W);
        }
        outlines_hold(false);
        lates += s_lates, draws += s_face_draws;
        CHECK(failures == before, "landing %d at %.0f fps, mood to %d", k, fps, s_bot.mood);
        for (int i = 0; i < 60; i++) step(s_t += 1 / 60.0);
    }
    s_paced = false;
    s_nav = (pages_nav_t){.order = {0, 1}, .n = 2};
    dots_refresh(&s_nav);
    CHECK(skipped > 10, "%d frames whose refresh never came", skipped);
    CHECK(fading > 100, "%d frames after a reveal with a fading badge", fading);
    CHECK(lates > 300 && !draws, "%d frames painted while the panel takes others, %d before", lates, draws);
    printf("landings: %d frames of a reveal and %d after it equal a full redraw, %d painted beside the sending\n", s_ahead - seen, frames, lates);
}

/* All outline variants of a mood, so that no worker takes part in what follows. */
static void outlines_all(bot_mood_t mood)
{
    bot_set_mood(&s_bot, mood, s_t);
    outline_wait();
    for (int still = 0, last = -1; still < 100; still++) {
        step(s_t);
        usleep(1000);
        pthread_mutex_lock(&s_gate_m);
        if (s_outlines != last) still = 0, last = s_outlines;
        pthread_mutex_unlock(&s_gate_m);
    }
}

/* The refresh of a reveal's last frame never comes while a push moves the outline, which moves again in the next frame. */
static void test_last_refresh(void)
{
    static const int OFF[][2] = {{0, 0}, {-4, 2}, {2, -4}, {4, 4}};
    static const double FPS[] = {60, 50, 45, 40};
    int moving = 0, frames = 0;
    s_drift = (wx_shift_t){0};
    for (int k = 0; k < 96 && failures < 20; k++) {
        int before = failures, at, missed = 0;
        double fps = FPS[k % 4], push = IRIS_S - 0.1 - 0.01 * (k / 4);
        bool pushed = false, moved = false;
        if (k % 48 == 0) outlines_all(k ? BOT_ERROR : BOT_WORKING);
        lv_obj_set_style_translate_x(s_page, OFF[k / 4 % 4][0], 0);
        lv_obj_set_style_translate_y(s_page, OFF[k / 4 % 4][1], 0);
        page_go(&s_nav, 1, s_t += 1 / 60.0);
        for (int i = 0; i < 40; i++) step(s_t += 1 / 60.0);
        double t0 = s_t += 1 / 60.0;
        page_go(&s_nav, -1, t0);
        for (int i = 0, after = 0; after < 10; i++) {
            s_t = t0 + i / fps;
            if (!pushed && s_t >= t0 + push) bot_push(&s_bot, s_t), pushed = true;
            s_no_refresh = true;
            step(s_t);
            s_no_refresh = false;
            if (!page_fx_wipe_start() && missed <= k % 2) {
                moving += missed++ && moved && s_painted > 12000;
                moved = s_painted > 12000;
                continue;
            }
            lv_refr_now(s_disp);
            if (page_fx_wipe_start()) continue;
            moving += !after++ && moved && s_painted > 12000;
            frames++;
            int n = panel_diff(&at);
            CHECK(!n, "%d px of the panel are not the page's, frame %d after %d missed refreshes, first %d,%d", n, after, missed, at % W, at / W);
        }
        CHECK(failures == before, "return %d at %.0f fps whose last refresh never came", k, fps);
        for (int i = 0; i < 40; i++) step(s_t += 1 / 60.0);
    }
    CHECK(moving > 10, "the outline moves in a missed frame and in the next one %d times", moving);
    printf("last refresh missed: %d frames after 96 reveals equal a full redraw, the outline moving on %d times\n", frames, moving);
}

static void drift_home(void)
{
    s_drift = (wx_shift_t){0};
    lv_obj_set_style_translate_x(s_page, 0, 0);
    lv_obj_set_style_translate_y(s_page, 0, 0);
    step(s_t += 1 / 60.0);
}

static void test_drift_step(void)
{
    static const bot_mood_t MOOD[] = {BOT_WORKING, BOT_WAITING, BOT_IDLE, BOT_DONE};
    static const double FPS[] = {60, 50, 45};
    int kept = 0, seen = s_ahead;
    s_paced = true;
    s_host = s_place[0];
    for (int k = 0; k < 96 && failures < 20; k++) {
        double fps = FPS[k % 3];
        int at, before = failures;
        bot_set_mood(&s_bot, MOOD[k % 4], s_t);
        outline_wait();
        for (int i = 0; i < 40 + 23 * (k % 9); i++) step(s_t += 1 / 60.0);
        int drifts = s_drifts;
        s_drift.t = WX_SHIFT_S - 0.001;
        step(s_t += 1 / 60.0);
        CHECK(s_drifts == drifts + 1, "one drift step on the page");
        bool still = s_eyes_drawn < s_t;
        kept += still;
        page_go(&s_nav, 1, s_t += 1 / 60.0);
        for (int i = 0; i < 40; i++) step(s_t += 1 / 60.0);
        double t0 = s_t += 1 / 60.0;
        page_go(&s_nav, -1, t0);
        for (int i = 0; i == 0 || page_fx_wipe_start(); i++) {
            step(s_t = t0 + i / fps);
            ahead("a return after a drift step");
        }
        CHECK(s_drifts == drifts + 1, "no more drift steps");
        for (int i = 0; i < 30; i++) step(s_t += 1 / 60.0);
        int n = panel_diff(&at);
        CHECK(!n, "%d px of the old eyes are still there half a second after the reveal, first %d,%d", n, at % W, at / W);
        CHECK(failures == before, "drift return %d in mood %d at %.0f fps, eyes %s the step", k, MOOD[k % 4], fps, still ? "older than" : "drawn with");
    }
    s_paced = false;
    CHECK(kept > 40, "%d pages left with eyes older than the drift step", kept);
    printf("drift step: %d frames of 96 returns equal a full redraw, %d with eyes older than the step\n", s_ahead - seen, kept);
    drift_home();
}

static void test_eyes_clear(void)
{
    static const bot_mood_t MOOD[][2] = {{BOT_IDLE, BOT_WORKING}, {BOT_IDLE, BOT_WAITING}, {BOT_IDLE, BOT_DONE}, {BOT_WAITING, BOT_DONE}, {BOT_WAITING, BOT_ERROR},
                                         {BOT_DONE, BOT_WORKING}, {BOT_WORKING, BOT_WAITING}, {BOT_ERROR, BOT_WORKING}};
    static const int OFF[][2] = {{0, 0}, {4, 4}, {-4, 2}, {2, -4}, {-4, -4}};
    static const double FPS[] = {60, 50, 45};
    static const char *const TEXT[] = {"ember", "gjpqy|[]Q@", "WWWWMMMM"};
    int seen = s_ahead;
    s_drift = (wx_shift_t){0};
    for (int k = 0; k < 240 && failures < 20; k++) {
        const bot_mood_t *mood = MOOD[k % 8];
        double fps = FPS[k % 3], late = 0.3 * (k * 7 % 20) / 20, outline = 0.2 + 0.28 * (k * 3 % 11) / 11;
        int before = failures, look = k / 8 % 3 ? 0 : k / 24 % 5;
        s_paced = k / 8 % 3;
        lv_obj_set_style_translate_x(s_page, OFF[k % 5][0], 0);
        lv_obj_set_style_translate_y(s_page, OFF[k % 5][1], 0);
        step(s_t += 1 / 60.0);
        s_drawn = false;
        step(s_t += 1 / 60.0);
        page_go(&s_nav, 1, s_t += 1 / 60.0);
        for (int i = 0; i < 40; i++) step(s_t += 1 / 60.0);
        bot_set_mood(&s_bot, mood[0], s_t);
        ember_host_lead_info("", k & 1 ? "studio" : "m4", 2, TEXT[k / 3 % 3], 1, 0, &s_host);
        s_host.tool = (uint8_t)(k / 5 % 4);
        outline_wait();
        for (int i = 0; i < 5 + k * 31 % 200; i++) step(s_t += 1 / 60.0);
        outlines_hold(true);
        double t0 = s_t += 1 / 60.0, ready = 1e9;
        bool stale = false;
        page_go(&s_nav, -1, t0);
        for (int i = 0; i == 0 || page_fx_wipe_start(); i++) {
            s_t = t0 + i / fps;
            if (i && ready > 1e8 && s_t - t0 >= late) {
                stale = outline_begun(20);
                bot_set_mood(&s_bot, mood[1], s_t);
                ready = s_t + outline;
            }
            if (s_t >= ready && !stale) outline_pass(), ready += VARIANT_S;
            if (i == 2 && look) bot_look(&s_bot, look & 1 ? 1 : -1, look & 2 ? 1 : -1, s_t);
            step(s_t);
            if (stale) outline_pass(), stale = false;
            ahead("eyes beside the ring and the icon");
        }
        step(s_t += 1 / fps);
        outlines_hold(false);
        CHECK(failures == before, "return %d, mood %d to %d, tool %d, %.0f fps, eyes %s", k, mood[0], mood[1], s_host.tool, fps, s_paced ? "as on the knob" : "every frame");
        for (int i = 0; i < 20; i++) step(s_t += 1 / 60.0);
    }
    s_paced = false;
    s_host = s_place[0];
    printf("eyes: %d frames of eyes beside the ring and the icon equal a full redraw\n", s_ahead - seen);
    drift_home();
}

/* Prints, checks nothing: test_poses, test_pose_covered and test_scenes hold the limits. The ten exits from Weather to Comet of build d3e7785d: Waiting arrives in the frame that opens the page, 45 ms before the first one that shows it, and once about 0.1 s earlier. */
static void exits(int visits)
{
    const scene_t sc = {"exit", BOT_IDLE, BOT_WAITING, false, true};
    slot_t slot[BEATS];
    scene_places();
    s_opening = 0.045;
    for (int j = 0; j < visits; j++) {
        int n, most = 0, at = 0, peak = 0, sent = 0;
        double worst = 0, all = 0;
        scene_reset(&sc);
        s_t += 0.0271 * j;
        if (j == 2) {
            bot_set_mood(&s_bot, BOT_WAITING, s_t);
            for (int i = 0; i < 4; i++) step(s_t += 0.016);
        }
        scene_return(&sc, getenv("LATE_S") ? atof(getenv("LATE_S")) : 0, 0.2, PAINT_MS, slot, &n);
        for (int i = 0; i < n; i++) {
            all += slot[i].ms;
            if (slot[i].ms > worst) worst = slot[i].ms, at = i;
            if (slot[i].b.drawn > most) most = slot[i].b.drawn, peak = i;
            if (slot[i].b.sent > sent) sent = slot[i].b.sent;
        }
        printf("exit %d: at most %6d px through LVGL (frame %d), %6d sent; gap mean %.2f, worst %.2f ms in frame %d\n", j + 1, most, slot[peak].n, sent, all / n, worst, slot[at].n);
    }
    s_opening = 0.085;
    printf("exits: a diagnostic, nothing is checked here\n");
}

/* Comet takes and leaves its pose for text in a return: before the page opens, while the first rows are drawn, under the iris, beside its widest ring and at its end. */
static void test_poses(void)
{
    static const bot_mood_t MOOD[][2] = {{BOT_IDLE, BOT_WAITING}, {BOT_IDLE, BOT_WORKING}, {BOT_IDLE, BOT_ERROR}, {BOT_IDLE, BOT_DONE}, {BOT_WAITING, BOT_IDLE},
                                         {BOT_WORKING, BOT_IDLE}, {BOT_ERROR, BOT_IDLE}, {BOT_SLEEPY, BOT_WAITING}, {BOT_WORKING, BOT_SLEEPY}};
    static const double FPS[] = {60, 50, 45, 40, 26};
    static const int OFF[][2] = {{0, 0}, {4, 4}, {-4, 2}, {2, -4}};
    int seen = s_ahead, came = 0, left = 0, early = 0, missed = 0, most = 0, gone = 0, most_painted = 0;
    scene_places();
    for (int k = 0; k < 270 && failures < 20; k++) {
        const bot_mood_t *mood = MOOD[k % 9];
        const double fps = FPS[k / 9 % 5], late = -0.12 + 0.03 * (k * 7 % 18);
        const int before = failures;
        bool changed = false, shown = false;
        scene_t sc = {"pose", mood[0], mood[1], false, true};
        lv_obj_set_style_translate_x(s_page, OFF[k / 5 % 4][0], 0);
        lv_obj_set_style_translate_y(s_page, OFF[k / 5 % 4][1], 0);
        scene_reset(&sc);
        s_t += 0.0137 * k;
        if (late < 0) {
            bot_set_mood(&s_bot, mood[1], s_t);
            changed = true;
            for (double end = s_t - late; s_t < end;) step(s_t += 1 / 60.0);
        }
        double t0 = s_t += 1 / 60.0;
        page_go(&s_nav, -1, t0);
        for (int i = 0; i == 0 || page_fx_wipe_start(); i++) {
            s_t = t0 + i / fps;
            if (!changed && s_t >= t0 + late) bot_set_mood(&s_bot, mood[1], s_t), changed = true;
            bool was = i ? line_shown(0) : shown, skip = k % 3 == 1 && i % 4 == 2;
            s_no_refresh = skip;
            step(s_t);
            s_no_refresh = false;
            bool is = line_shown(0);
            if (i && is != was) {
                came += is, left += !is, missed += skip;
                early += iris_radius(s_t - t0) < 30;
            }
            if (skip) continue;
            ahead("a pose change");
            if (s_new_px > most && k % 3 != 1 && fps > 30) most = s_new_px;
            if (s_painted > most_painted) most_painted = s_painted;
            if (i > BANDS + 6 && !is && s_new_px > gone) gone = s_new_px;
        }
        step(s_t += 1 / fps);
        int at, n = panel_diff(&at);
        CHECK(!n, "%d px of the panel are not the page's after the reveal, first %d,%d", n, at % W, at / W);
        CHECK(failures == before, "return %d at %.0f fps from mood %d to %d, %.0f ms after the page", k, fps, mood[0], mood[1], late * 1000);
    }
    printf("poses: %d frames equal a full redraw; text came %d times and left %d, %d in the first rows, %d in a missed refresh; at most %d px through LVGL, %d once text has left, %d painted\n",
           s_ahead - seen, came, left, early, missed, most, gone, most_painted);
    CHECK(came > 60 && left > 40 && early > 5 && missed > 5, "the pose changes in the reveal: %d and %d times, %d early, %d missed", came, left, early, missed);
    CHECK(most <= 47000 && gone <= 2500 && most_painted <= 56000, "LVGL draws %d px in the frame of a pose change, %d after text has left, %d painted", most, gone, most_painted);
    drift_home();
}

/* The third of those exits: the pose changes when only the first rows are drawn and the circle is a few pixels wide. */
static void test_pose_covered(void)
{
    const scene_t sc = {"covered", BOT_IDLE, BOT_WAITING, false, true};
    int most = 0, hits = 0;
    scene_places();
    for (int lead = 2; lead < 12; lead++) {
        bool covered = false;
        scene_reset(&sc);
        bot_set_mood(&s_bot, BOT_WAITING, s_t);
        for (int i = 0; i < lead; i++) step(s_t += 1 / 60.0);
        double t0 = s_t += 1 / 60.0;
        page_go(&s_nav, -1, t0);
        for (int i = 0; i < 6; i++) {
            bool was = line_shown(0);
            step(s_t = t0 + i / 60.0);
            covered |= i && !was && line_shown(0);
            if (covered && s_new_px > most) most = s_new_px;
            ahead("a pose change under the old page");
        }
        hits += covered;
        for (int i = 0; i < 40; i++) step(s_t += 1 / 60.0);
        CHECK(!glass_diff(), "a pose change under the old page ends on the whole page");
    }
    printf("poses: %d changes in the first rows, then at most %d px through LVGL in a frame\n", hits, most);
    CHECK(hits > 2 && most <= 38000, "%d pose changes in the first rows, LVGL then draws %d px", hits, most);
}

#undef lv_draw_label_iterate_characters
void lv_draw_label_iterate_characters(lv_draw_task_t *t, const lv_draw_label_dsc_t *d, const lv_area_t *at, lv_draw_glyph_cb_t cb);

/* run.sh gives bot_face.c this in place of LVGL's function, which LVGL itself still calls: one call a line of the letters Comet keeps. */
void face_letters(lv_draw_task_t *t, const lv_draw_label_dsc_t *d, const lv_area_t *at, lv_draw_glyph_cb_t cb)
{
    if (d->text == lv_label_get_text(line(0))) {
        char now[sizeof s_built];
        snprintf(now, sizeof now, "%s\n%s", d->text, lv_label_get_text(line(1)));
        s_builds++;
        s_rebuilds += !strcmp(now, s_built);
        strcpy(s_built, now);
    }
    lv_draw_label_iterate_characters(t, d, at, cb);
}

/* A status that comes after the last band, as in the slow exits of 2027-01-01 (119 and 100 px): Comet paints its letters with the face, LVGL draws none. */
static void test_late_status(void)
{
    static const struct { bot_mood_t from, to; } MOOD[] = {{BOT_IDLE, BOT_WAITING}, {BOT_IDLE, BOT_WORKING}, {BOT_IDLE, BOT_ERROR}, {BOT_WORKING, BOT_WAITING}, {BOT_WAITING, BOT_WORKING}, {BOT_WORKING, BOT_WORKING}};
    static const char *const PLACE[] = {"cinder", "Display transitions", "AV To Wa", "\xE6\xBC\xA2"};
    static const int OFF[][2] = {{0, 0}, {4, 4}, {-4, 2}, {2, -4}};
    enum { PLACES = sizeof PLACE / sizeof *PLACE };
    int seen = s_ahead, came = 0, by_lvgl = 0, most = 0, least = W * H, small = 0, early[2] = {0}, within[2] = {0};
    s_rebuilds = 0;
    for (int k = 0; k < 288 && failures < 20; k++) {
        const int place = k / 6 % PLACES, before = failures;
        const bool poor = k % 11 == 10, direct = place != PLACES - 1 && !poor;
        scene_t sc = {"late status", MOOD[k % 6].from, MOOD[k % 6].to, false, true};
        scene_places();
        if (poor) {
            to_style(BOT_STYLE_CLASSIC);
            s_fail_from = 20000;
            to_style(BOT_STYLE_COMET);
            s_fail_from = -1;
        }
        scene_reset(&sc);
        lv_obj_set_style_translate_x(s_page, OFF[k / 3 % 4][0], 0);
        lv_obj_set_style_translate_y(s_page, OFF[k / 3 % 4][1], 0);
        for (int i = 0; i < 2; i++) step(s_t += 1 / 60.0);
        s_t += 0.0137 * k;
        double t0 = s_t += 1 / 60.0, late = 0.02 + 0.015 * (k * 7 % 17);
        bool changed = false;
        char was[2][BOT_MSG_MAX];
        s_built[0] = 0;
        page_go(&s_nav, -1, t0);
        for (int i = 0; i == 0 || page_fx_wipe_start(); i++) {
            s_t = t0 + i / 60.0;
            if (!changed && s_t >= t0 + late) {
                bot_set_mood(&s_bot, sc.to, s_t), changed = true;
                snprintf(s_host.text, sizeof s_host.text, "%s", PLACE[place]);
            }
            bool shown = line_shown(0);
            for (int j = 0; j < 2; j++) snprintf(was[j], sizeof was[j], "%s", lv_label_get_text(line(j)));
            const int built = s_builds;
            step(s_t);
            bool fresh = line_shown(0) && (!shown || strcmp(was[0], lv_label_get_text(line(0))) || strcmp(was[1], lv_label_get_text(line(1))));
            (fresh ? within : early)[sc.from != BOT_IDLE] += s_builds - built;
            ahead("a late status");
            if (!fresh || i <= BANDS + 1) continue;
            came += direct, by_lvgl += !direct, small += direct && iris_radius(s_t - t0) < 150;
            if (direct && s_new_px > most) most = s_new_px;
            if (!direct && s_new_px < least) least = s_new_px;
        }
        step(s_t += 1 / 60.0);
        int at, n = panel_diff(&at);
        CHECK(!n, "%d px of the panel are not the page's after a late status, first %d,%d", n, at % W, at / W);
        CHECK(failures == before, "return %d from mood %d to %d, %.0f ms after the page, place %d%s", k, sc.from, sc.to, late * 1000, place, poor ? ", no memory for letters" : "");
        if (poor) to_style(BOT_STYLE_CLASSIC), to_style(BOT_STYLE_COMET);
    }
    for (int k = 0; k < 6; k++) {
        const scene_t sc = {"swiped away", BOT_IDLE, BOT_WAITING, false, true};
        scene_places();
        scene_reset(&sc);
        double t0 = s_t += 1 / 60.0;
        page_go(&s_nav, -1, t0);
        bool gone = false;
        s_built[0] = 0;
        for (int i = 0; i == 0 || page_fx_wipe_start(); i++) {
            s_t = t0 + i / 60.0;
            if (i == k) bot_set_mood(&s_bot, BOT_WAITING, s_t);
            bool shown = gone || line_shown(0);
            s_no_refresh = !gone;
            step(s_t);
            s_no_refresh = false;
            if (gone || shown || !line_shown(0)) {
                if (!gone) lv_refr_now(s_disp);
                continue;
            }
            bot_face_swipe(1, s_t);
            gone = true;
        }
        CHECK(gone, "a swipe between a status and its refresh");
        for (int i = 0; i < 120; i++) step(s_t += 1 / 60.0);
        CHECK(!glass_diff(), "a swipe with letters still to paint ends on the whole page");
        to_style(BOT_STYLE_COMET);
    }
    for (int k = 0; k < 6; k++) {
        const scene_t sc = {"a label after one the font lacks", BOT_WORKING, BOT_WORKING, false, true};
        int refused = 0, painted = 0;
        scene_places();
        scene_reset(&sc);
        double t0 = s_t += 1 / 60.0;
        page_go(&s_nav, -1, t0);
        s_built[0] = 0;
        for (int i = 0; i == 0 || page_fx_wipe_start(); i++) {
            s_t = t0 + i / 60.0;
            if (i == BANDS + 2 + k) snprintf(s_host.text, sizeof s_host.text, "%s", PLACE[PLACES - 1]);
            if (i == BANDS + 6 + k) snprintf(s_host.text, sizeof s_host.text, "%s", PLACE[0]);
            char old[BOT_MSG_MAX];
            snprintf(old, sizeof old, "%s", lv_label_get_text(line(1)));
            step(s_t);
            ahead("a label after one the font lacks");
            if (i <= BANDS + 1 || !strcmp(old, lv_label_get_text(line(1)))) continue;
            if (strstr(lv_label_get_text(line(1)), PLACE[PLACES - 1])) refused += s_new_px > 2500;
            else painted += s_new_px <= 2500;
        }
        CHECK(refused == 1 && painted == 1, "a label the font lacks, then one it has: %d by LVGL, %d painted", refused, painted);
        for (int i = 0; i < 20; i++) step(s_t += 1 / 60.0);
    }
    printf("late status: %d frames equal a full redraw; %d texts painted, %d of them under 150 px, at most %d px through LVGL with them; %d by LVGL, at least %d px\n", s_ahead - seen, came, small, most, by_lvgl, least);
    CHECK(came > 60 && small > 20 && most <= 2500, "%d late texts painted, %d under 150 px, LVGL draws %d px with them", came, small, most);
    printf("late status: letters built before / in the frame that shows them: %d / %d after no text, %d / %d after another text; %d built again for the same text\n", early[0], within[0], early[1], within[1], s_rebuilds);
    CHECK(early[0] > 100 && !s_rebuilds, "letters built %d times before a status, %d times again for the same text", early[0], s_rebuilds);
    CHECK(by_lvgl > 20 && least > 5000, "%d late texts left to LVGL, which draws %d px", by_lvgl, least);
    scene_places();
    drift_home();
}

/* Sol's status fades beside the widest ring, as in the exits of 2027-01-02 (26 ms of drawing at 238 px with it, 17 without): Sol paints it with its face, LVGL draws none. */
static void test_sol_status(void)
{
    static const struct { bot_mood_t from, to; } MOOD[] = {{BOT_IDLE, BOT_WORKING}, {BOT_IDLE, BOT_WAITING}, {BOT_IDLE, BOT_ERROR}, {BOT_WORKING, BOT_IDLE},
                                                           {BOT_WAITING, BOT_WORKING}, {BOT_WORKING, BOT_WORKING}, {BOT_SLEEPY, BOT_WORKING}};
    static const char *const PLACE[] = {"cinder", "Display transitions", "AV To Wa", "\xE6\xBC\xA2"};
    static const int OFF[][2] = {{0, 0}, {4, 4}, {-4, 2}, {2, -4}};
    static const double FPS[] = {60, 50, 40, 26};
    typedef enum { END_WHOLE, END_BACK, END_OFFLINE, END_PUSH, END_SKIP, END_SWIPE, ENDS } end_t;
    enum { PLACES = sizeof PLACE / sizeof *PLACE, MOODS_N = sizeof MOOD / sizeof *MOOD };
    int seen = s_ahead, faded = 0, wide = 0, most = 0, painted = 0, by_lvgl = 0, least = W * H, cut[ENDS] = {0}, swiped[BOT_STYLES] = {0};
    for (int k = 0; k < 672 && failures < 20; k++) {
        const int place = k / MOODS_N % PLACES, before = failures;
        const end_t end = k % 2 ? (end_t)(k / 2 % ENDS) : END_WHOLE;
        const double fps = FPS[k / 3 % 4], late = k % 5 ? 0.015 * (k * 7 % 17) : 0;
        const bool poor = k % 11 == 10;
        scene_t sc = {"status", MOOD[k % MOODS_N].from, MOOD[k % MOODS_N].to, false, true};
        scene_places();
        if (poor) {
            to_style(BOT_STYLE_CLASSIC);
            s_fail_from = 20000;
            to_style(BOT_STYLE_SOL);
            s_fail_from = -1;
        }
        scene_reset(&sc);
        lv_obj_set_style_translate_x(s_page, OFF[k / 3 % 4][0], 0);
        lv_obj_set_style_translate_y(s_page, OFF[k / 3 % 4][1], 0);
        for (int i = 0; i < 2; i++) step(s_t += 1 / 60.0);
        s_t += 0.0137 * k;
        double t0 = s_t += 1 / 60.0;
        bool changed = false, gone = false;
        page_go(&s_nav, -1, t0);
        for (int i = 0; i == 0 || page_fx_wipe_start(); i++) {
            s_t = t0 + i / fps;
            if (!changed && s_t >= t0 + late) {
                bot_set_mood(&s_bot, sc.to, s_t), changed = true;
                snprintf(s_host.text, sizeof s_host.text, "%s", PLACE[place]);
            }
            const lv_opa_t was = line_shown(0) ? lv_obj_get_style_text_opa(line(0), 0) : 0;
            const bool now = !gone && s_t - t0 > 0.3, skip = end == END_SKIP && i % 3 == 2;
            if (now && end == END_OFFLINE) s_offline = gone = true, cut[end]++;
            if (now && end == END_PUSH) bot_push(&s_bot, s_t), bot_face_push(s_t), gone = true, cut[end]++;
            s_no_refresh = skip || (now && end == END_SWIPE);
            step(s_t);
            s_no_refresh = false;
            if (skip) {
                cut[end]++;
                continue;
            }
            if (now && end == END_SWIPE) {
                bot_face_swipe(k / ENDS / 2 % 2 ? 1 : 2, s_t), gone = true, cut[end]++, swiped[bot_face_style()]++;
                continue;
            }
            if (now && end == END_BACK) {
                page_go(&s_nav, 1, s_t += 1 / fps);
                step(s_t);
                page_go(&s_nav, -1, s_t += 0.12);
                t0 = s_t, i = -1, gone = true, cut[end]++;
                continue;
            }
            ahead("Sol's status");
            if (gone || bot_face_style() != BOT_STYLE_SOL || i <= BANDS + 4 || fps < 40) continue;
            const lv_opa_t is = line_shown(0) ? lv_obj_get_style_text_opa(line(0), 0) : 0;
            if (is == was) continue;
            if (place == PLACES - 1 && is && is > was) {
                by_lvgl++;
                if (s_new_px < least) least = s_new_px;
                continue;
            }
            if (place == PLACES - 1) continue;
            faded++, wide += iris_radius(s_t - t0) >= 230;
            if (s_new_px > most) most = s_new_px;
            if (s_painted > painted) painted = s_painted;
        }
        step(s_t += 1 / fps);
        int at, n = panel_diff(&at);
        CHECK(!n, "%d px of the panel are not the page's after Sol's status, first %d,%d", n, at % W, at / W);
        CHECK(failures == before, "return %d from mood %d to %d at %.0f fps, %.0f ms after the page, place %d, end %d%s", k, sc.from, sc.to, fps, late * 1000, place, end, poor ? ", no cache" : "");
        s_offline = false;
        if (poor || bot_face_style() != BOT_STYLE_SOL) to_style(BOT_STYLE_CLASSIC), to_style(BOT_STYLE_SOL);
        bot_face_leave();
    }
    printf("Sol's status: %d frames equal a full redraw; %d frames of a fade, %d of them from 230 px on, at most %d px through LVGL with them and %d painted; %d by LVGL, at least %d px\n",
           s_ahead - seen, faded, wide, most, painted, by_lvgl, least);
    CHECK(faded > 200 && wide > 100 && most <= 500 && painted <= 40000, "%d frames of a fade, %d beside the widest ring: LVGL draws %d px, Sol %d", faded, wide, most, painted);
    CHECK(by_lvgl > 20 && least > 5000, "%d frames of a text the font lacks left to LVGL, which draws %d px", by_lvgl, least);
    for (int i = END_BACK; i < ENDS; i++) CHECK(cut[i] > 10, "%d returns cut short in way %d", cut[i], i);
    printf("Sol's status: swiped away in the fade to Classic %d times, to Comet %d\n", swiped[BOT_STYLE_CLASSIC], swiped[BOT_STYLE_COMET]);
    CHECK(swiped[BOT_STYLE_CLASSIC] > 10 && swiped[BOT_STYLE_COMET] > 10, "Sol swiped away to Classic %d times, to Comet %d", swiped[BOT_STYLE_CLASSIC], swiped[BOT_STYLE_COMET]);
    scene_places();
    drift_home();
}

typedef enum { OVER_JOIN, OVER_NAME, OVER_MUSIC, OVERS } over_t;

/* Something comes over the face, which then paints nothing itself, while a pose change still holds back what the old page covers. The headphones also take the text, so LVGL draws that pose change as one box. iris_fx keeps 20 areas for later and joins the rest into the last one. */
static void test_pose_overlays(void)
{
    static const bot_mood_t MOOD[][2] = {{BOT_IDLE, BOT_WAITING}, {BOT_IDLE, BOT_WORKING}, {BOT_IDLE, BOT_ERROR}, {BOT_WAITING, BOT_IDLE}, {BOT_WORKING, BOT_IDLE}, {BOT_ERROR, BOT_IDLE}};
    static const char *const OVER[] = {"the join label", "a swipe's name", "the headphones"};
    static const double FPS[] = {60, 50, 40};
    struct { int px, areas, asked, hits; double ms; } most[OVERS] = {0};
    int seen = s_ahead;
    scene_places();
    for (int k = 0; k < 648 && failures < 20; k++) {
        const bot_mood_t *mood = MOOD[k % 6];
        const over_t over = (over_t)(k / 6 % OVERS);
        const int after = 1 + k / 18 % 6, before = failures;
        const double fps = FPS[k / 108 % 3], late = 0.05 * (k / 108);
        scene_t sc = {"overlay", mood[0], mood[1], false, true};
        scene_reset(&sc);
        s_t += 0.0137 * k;
        double t0 = s_t += 1 / 60.0;
        page_go(&s_nav, -1, t0);
        bool changed = false;
        int at = -1;
        for (int i = 0; i == 0 || page_fx_wipe_start(); i++) {
            s_t = t0 + i / fps;
            if (!changed && s_t >= t0 + late) bot_set_mood(&s_bot, mood[1], s_t), changed = true;
            if (at >= 0 && i == at + after) {
                if (over == OVER_JOIN) join_view_show(JOIN_NOT_PAIRED, "123456");
                if (over == OVER_NAME) bot_face_swipe(BOT_STYLES, s_t);
                if (over == OVER_MUSIC) CHECK(music_view_start(s_t), "headphones");
            }
            bool was = line_shown(0);
            step(s_t);
            if (i && at < 0 && line_shown(0) != was) at = i;
            if (at >= 0 && i >= at + after && i < at + after + 3) {
                double ms = AREA_MS * s_lv_areas + 0.245e-3 * s_new_px;
                most[over].hits++;
                if (s_new_px > most[over].px) most[over].px = s_new_px;
                if (s_lv_areas > most[over].areas) most[over].areas = s_lv_areas;
                if (s_asked_areas > most[over].asked) most[over].asked = s_asked_areas;
                if (ms > most[over].ms) most[over].ms = ms;
            }
            ahead(OVER[over]);
        }
        step(s_t += 1 / fps);
        int bad, n = panel_diff(&bad);
        CHECK(!n, "%d px of the panel are not the page's under %s, first %d,%d", n, OVER[over], bad % W, bad / W);
        CHECK(failures == before, "return %d, mood %d to %d, %s %d frames later", k, mood[0], mood[1], OVER[over], after);
        join_view_show(JOIN_NONE, "");
        music_view_stop();
        bot_face_leave();
    }
    for (int i = 0; i < OVERS; i++) {
        printf("overlays: %s after a pose change: at most %d px in %d areas, %d asked for, %.1f ms by the model, %d frames\n", OVER[i], most[i].px, most[i].areas, most[i].asked, most[i].ms, most[i].hits);
        CHECK(most[i].hits > 300 && most[i].px <= (i == OVER_MUSIC ? 165000 : 80000) && most[i].asked <= 20 && most[i].ms <= 48, "%s after a pose change: %d px, %d areas asked for, %.1f ms, %d frames",
              OVER[i], most[i].px, most[i].asked, most[i].ms, most[i].hits);
    }
    printf("overlays: %d frames equal a full redraw\n", s_ahead - seen);
    drift_home();
}

static void test_scenes(void)
{
    static const struct { int drawn, busy, late; double ms; } MOST[] = {[BOT_STYLE_CLASSIC] = {500, 70000, 0, 40}, [BOT_STYLE_SOL] = {500, 47000, 0, 28}, [BOT_STYLE_COMET] = {2500, 56000, 0, 34}};
    bot_style_t style = bot_face_style();
    scene_places();
    for (int c = 0; c < SCENES_N; c++) {
        const scene_t *sc = &SCENES[c];
        if (sc->pose && style == BOT_STYLE_CLASSIC) continue;
        const bool leaves = sc->to == BOT_IDLE;
        slot_t slot[BEATS];
        int most = 0, busy = 0, hidden = 0, labels = 0, whole = 0, late = 0, n;
        double worst = 0;
        for (int j = 0; j < 21; j++) {
            double ms = scene_run(sc, j, 21, 0.15, slot, &n);
            late += ms > 40;
            worst = fmax(worst, ms);
            for (int i = 0; i < n; i++) {
                labels += slot[i].labels;
                whole += slot[i].labels && slot[i].whole;
                if (slot[i].n > BANDS + 2 && slot[i].b.drawn > most) most = slot[i].b.drawn;
                if (slot[i].open < COMET_ORBIT_IN - 20 && slot[i].b.painted > hidden) hidden = slot[i].b.painted;
                if (slot[i].open < COMET_ORBIT_IN - 20 && slot[i].b.drawn + slot[i].b.painted > busy) busy = slot[i].b.drawn + slot[i].b.painted;
            }
        }
        printf("scene %s, %s: %.1f ms at worst, %d late, at most %d px drawn after the bands and %d drawn or painted (%d painted) before the orbit, %d labels, %d in one piece\n", bot_style_name(style), sc->name, worst, late, most, busy, hidden, labels, whole);
        CHECK(style == BOT_STYLE_CLASSIC || !labels, "%s draws %d labels nobody sees (%s)", bot_style_name(style), labels, sc->name);
        CHECK(!whole, "%d labels drawn and shown in one frame (%s)", whole, sc->name);
        CHECK(most <= (leaves ? 2500 : MOST[style].drawn), "%s, %s: LVGL draws %d px in a frame", bot_style_name(style), sc->name, most);
        CHECK(style != BOT_STYLE_COMET || (hidden <= 31000 && (sc->to != BOT_WORKING || busy <= (sc->pose ? 51000 : 47000))), "Comet, %s: %d px in the frame of a new status, %d painted at once before the orbit shows", sc->name, busy, hidden);
        CHECK(busy <= (style == BOT_STYLE_SOL && sc->from == BOT_IDLE ? 51000 : MOST[style].busy), "%s, %s: %d px drawn or painted in one early frame", bot_style_name(style), sc->name, busy);
        CHECK(worst <= MOST[style].ms && late <= MOST[style].late, "%s, %s: %.1f ms at worst, %d returns over 40 ms", bot_style_name(style), sc->name, worst, late);
    }
    drift_home();
}

static void test_phases(void)
{
    bot_set_mood(&s_bot, BOT_WORKING, s_t);
    for (int k = 0; k < 6; k++) {
        s_t += 0.61;
        test_scenes();
    }
}

static void test_late_label(void)
{
    bot_style_t style = bot_face_style();
    to_style(BOT_STYLE_CLASSIC);
    s_host = s_place[0];
    bot_set_mood(&s_bot, BOT_WAITING, s_t);
    outline_wait();
    for (int i = 0; i < 90; i++) step(s_t += 1 / 60.0);
    to_style(style);
    bot_set_mood(&s_bot, BOT_WORKING, s_t);
    s_labels = 0;
    outline_wait();
    for (int i = 0; i < 90; i++) step(s_t += 1 / 60.0);
    CHECK(!s_labels, "%s: Classic's label is drawn while hidden", bot_style_name(style));
    to_style(BOT_STYLE_CLASSIC);
    step(s_t += 1 / 60.0);
    CHECK(s_labels > 0, "Classic's label is drawn on the swipe back");
    same("Classic after a mood change it did not see", s_t);
    memcpy(s_keep, s_fb, sizeof s_keep);
    s_host = s_place[1];
    step(s_t);
    s_host = s_place[0];
    step(s_t);
    CHECK(!memcmp(s_keep, s_fb, sizeof s_keep), "the label of the swipe back is the current one");
    to_style(style);
    run_for(0.2, "back after Classic");
}

static void sweep_beats(int starts)
{
    static const int FPS[] = {60, 50, 45, 40};
    static beat_t b[BEATS];
    bot_set_mood(&s_bot, BOT_WORKING, s_t);
    for (int i = 0; i < 120; i++) step(s_t += 1 / 60.0);
    settle(s_t);
    for (int k = 0; k < 4; k++) {
        beat_t most = {0};
        int wire = 0;
        for (int j = 0; j < starts; j++) {
            beats(1, FPS[k], b);
            for (int i = 0; i < j % 60; i++) step(s_t += 1 / 60.0);
            int n = beats(-1, FPS[k], b);
            for (int i = 0; i < n - 2; i++) {
                if (b[i].drawn > most.drawn) most.drawn = b[i].drawn, most.open = b[i].open;
                if (b[i].painted > most.painted) most.painted = b[i].painted;
                if (b[i].sent + b[i].sends * IRIS_SEND_PX > wire) wire = b[i].sent + b[i].sends * IRIS_SEND_PX;
                if (b[i].sent > most.sent) most.sent = b[i].sent;
                if (b[i].sends > most.sends) most.sends = b[i].sends;
            }
            for (int i = 0; i < 20; i++) step(s_t += 1 / 60.0);
        }
        printf("sweep %s at %d fps, %d returns: at most %d px drawn (open %d), %d painted, %d px sent, %d transfers, %d px with transfers in a frame\n", bot_style_name(bot_face_style()),
               FPS[k], starts, most.drawn, most.open, most.painted, most.sent, most.sends, wire);
    }
}

static void test_drift_waits(void)
{
    static beat_t b[BEATS];
    beats(1, 60, b);
    for (int i = 0; i < 40; i++) step(s_t += 1 / 60.0);
    s_drift.t = WX_SHIFT_S - 0.2;
    int drifts = s_drifts, last = beats(-1, 60, b) - 2;
    CHECK(s_drifts == drifts, "no drift step in a reveal");
    for (int i = 0; i < last; i++) CHECK(b[i].drawn < 2 * BAND_PX + 20000, "frame %d draws %d px", i, b[i].drawn);
    for (int i = 0; i < 30; i++) step(s_t += 1 / 60.0);
    CHECK(s_drifts == drifts + 1, "the drift step comes after the reveal");
    CHECK(!glass_diff(), "and moves the whole face");
    s_drift = (wx_shift_t){0};
    lv_obj_set_style_translate_x(s_page, 0, 0);
    lv_obj_set_style_translate_y(s_page, 0, 0);
    step(s_t += 1 / 60.0);
}

static int face_px(uint32_t rgb)
{
    int n = 0;
    uint16_t c = lv_color_to_u16(lv_color_hex(rgb));
    for (int y = 100; y < 300; y++)
        for (int x = 110; x < 362; x++) n += s_fb[y * W + x] == c;
    return n;
}

static void test_reveal(const char *dir)
{
    static const int FPS[] = {60, 50, 45, 40};
    uint32_t eye = bot_face_style() == BOT_STYLE_SOL ? 0x451B12 : 0xEEEAFF;
    bot_set_mood(&s_bot, BOT_WORKING, s_t);
    run_for(1, "before the reveals");
    for (int k = 0; k < 4; k++) {
        int steps = s_steps;
        reveal(1, FPS[k], 0, "leave", NULL);
        CHECK(s_steps == steps, "a hidden face is not stepped (%d)", s_steps - steps);
        run_for(0.4, "away");
        CHECK(s_steps == steps, "nor while away (%d)", s_steps - steps);
        reveal(-1, FPS[k], 0, "return", k ? NULL : dir);
        run_for(0.4, "home");
    }
    reveal(1, 60, 0, "leave", NULL);
    s_t += 5;
    double t0 = s_t;
    page_go(&s_nav, -1, t0);
    int part = 0;
    for (int i = 0; i / 60.0 < 0.3; i++) step(s_t = t0 + i / 60.0);
    part = face_px(eye);
    for (int i = 18; i < 60; i++) step(s_t = t0 + i / 60.0);
    printf("lids: %d eye px at 283 ms, %d open\n", part, face_px(eye));
    CHECK(part < face_px(eye) * 92 / 100, "the lids are still opening at 283 ms (%d of %d px)", part, face_px(eye));
    reveal(1, 60, 0.2, "cut leave", NULL);
    reveal(-1, 60, 0, "reversal", NULL);
    reveal(1, 60, 0, "leave", NULL);
    reveal(-1, 60, 0.2, "cut return", NULL);
    bot_face_swipe(1, s_t);
    while (page_fx_wipe_start()) step(s_t += 1 / 60.0);
    CHECK(!glass_diff(), "a swipe during the reveal ends on the new face alone");
    bot_face_swipe(-1, s_t);
    run_for(0.2, "back");
    reveal(1, 60, 0, "leave", NULL);
    reveal(-1, 60, 0.2, "cut return", NULL);
    page_fx_pause();
    s_t += 1;
    step(s_t);
    same("the OTA cancel", s_t);
    CHECK(!page_fx_wipe_start(), "nothing of the reveal is left");
    bot_sleep(&s_bot, s_t);
    run_for(1.5, "asleep");
    reveal(1, 60, 0, "leave asleep", NULL);
    reveal(-1, 60, 0, "return asleep", NULL);
    CHECK(s_bot.asleep, "the reveal does not wake it");
    bot_wake(&s_bot, s_t);
}

static uint32_t ink_of(int i)
{
    lv_color_t c = lv_obj_get_style_text_color(line(i), 0);
    return (uint32_t)(c.red << 16 | c.green << 8 | c.blue);
}

static void inks(const char *what, uint32_t top, uint32_t sub)
{
    CHECK(line_shown(0) && ink_of(0) == top && ink_of(1) == sub, "%s, %s: text %d in %06x and %06x, not %06x and %06x", bot_style_name(bot_face_style()),
          what, line_shown(0), (unsigned)ink_of(0), (unsigned)ink_of(1), (unsigned)top, (unsigned)sub);
}

static void test_ink(void)
{
    bot_style_t style = bot_face_style();
    bool comet = style == BOT_STYLE_COMET;
    uint32_t top = comet ? 0xFFFDF4 : 0x451B12, sub = comet ? 0xFFE490 : 0x451B12, error = comet ? 0xFF886A : 0x451B12;
    bot_set_mood(&s_bot, BOT_WORKING, s_t);
    run_for(1, "working");
    inks("working", top, sub);
    for (int dir = -1; dir <= 1; dir += 2) {
        bot_set_mood(&s_bot, BOT_IDLE, s_t);
        run_for(1.5, "idle");
        CHECK(!line_shown(0), "idle has no text");
        for (int i = 0; i < BOT_STYLES; i++) {
            bot_face_swipe(dir, s_t);
            run_for(0.2, "an idle tour");
        }
        CHECK(bot_face_style() == style, "a lap ends on the same face");
        bot_set_mood(&s_bot, BOT_WORKING, s_t);
        run_for(2.5, "working after the tour");
        inks("working after an idle tour", top, sub);
    }
    bot_set_mood(&s_bot, BOT_ERROR, s_t);
    run_for(1.5, "error");
    inks("error", top, error);
    bot_face_swipe(1, s_t);
    bot_face_swipe(-1, s_t);
    run_for(0.5, "error on new labels");
    inks("error on new labels", top, error);
    wxm_moment_t m;
    CHECK(wxm_print_moment(WXM_PRINT_ATTENTION, false, "Printer needs you", &m) && moment_view_start(&m, s_t), "attention");
    CHECK(moment_begins(&m), "and it plays");
    run_for(1.5, "attention");
    inks("the printer alert", top, comet ? 0xFFFDF4 : 0x451B12);
    moment_view_stop();
    bot_set_mood(&s_bot, BOT_IDLE, s_t);
    run_for(1.5, "idle again");
}

static lv_obj_t *s_join[2];

static void plate(const char *what, bool on)
{
    for (int i = 0; i < 2; i++) {
        int opa = lv_obj_get_style_bg_opa(s_join[i], 0);
        CHECK(opa == (on ? LV_OPA_80 : LV_OPA_TRANSP), "%s, %s: line %d has plate %d", bot_style_name(bot_face_style()), what, i, opa);
    }
}

static void test_plate(void)
{
    bot_style_t style = bot_face_style();
    static uint16_t other[W * H];
    bot_set_mood(&s_bot, BOT_IDLE, s_t);
    join_view_show(JOIN_CANT_JOIN, "Office");
    CHECK(!strcmp(lv_label_get_text(s_join[0]), "Can't join") && !strcmp(lv_label_get_text(s_join[1]), "Office"), "the join label's lines");
    to_style(BOT_STYLE_CLASSIC);
    run_for(0.1, "Classic");
    plate("at home", false);
    show_page(1);
    run_for(0.1, "another page");
    plate("on another page", false);
    memcpy(other, s_fb, sizeof other);
    show_page(0);
    to_style(style);
    run_for(0.1, "home");
    plate("at home", true);
    show_page(1);
    step(s_t += 1 / 60.0);
    plate("on another page", false);
    same("on another page", s_t);
    int n = 0;
    for (int i = 0; i < W * H; i++) n += other[i] != s_fb[i];
    CHECK(!n, "%s changes %d px of another page", bot_style_name(style), n);
    show_page(0);
    step(s_t += 1 / 60.0);
    plate("back home", true);
    same("back home", s_t);
    reveal(1, 60, 0, "leave with a join label", NULL);
    plate("after the iris left", false);
    reveal(-1, 60, 0, "return with a join label", NULL);
    plate("after the iris returned", true);
    lv_obj_add_flag(s_page, LV_OBJ_FLAG_HIDDEN);
    bot_face_tick(s_t, true);
    plate("under the OTA face", false);
    lv_obj_remove_flag(s_page, LV_OBJ_FLAG_HIDDEN);
    step(s_t += 1 / 60.0);
    plate("after the OTA face", true);
    join_view_show(JOIN_NONE, "");
    run_for(0.1, "joined");
}

static double eye_mid(void)
{
    double sum = 0, n = 0;
    uint16_t c = lv_color_to_u16(lv_color_hex(0xEEEAFF));
    for (int y = 100; y < 230; y++)
        for (int x = 90; x < 382; x++)
            if (s_fb[y * W + x] == c) sum += x, n++;
    return n ? sum / n : -1;
}

static void test_arrival_gaze(void)
{
    bot_pose_t p = {.mood = BOT_WORKING, .face = BOT_WORKING, .scale_x = 1, .scale_y = 1};
    bot_face_in_t in = {.pose = &p, .act_eyes = -1, .host = &s_host, .show_host = true};
    s_t += 1;
    double far = 0;
    for (int i = 0; i < 60 * 4; i++) {
        in.t = s_t += 1 / 60.0;
        bot_face_frame(&in);
        lv_refr_now(s_disp);
        far = eye_mid() - W / 2.0;
        if (i > 60 && far > 8) break;
    }
    CHECK(far > 8, "the eyes follow the comet (%.1f px)", far);
    double first = 0;
    for (int i = 0; i < 20; i++) {
        in.t = s_t += 1 / 60.0;
        in.lid = 0.6;
        bot_face_frame(&in);
        lv_refr_now(s_disp);
        if (!i) first = eye_mid();
        CHECK(first > 0 && fabs(eye_mid() - first) < 0.6 && fabs(first - W / 2.0) < 1, "arrival frame %d: the eyes are at %.1f, first %.1f", i, eye_mid(), first);
    }
}

static void test_text(void)
{
    static const char *const PLACE[][2] = {{"", "WWWWWWWWWW"}, {"WWWWWWWWWW", "WWWWWWW... +99"}, {"macbook-p", "investorl..."}, {"M4", "cinder"},
                                           {"Studio +2", "learn-la... +3"}, {"", "desk"}};
    static const char *const NOTE[] = {"Rain until 18:30", "Thunderstorm 28\xC2\xB0", "Partly cloudy -12\xC2\xB0", "Mostly cloudy 28\xC2\xB0", "Wind 120 km/h",
                                       "Print done 12h 05m", "Air is fresh again", "Open a window", "Frost -21\xC2\xB0", "Storm",
                                       "Rain from 18:30, 2.5 mm", "Freezing drizzle -12\xC2\xB0", "Snow showers -12\xC2\xB0"};
    bot_pose_t p = {.mood = BOT_WORKING, .face = BOT_WORKING, .scale_x = 1, .scale_y = 1};
    ember_host_info_t h = {.color = -1};
    double worst = 0;
    for (int k = 0; k < 6 + (int)(sizeof NOTE / sizeof *NOTE); k++) {
        bool note = k >= 6;
        const char *want = note ? NOTE[k - 6] : PLACE[k][1];
        if (note) {
            wxm_moment_t m;
            moment_view_stop();
            step(s_t += 1);
            CHECK(wxm_print_moment(WXM_PRINT_DONE, true, want, &m), "note %d", k);
            for (int i = 0; i < 4000 && !moment_view_start(&m, s_t); i++) moment_view_poll(s_t += 0.01), usleep(500);
            for (int i = 0; i < 4000 && moment_view_poll(s_t) < 0; i++) usleep(500);
            for (int i = 0; i < 30; i++) moment_view_frame(s_t += 1 / 60.0);
        } else {
            snprintf(h.sub, sizeof h.sub, "%s", PLACE[k][0]);
            snprintf(h.text, sizeof h.text, "%s", want);
        }
        for (int i = 0; i < 40; i++) {
            s_t += 1 / 60.0;
            bot_face_frame(&(bot_face_in_t){.t = s_t, .pose = &p, .act_eyes = -1, .host = &h, .show_host = true});
        }
        lv_refr_now(s_disp);
        char all[2 * BOT_MSG_MAX];
        snprintf(all, sizeof all, "%s %s", lv_label_get_text(line(0)), lv_label_get_text(line(1)));
        CHECK(!want[0] || strstr(all, want) || note, "\"%s\" is in \"%s\"", want, all);
        if (note) {
            char *tail = all + strlen(all);
            while (tail > all && tail[-1] == ' ') *--tail = 0;
            CHECK(!strcmp(all, want), "the whole note \"%s\", not \"%s\"", want, all);
        }
        for (int i = 0; i < 2; i++) {
            const char *s = lv_label_get_text(line(i));
            const lv_font_t *f = lv_obj_get_style_text_font(line(i), 0);
            lv_point_t sz;
            lv_text_get_size(&sz, s, f, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
            if (!s[0]) continue;
            lv_area_t a;
            lv_obj_get_coords(line(i), &a);
            int base = a.y2 + 1 - f->base_line, top = base - f->line_height * 3 / 4, bottom = base + f->line_height / 5;
            CHECK(sz.x <= lv_area_get_width(&a), "\"%s\" is not cut: %d of %d px", s, sz.x, lv_area_get_width(&a));
            CHECK(abs(a.x1 + a.x2 + 1 - W) <= 1, "\"%s\" is centred", s);
            for (int c = 0; c < 4; c++) {
                double r = hypot(sz.x / 2.0 + 4, (c & 1 ? top - 4 : bottom + 4) - 233.0);
                if (r > worst) worst = r;
                CHECK(r < 233, "\"%s\" stays on the glass at any drift: %.1f", s, r);
            }
            if (bot_face_style() == BOT_STYLE_SOL)
                CHECK(2 * bot_sol_label_half_width(top) >= sz.x && 2 * bot_sol_label_half_width(bottom - 1) >= sz.x, "\"%s\" stays on Sol's disc", s);
            else
                CHECK(top >= COMET_TEXT_TOP.y && bottom <= COMET_TEXT_BOTTOM.y + COMET_TEXT_BOTTOM.h &&
                          sz.x <= (bottom <= COMET_TEXT_TOP.y + COMET_TEXT_TOP.h ? COMET_TEXT_TOP.w : COMET_TEXT_BOTTOM.w),
                      "\"%s\" stays in Comet's text boxes: rows %d-%d, %d px", s, top, bottom, sz.x);
            printf("text %-7s %2d px: %s\n", bot_style_name(bot_face_style()), (int)f->line_height, s);
        }
    }
    moment_view_stop();
    printf("text: farthest corner %.1f px from the centre over the drift\n", worst);
}

static void classic_shots(FILE *out, FILE *ref)
{
    static const struct { bot_mood_t mood; bot_eyes_t eyes; double gx, gy, lid, badge; bool asleep; } P[] = {
        {BOT_IDLE, BOT_EYES_DASH, 0, 0, 0, 0, false},       {BOT_WORKING, BOT_EYES_DASH, -0.4, 0.2, 0, 0, false},
        {BOT_WAITING, BOT_EYES_ROUND, 0.2, 0.3, 0, 1, false}, {BOT_DONE, BOT_EYES_HAPPY, 0, 0, 0, 1, false},
        {BOT_ERROR, BOT_EYES_ANGRY, 0, -0.2, 0.2, 1, false}, {BOT_SLEEPY, BOT_EYES_DASH, 0, 0, 0.8, 0, true}};
    for (int k = 0; k < 6; k++) {
        bot_pose_t p = {.mood = P[k].mood, .face = P[k].mood, .eyes = P[k].eyes, .gaze_x = P[k].gx, .gaze_y = P[k].gy, .lid_l = P[k].lid, .lid_r = P[k].lid,
                        .badge = P[k].badge, .triangle = P[k].mood == BOT_ERROR, .scale_x = 1, .scale_y = 1, .asleep = P[k].asleep};
        double t = 600.02 + k;
        int still = 0;
        for (int i = 0; i < 5000 && still < 30; i++) {
            bool ready = bot_view_rim_feed(p.mood, p.asleep, true);
            bot_view_rim_pose(&p, t);
            classic_frame(&p, t);
            memcpy(s_inc, s_fb, sizeof s_fb);
            lv_refr_now(s_disp);
            still = ready && !memcmp(s_inc, s_fb, sizeof s_fb) ? still + 1 : 0;
            usleep(1000);
        }
        CHECK(still == 30, "Classic %d comes to rest", k);
        int at, n = whole_diff(&at);
        CHECK(!n, "Classic %d: a full redraw is the same (%d px)", k, n);
        if (out) fwrite(s_fb, 1, sizeof s_fb, out);
        if (!ref) continue;
        CHECK(fread(s_keep, 1, sizeof s_keep, ref) == sizeof s_keep, "the reference has frame %d", k);
        n = 0;
        for (int i = 0; i < W * H; i++) n += s_keep[i] != s_fb[i];
        CHECK(!n, "Classic %d is the face drawn without a selector (%d px differ)", k, n);
    }
}

static void test_classic(const char *path)
{
    FILE *ref = fopen(path, "rb");
    CHECK(ref, "%s", path);
    if (!ref) return;
    CHECK(bot_face_style() == BOT_STYLE_CLASSIC && lv_obj_get_child_count(s_page) >= 1, "Classic is the default");
    classic_shots(NULL, ref);
    rewind(ref);
    for (int i = 0; i < 7; i++) {
        bot_face_swipe(i < 4 ? 1 : -1, s_t += 0.05);
        step(s_t);
    }
    while (bot_face_styled()) bot_face_swipe(1, s_t);
    bot_face_leave();
    classic_shots(NULL, ref);
    fclose(ref);
    printf("classic: 6 moods equal the face without a selector, before and after a tour of the others\n");
}

static void test_swipes(void)
{
    static const bot_style_t RIGHT[] = {BOT_STYLE_SOL, BOT_STYLE_COMET, BOT_STYLE_CLASSIC, BOT_STYLE_SOL};
    static const bot_style_t BACK[] = {BOT_STYLE_CLASSIC, BOT_STYLE_COMET, BOT_STYLE_SOL};
    to_style(BOT_STYLE_CLASSIC);
    step(s_t += 5);
    int wants = s_wants;
    for (int i = 0; i < 4; i++) {
        bot_face_swipe(1, s_t += 0.2);
        step(s_t);
        CHECK(bot_face_style() == RIGHT[i], "a left swipe goes to %s", bot_style_name(RIGHT[i]));
        same("with its name up", s_t);
    }
    for (int i = 0; i < 3; i++) {
        bot_face_swipe(-1, s_t += 0.2);
        CHECK(bot_face_style() == BACK[i], "a right swipe goes back to %s", bot_style_name(BACK[i]));
        step(s_t);
    }
    CHECK(s_wants == wants, "no save while swiping");
    int up = (int)lv_obj_get_child_count(s_page);
    step(s_t += BOT_STYLE_NAME_S + 0.01);
    CHECK((int)lv_obj_get_child_count(s_page) == up - 1, "the name leaves");
    same("after the name", s_t);
    step(s_t += 1);
    CHECK(s_wants == wants + 1 && s_want == (int)bot_face_style(), "one save after the last swipe (%d, face %d)", s_wants - wants, s_want);
    step(s_t += 10);
    CHECK(s_wants == wants + 1, "and no more");
    bot_face_swipe(1, s_t);
    show_page(1);
    step(s_t += 0.1);
    CHECK((int)lv_obj_get_child_count(s_page) <= up, "leaving the page drops the name");
    bot_face_tick(s_t, true);
    CHECK(s_wants == wants + 2, "the OTA face saves at once");
    show_page(0);
    step(s_t += 0.1);
    same("home", s_t);
}

static void name_change(int k)
{
    static const bot_mood_t TO[] = {BOT_WORKING, BOT_ERROR, BOT_DONE};
    if (k % 4 == 3) {
        bot_push(&s_bot, s_t);
        return;
    }
    bot_set_mood(&s_bot, TO[k % 4], s_t);
    outline_wait();
}

static void test_name(void)
{
    int swept = 0, shown = 0, seen = s_ahead;
    drift_home();
    for (int k = 0; k < 16 && failures < 20; k++) {
        bool reveal = k & 1;
        int before = failures, at, n;
        to_style(BOT_STYLE_COMET);
        bot_set_mood(&s_bot, BOT_WAITING, s_t);
        if (reveal) page_go(&s_nav, 1, s_t += 1 / 60.0);
        for (int i = 0; i < 120 + 23 * k; i++) step(s_t += 1 / 60.0);
        if (reveal) {
            page_go(&s_nav, -1, s_t += 1 / 60.0);
            for (int i = 0; i < 4; i++, s_t += 1 / 60.0) step(s_t);
        }
        bot_face_swipe(1, s_t);
        double up = s_t + BOT_STYLE_NAME_S;
        outline_wait();
        CHECK(bot_face_style() == BOT_STYLE_CLASSIC && !page_fx_wipe_start() == !reveal, "Classic, swiped to %s", reveal ? "in a reveal" : "at rest");
        for (int i = 0; s_t < up + 1; i++) {
            if (i == (reveal ? 3 : 30)) name_change(k / 2);
            if (s_t < up && s_t + 1 / 60.0 >= up) name_change(k / 2 + 1), swept -= s_sweeps;
            step(s_t += 1 / 60.0);
            if (page_fx_wipe_start()) {
                ahead("a reveal under the name");
                continue;
            }
            n = panel_diff(&at);
            CHECK(!n, "%d px of the page differ %.2f s after the swipe, first %d,%d", n, s_t - up + BOT_STYLE_NAME_S, at % W, at / W);
            shown += s_t < up;
        }
        swept += s_sweeps;
        CHECK(failures == before, "swipe %d to Classic %s, change %d", k, reveal ? "in a reveal" : "at rest", k / 2 % 4);
    }
    CHECK(s_ahead - seen > 60 && shown > 600, "%d frames in a reveal, %d after it with the name up", s_ahead - seen, shown);
    CHECK(swept > 0, "the outline is swept again once the name is gone");
    printf("name: %d frames of a reveal and %d at rest keep the face's name, %d sweeps after it\n", s_ahead - seen, shown, swept);
}

static void test_leaks(void)
{
    to_style(BOT_STYLE_CLASSIC);
    step(s_t += 5);
    int live = s_live, kids = (int)lv_obj_get_child_count(s_page), timers = 0;
    for (lv_timer_t *t = lv_timer_get_next(NULL); t; t = lv_timer_get_next(t)) timers++;
    for (int i = 0; i < 600; i++) {
        bot_face_swipe(i % 7 == 3 ? -1 : i % 11 == 5 ? 2 : 1, s_t += 0.01);
        if (i % 3 == 0) step(s_t);
        int more = bot_face_styled() ? 2 : 0;
        CHECK(s_live == live + more, "swipe %d: %d allocations for %s", i, s_live - live, bot_style_name(bot_face_style()));
        CHECK((int)lv_obj_get_child_count(s_page) == kids + (more > 0) + 1, "swipe %d: one layer and one name", i);
    }
    to_style(BOT_STYLE_CLASSIC);
    step(s_t += 5);
    int after = 0;
    for (lv_timer_t *t = lv_timer_get_next(NULL); t; t = lv_timer_get_next(t)) after++;
    CHECK(s_live == live && (int)lv_obj_get_child_count(s_page) == kids, "Classic holds nothing of the others");
    CHECK(after == timers, "no timer added (%d, %d)", timers, after);
    static const struct { bot_style_t style; size_t state; } HELD[] = {{BOT_STYLE_SOL, sizeof(bot_sol_t)}, {BOT_STYLE_COMET, sizeof(comet_t)}};
    for (int i = 0; i < 2; i++) {
        size_t want = HELD[i].state + (i ? comet_cache_bytes() + BOT_FACE_LETTERS : bot_sol_cache_bytes());
        s_asked = 0;
        s_warned[0] = 0;
        bot_face_swipe(1, s_t);
        CHECK(bot_face_style() == HELD[i].style && s_asked == want, "%s asks for %zu B, not %zu", bot_style_name(HELD[i].style), s_asked, want);
        CHECK(s_asked <= BOT_STYLE_HEAP_MAX, "%s holds %zu B on every page, over %d", bot_style_name(HELD[i].style), s_asked, BOT_STYLE_HEAP_MAX);
        CHECK(!s_warned[0], "a warning with memory: %s", s_warned);
        show_page(1);
        step(s_t += 0.1);
        CHECK(s_live == live + 2, "%s allocates nothing more off the page", bot_style_name(HELD[i].style));
        show_page(0);
        step(s_t += 0.1);
    }
    to_style(BOT_STYLE_CLASSIC);
    step(s_t += 5);
    s_fail_from = 0;
    bot_face_swipe(1, s_t);
    CHECK(!bot_face_styled() && s_live == live, "no memory leaves Classic on");
    step(s_t += 0.1);
    s_fail_from = 20000;
    bot_face_swipe(1, s_t);
    CHECK(bot_face_style() == BOT_STYLE_SOL, "Sol runs without its cache");
    char size[32];
    snprintf(size, sizeof size, "no block of %zu B", bot_sol_cache_bytes());
    CHECK(strstr(s_warned, "Sol") && strstr(s_warned, size), "Sol's missing cache in the log: %s", s_warned);
    run_for(0.3, "Sol without the cache");
    bot_face_swipe(1, s_t);
    CHECK(bot_face_style() == BOT_STYLE_COMET && s_live == live + 1, "Comet runs without its cache");
    snprintf(size, sizeof size, "no block of %zu B", comet_cache_bytes() + BOT_FACE_LETTERS);
    CHECK(strstr(s_warned, "Comet") && strstr(s_warned, size), "Comet's missing cache in the log: %s", s_warned);
    run_for(0.3, "Comet without the cache");
    s_fail_from = -1;
    to_style(BOT_STYLE_CLASSIC);
    step(s_t += 5);
    CHECK(s_live == live, "all given back");
}

int main(int argc, char **argv)
{
    const char *what = argc > 1 ? argv[1] : "", *arg = argc > 2 ? argv[2] : NULL;
    lv_init();
    lv_tick_set_cb(tick_ms);
    static uint16_t buf[2][W * 60];
    s_disp = lv_display_create(W, H);
    lv_display_set_flush_cb(s_disp, flush_cb);
    lv_display_add_event_cb(s_disp, round_cb, LV_EVENT_INVALIDATE_AREA, NULL);
    lv_display_set_buffers(s_disp, buf[0], buf[1], sizeof buf[0], LV_DISPLAY_RENDER_MODE_PARTIAL);
    CHECK(two_core_init(), "the second core helps");
    iris_fx_init(s_disp);
    lv_display_add_event_cb(s_disp, areas_cb, LV_EVENT_RENDER_START, NULL);
    lv_display_add_event_cb(s_disp, asked_cb, LV_EVENT_REFR_START, NULL);
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    s_page = lv_obj_create(scr);
    lv_obj_remove_style_all(s_page);
    lv_obj_set_size(s_page, lv_pct(100), lv_pct(100));
    lv_obj_remove_flag(s_page, LV_OBJ_FLAG_SCROLLABLE);
    bool plain = !strcmp(what, "reference");
    bot_view_create(plain ? s_page : bot_face_create(s_page));
    ember_host_lead_info("", "m4", 2, "cinder", 1, 0, &s_host);
    bot_init(&s_bot, 7, s_t);
    if (plain) {
        FILE *f = fopen(arg, "wb");
        CHECK(f, "%s", arg);
        if (f) classic_shots(f, NULL), fclose(f);
        return failures != 0;
    }
    moment_view_create(s_page);
    music_view_create(s_page);
    s_other = lv_obj_create(scr);
    lv_obj_remove_style_all(s_other);
    lv_obj_set_size(s_other, W, H);
    lv_obj_set_style_bg_color(s_other, lv_color_hex(0x203040), 0);
    lv_obj_set_style_bg_opa(s_other, LV_OPA_COVER, 0);
    lv_obj_add_flag(s_other, LV_OBJ_FLAG_HIDDEN);
    page_fx_create();
    join_view_create();
    for (int i = 0; i < 2; i++) s_join[i] = lv_obj_get_child(lv_layer_top(), i - 2);
    bot_style_t style = !strcmp(what, "sol") ? BOT_STYLE_SOL : !strcmp(what, "comet") ? BOT_STYLE_COMET : BOT_STYLE_CLASSIC;
    bot_face_start(style ? (int)style : 77, s_t);
    CHECK(bot_face_style() == style, "%s from boot", bot_style_name(style));
    if (!strcmp(what, "classic")) {
        test_classic(arg);
        settle(s_t);
        test_scenes();
        test_swaps();
        test_late_swaps();
        drift_home();
        test_landings();
        drift_home();
        test_last_refresh();
        drift_home();
        test_eyes_clear();
        test_drift_step();
        test_swipes();
        test_leaks();
    } else if (!strcmp(what, "swaps")) {
        test_swaps();
        test_late_swaps();
        drift_home();
        test_landings();
        drift_home();
        test_last_refresh();
    } else if (!strcmp(what, "eyes")) {
        scene_places();
        test_eyes_clear();
        test_drift_step();
    } else if (!strcmp(what, "load")) {
        test_moods(60, NULL);
    } else if (!strcmp(what, "ahead")) {
        for (int i = 1; i < BOT_STYLES; i++) {
            to_style(bot_style_step(bot_face_style(), 1));
            test_ahead();
        }
    } else if (!strcmp(what, "paced")) {
        for (int i = 1; i < BOT_STYLES; i++) {
            to_style(bot_style_step(bot_face_style(), 1));
            paced(arg ? atoi(arg) : 360, 0.15);
            if (s_painted_ever) paced(arg ? atoi(arg) : 360, 0.31);
        }
    } else if (!strcmp(what, "scenes")) {
        for (int i = 0; i < BOT_STYLES; i++, to_style(bot_style_step(bot_face_style(), 1))) {
            if (argc > 3 && strcmp(argv[3], bot_style_name(bot_face_style()))) continue;
            scenes(arg ? atoi(arg) : 120, 0.15);
            if (s_painted_ever) scenes(arg ? atoi(arg) : 120, 0.31);
        }
    } else if (!strcmp(what, "replay")) {
        for (int i = 0; i < BOT_STYLES; i++, to_style(bot_style_step(bot_face_style(), 1)))
            if (argc <= 3 || !strcmp(argv[3], bot_style_name(bot_face_style()))) replays(arg ? atoi(arg) : 70, 0.31);
    } else if (!strcmp(what, "exits")) {
        to_style(BOT_STYLE_COMET);
        exits(arg ? atoi(arg) : 10);
    } else if (!strcmp(what, "poses")) {
        to_style(BOT_STYLE_COMET);
        test_poses();
        test_pose_covered();
        test_late_status();
        test_pose_overlays();
    } else if (!strcmp(what, "status")) {
        to_style(BOT_STYLE_SOL);
        test_sol_status();
    } else if (!strcmp(what, "overlays")) {
        to_style(BOT_STYLE_COMET);
        test_pose_overlays();
    } else if (!strcmp(what, "landings")) {
        landings(arg ? atoi(arg) : 70, 0.31);
    } else if (!strcmp(what, "beats")) {
        for (int i = 0; i < BOT_STYLES; i++) {
            test_beats();
            to_style(bot_style_step(bot_face_style(), 1));
        }
    } else if (!strcmp(what, "sweep")) {
        for (int i = 0; i < BOT_STYLES; i++) {
            sweep_beats(arg ? atoi(arg) : 120);
            to_style(bot_style_step(bot_face_style(), 1));
        }
    } else if (style && argc > 3) {
        test_moods(atof(argv[3]), arg);
    } else if (style) {
        test_moods(60, arg);
        test_offline(arg);
        test_drift();
        test_moments(arg);
        test_reveal(arg);
        test_beats();
        test_drift_waits();
        test_ahead();
        test_ink();
        test_plate();
        if (style == BOT_STYLE_COMET) test_arrival_gaze();
        test_scenes();
        test_late_label();
        test_text();
        if (style == BOT_STYLE_COMET) test_wire();
    } else if (!strcmp(what, "name")) {
        test_name();
    } else if (!strcmp(what, "phases")) {
        to_style(BOT_STYLE_COMET);
        test_phases();
    } else if (!strcmp(what, "wire")) {
        to_style(BOT_STYLE_COMET);
        test_wire();
    } else {
        return 2;
    }
    if (failures) return 1;
    printf("bot face %s: ok\n", what);
    return 0;
}
