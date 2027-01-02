#include "page_fx.h"

#include "esp_attr.h"
#include "iris.h"
#include "iris_fx.h"
#include "lvgl.h"
#include "timing.h"
#include "touch_swipe.h"

#define SCREEN_W 472
#define FIRST_ROWS 24
#define OPENING_S 0.06
#define STEP_ROWS (60 - TS_WIPE_BAND_PX)
#define DOT_PX 8
#define DOT_PITCH 16
#define DOTS_X 442
#define DOT_RGB 0x4A4A4A
#define DOT_LIT_RGB 0xFFFFFF
static lv_obj_t *s_wipe, *s_dots;
static int s_active_dot, s_dirty_dots;
static int s_wipe_dir, s_wipe_edge = -TS_WIPE_BAND_PX;
static EXT_RAM_BSS_ATTR double s_wipe_t0, s_dots_until;
static EXT_RAM_BSS_ATTR double s_reveal_t0, s_step_at;
static EXT_RAM_BSS_ATTR double s_frame_t;
static bool s_kept, s_iris, s_held, s_opened;
static int s_radius;

static void wipe_rect(lv_layer_t *layer, const lv_draw_rect_dsc_t *d, int a, int b)
{
    int y1, y2;
    if (!ts_wipe_span(a, b, s_wipe_dir, &y1, &y2)) return;
    lv_area_t area = {0, y1, SCREEN_W - 1, y2};
    lv_draw_rect(layer, d, &area);
}

static void wipe_draw_cb(lv_event_t *e)
{
    int edge = s_wipe_edge;
    if (!s_wipe_dir || s_iris || edge <= -TS_WIPE_BAND_PX) return;
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = lv_color_black();
    d.bg_opa = LV_OPA_COVER;
    wipe_rect(layer, &d, 0, edge);
    for (int dy = 0; dy < TS_WIPE_BAND_PX; dy += 2) {
        d.bg_opa = (lv_opa_t)ts_wipe_band_opa(dy);
        wipe_rect(layer, &d, edge + dy, edge + dy + 2);
    }
}

static lv_obj_t *plain_obj(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    return o;
}

