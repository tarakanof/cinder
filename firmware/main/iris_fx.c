#include "iris_fx.h"

#include <string.h>

#include "core/lv_refr_private.h"
#include "display/lv_display_private.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "iris.h"
#include "misc/lv_area_private.h"
#include "timing.h"

_Static_assert(IRIS_RECTS < LV_INV_BUF_SIZE, "a refresh holds every ring rectangle and one more");

static lv_display_t *s_disp;
static uint16_t *s_old;
static bool s_on, s_capturing, s_captured;
static int s_radius, s_shown;

static bool clip_revealed(lv_area_t *a, int r)
{
    if (r <= 0) return false;
    const lv_area_t box = {(IRIS_CX - r) & ~1, (IRIS_CY - r) & ~1, (IRIS_CX + r) | 1, (IRIS_CY + r) | 1};
    if (!lv_area_intersect(a, a, &box)) return false;
    int dx = a->x1 > IRIS_CX ? a->x1 - IRIS_CX : a->x2 < IRIS_CX ? IRIS_CX - a->x2 - 1 : 0;
    int dy = a->y1 > IRIS_CY ? a->y1 - IRIS_CY : a->y2 < IRIS_CY ? IRIS_CY - a->y2 - 1 : 0;
    return dx * dx + dy * dy <= r * r;
}

static bool in_ring(const lv_area_t *a, const iris_rect_t *ring, int n)
{
    for (int i = 0; i < n; i++)
        if (a->x1 >= ring[i].x1 && a->y1 >= ring[i].y1 && a->x2 <= ring[i].x2 && a->y2 <= ring[i].y2) return true;
    return false;
}

static void take_damage(void)
{
    iris_rect_t ring[IRIS_RECTS];
    int from = s_capturing ? 0 : s_shown, to = s_capturing ? s_on ? s_shown : IRIS_END : s_radius, m = 0;
    int n = iris_rects(from, to, ring);
    for (uint32_t i = 0; !s_capturing && i < s_disp->inv_p; i++) {
        lv_area_t a = s_disp->inv_areas[i];
        if (!s_disp->inv_area_joined[i] && clip_revealed(&a, from - IRIS_BAND) && !in_ring(&a, ring, n)) s_disp->inv_areas[m++] = a;
    }
    if (m + n > LV_INV_BUF_SIZE) {
        for (int i = 1; i < m; i++) lv_area_join(&s_disp->inv_areas[0], &s_disp->inv_areas[0], &s_disp->inv_areas[i]);
        m = 1;
    }
    for (int i = 0; i < n; i++) s_disp->inv_areas[m++] = (lv_area_t){ring[i].x1, ring[i].y1, ring[i].x2, ring[i].y2};
    memset(s_disp->inv_area_joined, 0, sizeof s_disp->inv_area_joined);
    s_disp->inv_p = (uint32_t)m;
    if (s_capturing) {
        s_captured = true;
        return;
    }
    s_shown = s_radius;
    if (s_shown >= IRIS_END) s_on = false;
}

static void refresh_cb(lv_event_t *e)
{
    if (!s_on && !s_capturing) return;
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_RENDER_START) {
        take_damage();
        return;
    }
    /* Mixing while the other buffer is still being sent hides its cost; a single buffer is free only at the flush. */
    if (!s_on || code != (lv_display_is_double_buffered(s_disp) ? LV_EVENT_FLUSH_WAIT_START : LV_EVENT_FLUSH_START)) return;
    const lv_area_t *a = &s_disp->refreshed_area;
    iris_rect_t r = {a->x1, a->y1, a->x2, a->y2};
    int64_t t0 = timing_now();
    iris_blend((uint16_t *)s_disp->buf_act->data, s_old, &r, s_shown);
    timing_add(SPAN_IRIS_MIX, timing_now() - t0);
}

static void keep_cb(lv_display_t *disp, const lv_area_t *a, uint8_t *px)
{
    size_t w = (size_t)lv_area_get_width(a) * 2;
    for (int y = a->y1; y <= a->y2; y++, px += w) memcpy(s_old + y * IRIS_W + a->x1, px, w);
    lv_display_flush_ready(disp);
}

void iris_fx_init(lv_display_t *disp)
{
    s_disp = disp;
    s_old = heap_caps_malloc(IRIS_W * IRIS_H * 2, MALLOC_CAP_SPIRAM);
    if (!s_old) ESP_LOGW("cinder", "no memory for the iris reveal: pages change with the strip wipe");
    lv_display_add_event_cb(disp, refresh_cb, LV_EVENT_RENDER_START, NULL);
    lv_display_add_event_cb(disp, refresh_cb, LV_EVENT_FLUSH_WAIT_START, NULL);
    lv_display_add_event_cb(disp, refresh_cb, LV_EVENT_FLUSH_START, NULL);
}

bool iris_fx_capture(void)
{
    if (!s_old) return false;
    if (s_on && s_shown <= 0) return true;
    int64_t t0 = timing_now();
    lv_display_flush_cb_t flush = s_disp->flush_cb;
    s_captured = false;
    s_capturing = true;
    lv_display_set_flush_cb(s_disp, keep_cb);
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(s_disp);
    lv_display_set_flush_cb(s_disp, flush);
    s_capturing = false;
    timing_add(SPAN_IRIS_KEEP, timing_now() - t0);
    return s_captured;
}

bool iris_fx_capturing(void) { return s_capturing; }

void iris_fx_start(void)
{
    s_on = true;
    s_radius = s_shown = 0;
}

void iris_fx_set(int radius)
{
    static const lv_area_t corner = {0, 0, 1, 1};
    if (!s_on || radius <= s_radius) return;
    s_radius = radius;
    lv_inv_area(s_disp, &corner);
}

void iris_fx_cancel(void)
{
    if (!s_on) return;
    s_on = false;
    lv_obj_invalidate(lv_screen_active());
}
