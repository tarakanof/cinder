#include "temp_view.h"

#define IRIS_PEAK_PX 28320
#define WHOLE_PX 200000
#define OPENING_FRAMES ((int)((WX_ARRIVE_S + SUB_FADE_S) * FPS))

static uint16_t s_inc[W * H];

static const char *text(lv_obj_t *label)
{
    temp_face_sync();
    return lv_label_get_text(label);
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
    temp_face_sync();
    int value = atoi(text(s_value)), lo = atoi(text(s_lo)), hi = atoi(text(s_hi));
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
            snprintf(v.waiting, sizeof v.waiting, "%s", text(s_value));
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

static bool shows_air(void) { return s_air && !strcmp(s_shown.value, "62") && !strcmp(text(s_unit), "AQI"); }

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
    CHECK(s_io.key.hi == 14 && !strcmp(text(s_hi), "14\xC2\xB0") && job() == WX_JOB_IDLE, "after the range went back: its ring in the end");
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
        other += strcmp(text(s_value), "--\xC2\xB0") != 0;
        frame();
    }
    CHECK(rest && !other, "a face without data shows no number until the new one is baked (%d of the frames did, %d at rest)", other, rest);
    settle(2);
    CHECK(!strcmp(text(s_value), "12\xC2\xB0"), "then the number (%s)", text(s_value));

    visit_t v = visit(&cool, &(change_t){10, &grey}, 1, "another sky and value");
    CHECK(v.waits && !strcmp(v.waiting, "12\xC2\xB0"), "another sky: the old one keeps its value (%s)", v.waiting);
    CHECK(!strcmp(text(s_value), "18\xC2\xB0"), "another sky: the new one has the new value");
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

/* The page on screen against LVGL's own drawing of it; the LVGL objects catch up on the way. */
static int behind(void)
{
    int px = s_px;
    memcpy(s_inc, s_fb, sizeof s_fb);
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(s_disp);
    s_px = px;
    return glass_diff();
}

#define CORNER_PX 4
#define ARRIVAL_PX 72000
#define DOTS_PX (8 * 104)
#define MOVING_S 0.6

/* Every frame of an arrival goes straight to the panel, with every step it can show, and is what LVGL would have drawn. */
static void test_arrival(void)
{
    static const int EVERY[] = {1, 7, 1000};
    for (int i = 0; i < LOOKS * 3; i++) {
        const look_t *l = &looks()[i / 3];
        open_look(l);
        int peak = 0, lvgl = 0, still = 0, off = 0, first = 0;
        for (int k = 1; k <= 4 * FPS; k++) {
            frame_t f = frame();
            if (s_t < WX_ARRIVE_S && f.painted > peak) peak = f.painted;
            if (s_t < WX_ARRIVE_S && f.px - f.painted > CORNER_PX) lvgl += f.px - f.painted - CORNER_PX;
            if (k <= 2) first += f.painted > 0;
            if (s_t < MOVING_S) still += !f.painted;
            if (k % EVERY[i % 3] == 0) off += behind();
        }
        CHECK(first == 2, "%s: both frames after the iris show a step (%d do)", l->name, first);
        CHECK(l->face == WXF_DAYS || !still, "%s: each of the arrival's first frames shows a step (%d do not)", l->name, still);
        CHECK(peak <= ARRIVAL_PX, "%s: a frame changes only its own pixels (%d px)", l->name, peak);
        CHECK(lvgl <= DOTS_PX, "%s: LVGL draws nothing but the dots away (%d px)", l->name, lvgl);
        CHECK(!off && !behind(), "%s, compared every %d frames: what is painted is what LVGL draws (%d px differ)", l->name, EVERY[i % 3], off);
    }
}

/* An update of the weather on an open page fades by painting too, and every step is LVGL's. */
static void test_fade(void)
{
    static wx_obs_t grey;
    grey = weather(18, 100);
    open_look(&looks()[2]);
    settle(3);
    s_obs = &grey;
    int whole = 0, lvgl = 0, off = 0;
    for (int k = 0; k < 2 * FPS; k++) {
        frame_t f = frame();
        whole += f.painted >= WHOLE_PX;
        lvgl += f.px - f.painted > CORNER_PX;
        off += behind();
    }
    CHECK(whole >= 5 && !lvgl && !off, "a new sky: %d whole steps painted, %d frames by LVGL, %d px differ", whole, lvgl, off);
}