void page_fx_create(void)
{
    s_wipe = plain_obj(lv_layer_top());
    lv_obj_set_size(s_wipe, SCREEN_W, TS_H);
    lv_obj_add_event_cb(s_wipe, wipe_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
}

void page_fx_leave(void)
{
    bool strip = s_wipe_dir && !s_iris;
    s_kept = !strip && iris_fx_capture();
}

void wipe_start(int dir, double t)
{
    s_wipe_dir = dir;
    s_step_at = s_reveal_t0 = s_wipe_t0 = t;
    s_iris = s_kept;
    s_kept = s_held = s_opened = false;
    s_radius = 0;
    if (s_iris) {
        s_wipe_edge = TS_H;
        iris_fx_start();
        return;
    }
    iris_fx_cancel();
    s_wipe_edge = TS_H - FIRST_ROWS;
    lv_obj_invalidate(s_wipe);
}

static lv_area_t dots_area(int count)
{
    int h = (count - 1) * DOT_PITCH + DOT_PX;
    int y = (TS_CY - h / 2) & ~1;
    return (lv_area_t){DOTS_X, y, DOTS_X + DOT_PX - 1, y + h - 1};
}

static void mark_dots(void)
{
    int n = lv_obj_get_child_count(s_dots);
    if (n > s_dirty_dots) s_dirty_dots = n;
}

static void dots_show(const pages_nav_t *nav, double until)
{
    if (s_dots && (int)lv_obj_get_child_count(s_dots) != nav->n) {
        mark_dots();
        lv_obj_delete(s_dots);
        s_dots = NULL;
    }
    if (!s_dots) {
        s_active_dot = -1;
        lv_area_t a = dots_area(nav->n);
        s_dots = plain_obj(lv_layer_top());
        lv_obj_set_size(s_dots, DOT_PX, a.y2 - a.y1 + 1);
        lv_obj_set_pos(s_dots, a.x1, a.y1);
        for (int i = 0; i < nav->n; i++) {
            lv_obj_t *d = plain_obj(s_dots);
            lv_obj_set_size(d, DOT_PX, DOT_PX);
            lv_obj_set_pos(d, 0, i * DOT_PITCH);
            lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
            lv_obj_set_style_bg_color(d, lv_color_hex(DOT_RGB), 0);
        }
    }
    if (s_active_dot != nav->pos) {
        if (s_active_dot >= 0) lv_obj_set_style_bg_color(lv_obj_get_child(s_dots, s_active_dot), lv_color_hex(DOT_RGB), 0);
        lv_obj_set_style_bg_color(lv_obj_get_child(s_dots, nav->pos), lv_color_hex(DOT_LIT_RGB), 0);
        s_active_dot = nav->pos;
    }
    lv_obj_remove_flag(s_dots, LV_OBJ_FLAG_HIDDEN);
    mark_dots();
    s_dots_until = until;
}

void dots_refresh(const pages_nav_t *nav)
{
    if (!s_dots) return;
    if (s_dots_until > 0) mark_dots();
    lv_obj_delete(s_dots);
    s_dots = NULL;
    if (nav->n > 1 && s_dots_until > 0) dots_show(nav, s_dots_until);
}

double page_fx_wipe_start(void) { return s_wipe_dir ? s_wipe_t0 : 0; }

double page_fx_lid(double t)
{
    return s_iris && (s_wipe_dir || page_fx_finishing(t)) ? iris_lid(t - s_reveal_t0) : 0;
}

bool page_fx_finishing(double t)
{
    return !s_wipe_dir && s_wipe_edge <= -TS_WIPE_BAND_PX && s_step_at == t && s_wipe_t0 > 0;
}

double page_fx_iris_at(void) { return s_iris && s_wipe_dir ? s_reveal_t0 : 0; }

bool page_fx_resting(void) { return !s_wipe_dir && !page_fx_finishing(s_frame_t); }

double page_fx_drift_dt(double dt) { return page_fx_resting() ? dt : 0; }

int page_fx_resume_budget_ms(double t)
{
    double left = (s_step_at - t) * 1000 + (s_iris ? 22 : 14);
    int most = s_iris ? 12 : 9;
    if (left <= 0 || s_wipe_dir) return 0;
    return left >= most ? most : (int)(left + 0.5);
}

int page_fx_bot_period_ms(int normal)
{
    int rows = TS_H - s_wipe_edge - FIRST_ROWS;
    if (s_iris || rows <= STEP_ROWS || normal <= 3) return normal;
    if (rows <= 3 * STEP_ROWS) return normal - 1;
    if (rows <= 4 * STEP_ROWS) return normal - 3;
    if (rows <= 5 * STEP_ROWS) return normal - 2;
    if (rows > 7 * STEP_ROWS && rows <= 8 * STEP_ROWS) return normal - 2;
    if (rows > 8 * STEP_ROWS && rows <= 9 * STEP_ROWS) return normal - 1;
    return normal;
}

bool page_fx_clip_rows(int32_t *y1, int32_t *y2)
{
    if (s_wipe_dir && s_iris) {
        if (*y1 < IRIS_CY - s_radius) *y1 = IRIS_CY - s_radius;
        if (*y2 >= IRIS_CY + s_radius) *y2 = IRIS_CY + s_radius - 1;
        return *y1 <= *y2;
    }
    int edge = s_wipe_edge & ~1;
    if (s_wipe_dir > 0 && *y1 < edge) *y1 = edge;
    if (s_wipe_dir < 0 && *y2 >= TS_H - edge) *y2 = TS_H - edge - 1;
    return *y1 <= *y2;
}

bool page_fx_clear(lv_area_t *dots)
{
    lv_obj_t *top = lv_layer_top();
    *dots = (lv_area_t){0, 0, -1, -1};
    for (uint32_t i = 0; i < lv_obj_get_child_count(top); i++) {
        lv_obj_t *o = lv_obj_get_child(top, (int32_t)i);
        if (o == s_wipe || lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) continue;
        if (o != s_dots) return false;
        *dots = dots_area((int)lv_obj_get_child_count(s_dots));
    }
    return true;
}

int page_fx_dots(int *x, int *y, int *pitch)
{
    if (!s_dots || lv_obj_has_flag(s_dots, LV_OBJ_FLAG_HIDDEN)) return 0;
    int n = (int)lv_obj_get_child_count(s_dots);
    *x = DOTS_X;
    *y = dots_area(n).y1;
    *pitch = DOT_PITCH;
    return n;
}

uint32_t page_fx_dot_rgb(int i) { return i == s_active_dot ? DOT_LIT_RGB : DOT_RGB; }

void page_fx_painted(const lv_area_t *a)
{
    lv_obj_t *top = lv_layer_top();
    iris_fx_painted(a);
    for (uint32_t i = 0; i < lv_obj_get_child_count(top); i++) {
        lv_obj_t *o = lv_obj_get_child(top, (int32_t)i);
        if (o != s_wipe) lv_obj_invalidate_area(o, a);
    }
}

uint32_t page_fx_clip_areas(lv_area_t *areas, uint8_t *joined, uint32_t count, uint32_t capacity)
{
    int dots = s_dirty_dots;
    s_dirty_dots = 0;
    if (!s_wipe_dir || s_iris || (dots && count >= capacity)) return count;
    for (uint32_t i = 0; i < count; i++) {
        if (!joined[i] && !page_fx_clip_rows(&areas[i].y1, &areas[i].y2)) joined[i] = 1;
    }
    if (dots) {
        areas[count] = dots_area(dots);
        joined[count++] = 0;
    }
    return count;
}

static void iris_frame(double t, bool loading)
{
    if (loading && !s_radius && t - s_wipe_t0 < 0.6) {
        s_reveal_t0 = t;
        s_held = true;
        return;
    }
    if (s_held) {
        s_held = false;
        s_reveal_t0 = t;
        if (s_dots_until > 0) s_dots_until += t - s_wipe_t0;
    } else if (!s_opened && t - s_reveal_t0 > OPENING_S) {
        s_reveal_t0 = t - OPENING_S;
    }
    if (t > s_wipe_t0 && !s_opened) {
        s_opened = true;
        timing_add(SPAN_REVEAL_LAG, (int64_t)((s_reveal_t0 - s_wipe_t0) * 1e6));
    }
    if (t <= s_step_at) {
        iris_fx_set(0);
        return;
    }
    s_step_at = t;
    s_radius = iris_radius(t - s_reveal_t0);
    iris_fx_set(s_radius);
    if (s_radius < IRIS_END) return;
    s_wipe_dir = 0;
    s_wipe_edge = -TS_WIPE_BAND_PX;
}

void page_fx_frame(double t, bool loading)
{
    s_frame_t = t;
    iris_fx_catch_up();
    if (s_dots && s_dots_until > 0 && t >= s_dots_until) {
        mark_dots();
        lv_obj_add_flag(s_dots, LV_OBJ_FLAG_HIDDEN);
        s_dots_until = 0;
    }
    if (!s_wipe_dir) return;
    if (s_iris) {
        iris_frame(t, loading);
        return;
    }
    if (loading && s_wipe_edge == TS_H - FIRST_ROWS && t - s_wipe_t0 < 0.6) {
        s_reveal_t0 = t;
        return;
    }
    int e = ts_wipe_edge(t - s_reveal_t0);
    e -= (e + TS_WIPE_BAND_PX) * FIRST_ROWS / (TS_H + TS_WIPE_BAND_PX);
    e &= ~1;
    if (t <= s_step_at) return;
    if (t - s_reveal_t0 < 2 * TS_WIPE_S && e < s_wipe_edge - STEP_ROWS) e = s_wipe_edge - STEP_ROWS;
    if (e == s_wipe_edge) return;
    int y1, y2;
    if (ts_wipe_rows(s_wipe_edge, e, s_wipe_dir, &y1, &y2)) {
        lv_area_t a = {0, y1, SCREEN_W - 1, y2};
        lv_obj_invalidate_area(s_wipe, &a);
    }
    s_step_at = t;
    s_wipe_edge = e;
    if (e <= -TS_WIPE_BAND_PX) s_wipe_dir = 0;
}

void page_go(pages_nav_t *nav, int steps, double t)
{
    if (ts_page_step(nav->pos, nav->n, steps) == nav->pos) return;
    page_fx_leave();
    if (!pages_step(nav, steps)) return;
    wipe_start(steps > 0 ? 1 : -1, t);
    dots_show(nav, t + TS_DOTS_S);
}

void page_jump(pages_nav_t *nav, int pos, double t)
{
    int ahead = nav->n > 0 ? (pos - nav->pos + nav->n) % nav->n : 0;
    int dir = ahead <= nav->n - ahead ? 1 : -1;
    if (pos < 0 || pos >= nav->n || pos == nav->pos) return;
    page_fx_leave();
    if (!pages_goto(nav, pos)) return;
    wipe_start(dir, t);
    dots_show(nav, t + TS_DOTS_S);
}

void page_fx_pause(void)
{
    s_dirty_dots = 0;
    s_kept = false;
    iris_fx_cancel();
    if (s_wipe) s_wipe_dir = 0;
    if (s_dots) {
        lv_obj_delete(s_dots);
        s_dots = NULL;
    }
}