static void test_lying_over(void)
{
    open_look(&looks()[0]);
    settle(0.2);
    lv_obj_t *over = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(over);
    lv_obj_set_size(over, 200, 90);
    lv_obj_set_pos(over, 130, 170);
    lv_obj_set_style_bg_color(over, lv_color_hex(0x8040C0), 0);
    lv_obj_set_style_bg_opa(over, LV_OPA_COVER, 0);
    int painted = 0;
    for (int k = 0; k < 20; k++) {
        painted += frame().painted;
        if (k % 6 == 5) CHECK(!behind(), "under something else the page is drawn by LVGL, whole and in order");
    }
    CHECK(!painted, "nothing is painted over what lies on the page (%d px)", painted);
    lv_obj_delete(over);
    painted = 0;
    for (int k = 0; k < 20; k++) painted += frame().painted;
    CHECK(painted > 0 && !behind(), "afterwards the page is painted again");

    open_look(&looks()[0]);
    settle(0.1);
    s_clock += 1.0 / FPS;
    atomic_store(&s_now_us, (long long)(s_clock * 1e6));
    page_fx_frame(s_clock, false);
    CHECK(temp_face_update(s_obs, false, 1.0 / FPS), "a step waits for its refresh");
    over = lv_obj_create(lv_layer_top());
    lv_refr_now(s_disp);
    lv_refr_now(s_disp);
    lv_obj_delete(over);
    lv_refr_now(s_disp);
    CHECK(!behind(), "something that opens between a step and its refresh: LVGL draws the step");
}

static void test_missed_refresh(void)
{
    for (int i = 0; i < LOOKS; i++) {
        open_look(&looks()[i]);
        for (int k = 0; k < 30; k++) {
            s_clock += 1.0 / FPS;
            atomic_store(&s_now_us, (long long)(s_clock * 1e6));
            page_fx_frame(s_clock, false);
            temp_face_update(s_obs, false, 1.0 / FPS);
            if (k % 4 == 3) lv_refr_now(s_disp);
        }
        lv_refr_now(s_disp);
        CHECK(!behind(), "%s: steps whose refresh never came are painted with the next", looks()[i].name);
    }
    for (int i = 0; i < LOOKS * 2; i++) {
        const look_t *l = &looks()[i / 2];
        bool hide = i % 2;
        open_look(l);
        settle(0.2);
        s_clock += 1.0 / FPS;
        atomic_store(&s_now_us, (long long)(s_clock * 1e6));
        page_fx_frame(s_clock, false);
        CHECK(temp_face_update(s_obs, false, 1.0 / FPS) && s_disp->inv_p, "%s: a step waits for its refresh", l->name);
        if (hide) show(BOT);
        else temp_face_hold(true);
        lv_refr_now(s_disp);
        int off = behind();
        CHECK(!off, "%s, %s before the refresh of a step: LVGL's drawing stays (%d px differ)", l->name, hide ? "hidden" : "held", off);
        if (hide) s_nav.pos = 0;
        else temp_face_hold(false);
    }
}

/* Leaving while the arrival plays: the iris opens over the page as it was painted last. */
static void test_leaving_an_arrival(void)
{
    for (int i = 0; i < LOOKS; i++) {
        open_look(&looks()[i]);
        settle(0.3);
        memcpy(s_inc, s_fb, sizeof s_fb);
        go(-1);
        int off = 0;
        for (int k = 0; k < 8; k++) frame();
        for (int p = 0; p < W * H; p++) {
            double r = hypot(p % W + 0.5 - 236, p / W + 0.5 - 233);
            off += r < 233 && r > 100 && !(p % W >= 440 && p % W < 452) && s_inc[p] != s_fb[p];
        }
        CHECK(page_fx_wipe_start() && !off, "%s: the page the iris opens over is the one that was on screen (%d px differ)", looks()[i].name, off);
        settle(1.5);
        CHECK(!s_job.bufs && !behind(), "%s: and nothing of it stays", looks()[i].name);
        CHECK(!temp_face_arriving(), "%s: its arrival is over", looks()[i].name);
    }
}

static uint16_t *s_kept;
static uint16_t s_painted[W * H];
static int s_keeps, s_paints;
static int64_t s_lag_us;

/* The iris asks for its kept page first of all. */
void *host_heap_alloced(void *p)
{
    if (!s_kept) s_kept = p;
    return p;
}

static void count_spans(int span, int64_t us)
{
    if (span == SPAN_IRIS_KEEP) s_keeps++;
    if (span == SPAN_KEEP_PAINT) s_paints++;
    if (span == SPAN_REVEAL_LAG) s_lag_us = us;
}

static int kept_diff(const uint16_t *with)
{
    int n = 0;
    for (int i = 0; i < W * H; i++) n += s_kept[i] != with[i] && hypot(i % W + 0.5 - 236, i / W + 0.5 - 233) < 233;
    return n;
}

/* The page kept for the iris is what the panel shows and what LVGL draws, whoever draws it. */
static void check_kept(const char *name, const char *when, bool painted)
{
    s_paints = 0;
    memset(s_kept, 0xA5, sizeof s_painted);
    CHECK(iris_fx_capture() && s_paints == painted, "%s, %s: %s", name, when, painted ? "kept without LVGL" : "kept by LVGL");
    memcpy(s_painted, s_kept, sizeof s_painted);
    CHECK(!kept_diff(s_fb), "%s, %s: the kept page is the one on the panel (%d px differ)", name, when, kept_diff(s_fb));
    iris_fx_page(NULL);
    memset(s_kept, 0x5A, sizeof s_painted);
    CHECK(iris_fx_capture() && s_paints == painted, "%s, %s: LVGL keeps the reference", name, when);
    CHECK(!kept_diff(s_painted), "%s, %s: the kept page is LVGL's (%d px differ)", name, when, kept_diff(s_painted));
    if (s_job.visible) ws_page(true);
    CHECK(!s_disp->inv_p, "%s, %s: nothing is left to redraw", name, when);
}

static void test_kept_page(void)
{
    s_span_hook = count_spans;
    for (int i = 0; i < LOOKS; i++) {
        const look_t *l = &looks()[i];
        open_look(l);
        check_kept(l->name, "as the iris ends", true);
        settle(0.35);
        check_kept(l->name, "in its arrival, with the dots", true);
        settle(1.15);
        check_kept(l->name, "without the dots", true);
        settle(3);
        check_kept(l->name, "at rest", true);
        s_shift.t = WX_SHIFT_S;
        frame();
        check_kept(l->name, "after a drift step", true);
        for (int k = 0; k < 40; k++) frame();
        check_kept(l->name, "some steps later", true);
    }

    static wx_obs_t grey;
    grey = weather(18, 100);
    open_look(&looks()[0]);
    settle(3);
    s_obs = &grey;
    for (int opa = 170; opa > 0; opa -= 85) {
        while (s_shown.face_opa > opa) frame();
        check_kept("a new sky", "while the page fades", true);
    }

    open_look(&looks()[0]);
    settle(0.2);
    lv_obj_t *over = lv_obj_create(lv_layer_top());
    lv_obj_set_size(over, 200, 90);
    lv_obj_set_pos(over, 130, 170);
    frame();
    check_kept("under something else", "in the arrival", false);
    lv_obj_delete(over);
    frame();
    check_kept("under nothing again", "in the arrival", true);

    settle(0.1);
    s_clock += 1.0 / FPS;
    atomic_store(&s_now_us, (long long)(s_clock * 1e6));
    page_fx_frame(s_clock, false);
    CHECK(temp_face_update(s_obs, false, 1.0 / FPS) && s_disp->inv_p, "a step waits for its refresh");
    check_kept("a step whose refresh never came", "in the arrival", true);

    s_paints = 0;
    lv_display_enable_invalidation(s_disp, false);
    CHECK(!iris_fx_capture() && !s_paints, "a frozen screen keeps nothing");
    lv_display_enable_invalidation(s_disp, true);

    home();
    s_paints = 0;
    CHECK(iris_fx_capture() && !s_paints && !kept_diff(s_fb), "another page is LVGL's to keep");

    s_never_land = true;
    s_obs = &looks()[3].obs;
    go(1);
    settle(1.3);
    CHECK(temp_face_loading() && !page_fx_wipe_start(), "a page without its artwork is black");
    check_kept("a page without its artwork", "after the iris", true);
    if (job() != WX_JOB_IDLE) land();
    home();
    s_span_hook = NULL;
}

/* Weather as the home page: pages_settings shows it at boot without a turn, so its painter keeps the first page the iris ever keeps. Runs in a process of its own, because any earlier capture would hide what that one lacks. */
static void test_weather_home(void)
{
    s_obs = &looks()[0].obs;
    pages_goto(&s_nav, 1);
    while (temp_face_loading()) frame();
    settle(3);
    CHECK(s_nav.page == WEATHER && !s_keeps && !behind(), "weather is home and no page was kept before");
    memcpy(s_inc, s_fb, sizeof s_fb);
    go(-1);
    CHECK(s_keeps == 1 && s_paints == 1, "the first page ever kept is painted without LVGL (%d kept, %d painted)", s_keeps, s_paints);
    CHECK(!kept_diff(s_inc), "it is the page on the panel (%d px differ)", kept_diff(s_inc));
    int sent = 0, frames = 0;
    while (page_fx_wipe_start() && frames++ < 2 * FPS) {
        int px, sends;
        frame();
        if (iris_fx_sent(&px, &sends)) sent += px;
    }
    CHECK(sent > W * H / 2 && frames < 2 * FPS, "the iris opens on the panel (%d px in %d frames)", sent, frames);
    CHECK(s_disp->flush_cb == flush_cb, "LVGL draws to the panel again after it");
    settle(1.5);
    CHECK(s_nav.page == BOT && !behind(), "the first turn away from a weather home ends on the other page (%d px differ)", glass_diff());
}

/* The first response to a turn: the motion begins with the turn unless the first frame took longer than it may skip. */
static void test_reveal_lag(void)
{
    static const struct {
        double first_s;
        int lag_ms;
    } RUN[] = {{0.040, 0}, {0.058, 0}, {0.094, 34}, {0.160, 100}};
    s_span_hook = count_spans;
    for (int i = 0; i < 4; i++) {
        open_look(&looks()[0]);
        settle(0.4);
        s_lag_us = -1;
        go(-1);
        page_fx_frame(s_clock, false);
        lv_refr_now(s_disp);
        CHECK(s_lag_us < 0, "the frame of the turn shows nothing yet");
        s_clock += RUN[i].first_s;
        atomic_store(&s_now_us, (long long)(s_clock * 1e6));
        page_fx_frame(s_clock, false);
        lv_refr_now(s_disp);
        int px, sends;
        CHECK(iris_fx_sent(&px, &sends) && px > 0, "the frame after it does");
        CHECK(llabs(s_lag_us - RUN[i].lag_ms * 1000) < 100, "a first frame of %.0f ms: the motion starts %.1f ms late", RUN[i].first_s * 1000, s_lag_us / 1000.0);
        settle(1);
    }
    s_span_hook = NULL;
}

static void test_reading_the_objects(void)
{
    open_look(&looks()[0]);
    settle(3);
    temp_face_sync();
    CHECK(!s_disp->inv_p && !strcmp(lv_label_get_text(s_value), "12\xC2\xB0") && lv_obj_get_style_text_opa(s_sub, 0) == 255, "for a snapshot the objects catch up without a redraw");
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "home")) {
        s_span_hook = count_spans;
        view_init();
        test_weather_home();
        printf(failures ? "temp_view home: %d FAILURES\n" : "temp_view home: ok\n", failures);
        return failures != 0;
    }
    view_init();
    test_new_scene();
    test_ring();
    test_waiting_scene_keeps_its_values();
    test_leaving();
    test_turn();
    test_scene_end();
    test_arrival();
    test_fade();
    test_lying_over();
    test_missed_refresh();
    test_leaving_an_arrival();
    test_kept_page();
    test_reveal_lag();
    test_reading_the_objects();
    if (failures) printf("temp_view: %d FAILURES\n", failures);
    else printf("temp_view: ok\n");
    return failures != 0;
}
