#include "iris_fx.h"

#include <string.h>

#include "core/lv_refr_private.h"
#include "display/lv_display_private.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "iris.h"
#include "misc/lv_area_private.h"
#include "timing.h"

#define BAND_ROWS 60
#define LATER 20
#define SEND_PX 2100

static lv_display_t *s_disp;
static uint16_t *s_old, *s_new, *s_keep;
static EXT_RAM_BSS_ATTR uint8_t s_map[IRIS_MAP_BYTES];
static iris_pages_t s_pages;
static lv_display_flush_cb_t s_flush;
static bool s_on, s_capturing, s_running, s_through;
static int s_radius, s_shown, s_drawn_rows, s_px, s_sends, s_new_px;
static EXT_RAM_BSS_ATTR lv_area_t s_later[LATER], s_redo[LATER];
static int s_later_n, s_redo_n;

static bool reaches(const lv_area_t *a, int r)
{
    int dx = a->x1 > IRIS_CX ? a->x1 - IRIS_CX : a->x2 < IRIS_CX ? IRIS_CX - a->x2 - 1 : 0;
    int dy = a->y1 > IRIS_CY ? a->y1 - IRIS_CY : a->y2 < IRIS_CY ? IRIS_CY - a->y2 - 1 : 0;
    return r > 0 && dx * dx + dy * dy < r * r;
}

static lv_area_t disc_box(int r)
{
    lv_area_t a = {(IRIS_CX - r) & ~1, (IRIS_CY - r) & ~1, (IRIS_CX + r) | 1, (IRIS_CY + r) | 1};
    const lv_area_t frame = {0, 0, IRIS_W - 1, IRIS_H - 1};
    lv_area_intersect(&a, &a, &frame);
    return a;
}

static void add_area(lv_area_t *list, int *n, int cap, const lv_area_t *a, uint32_t worth)
{
    for (int i = 0; i < *n; i++) {
        lv_area_t both;
        lv_area_join(&both, &list[i], a);
        bool full = *n == cap && i == cap - 1;
        if (!full && lv_area_get_size(&both) > lv_area_get_size(&list[i]) + lv_area_get_size(a) + worth) continue;
        list[i] = both;
        return;
    }
    list[(*n)++] = *a;
}

static void send_again(const lv_area_t *changed)
{
    lv_area_t a = *changed, open = disc_box(s_shown > IRIS_BAND ? s_shown - IRIS_BAND : 0);
    if (reaches(&a, s_shown - IRIS_BAND) && lv_area_intersect(&a, &a, &open)) add_area(s_redo, &s_redo_n, LATER, &a, SEND_PX);
}

static int plan_bands(lv_area_t out[2])
{
    int from = s_drawn_rows, to = from + (from ? BAND_ROWS : BAND_ROWS - 4) / 2, n = 0;
    if (to < s_radius) to = s_radius;
    if (to > IRIS_CY) to = IRIS_CY;
    to = (to + 1) & ~1;
    if (from >= IRIS_CY) return 0;
    int top = (IRIS_CY - to) & ~1, bottom = (IRIS_CY + to + 1) & ~1;
    if (top < 0) top = 0;
    if (bottom > IRIS_H) bottom = IRIS_H;
    if (!from) {
        out[n++] = (lv_area_t){0, top, IRIS_W - 1, bottom - 1};
    } else {
        int old_top = (IRIS_CY - from) & ~1, old_bottom = (IRIS_CY + from + 1) & ~1;
        if (top < old_top) out[n++] = (lv_area_t){0, top, IRIS_W - 1, old_top - 1};
        if (bottom > old_bottom) out[n++] = (lv_area_t){0, old_bottom, IRIS_W - 1, bottom - 1};
    }
    s_drawn_rows = to;
    return n;
}

static void plan_drawing(void)
{
    lv_area_t *inv = s_disp->inv_areas;
    uint32_t n = s_disp->inv_p;
    int m = 0;
    lv_area_t ready = {0, (IRIS_CY - s_drawn_rows) & ~1, IRIS_W - 1, ((IRIS_CY + s_drawn_rows + 1) & ~1) - 1};
    if (s_running && s_drawn_rows) {
        for (uint32_t i = 0; i < n; i++) {
            lv_area_t a = inv[i];
            if (!s_disp->inv_area_joined[i] && lv_area_intersect(&a, &a, &ready)) add_area(s_later, &s_later_n, LATER, &a, 0);
        }
        int kept = 0;
        for (int i = 0; i < s_later_n; i++) {
            lv_area_t a = s_later[i];
            if (!reaches(&a, s_radius)) {
                s_later[kept++] = a;
                continue;
            }
            inv[m++] = a;
            send_again(&a);
        }
        s_later_n = kept;
    }
    if (s_running) m += plan_bands(&inv[m]);
    s_new_px = 0;
    for (int i = 0; i < m; i++) s_new_px += (int)lv_area_get_size(&inv[i]);
    memset(s_disp->inv_area_joined, 0, sizeof s_disp->inv_area_joined);
    s_disp->inv_p = (uint32_t)m;
}

static void wait_sent(void)
{
    lv_display_send_event(s_disp, LV_EVENT_FLUSH_WAIT_START, NULL);
    while (s_disp->flushing) {}
    lv_display_send_event(s_disp, LV_EVENT_FLUSH_WAIT_FINISH, NULL);
}

static struct {
    SemaphoreHandle_t go, done;
    uint16_t *out;
    iris_rect_t r;
    int radius;
} s_half;

static void half_task(void *arg)
{
    (void)arg;
    for (;;) {
        xSemaphoreTake(s_half.go, portMAX_DELAY);
        iris_mix(s_half.out, s_half.r.x2 - s_half.r.x1 + 1, &s_pages, &s_half.r, s_half.radius);
        xSemaphoreGive(s_half.done);
    }
}

static void mix_stripe(uint16_t *px, const iris_rect_t *r)
{
    int w = r->x2 - r->x1 + 1, mid = (r->y1 + r->y2 + 1) / 2;
    iris_rect_t top = {r->x1, r->y1, r->x2, mid - 1};
    s_half.r = (iris_rect_t){r->x1, mid, r->x2, r->y2};
    s_half.out = px + (mid - r->y1) * w;
    s_half.radius = s_shown;
    xSemaphoreGive(s_half.go);
    iris_mix(px, w, &s_pages, &top, s_shown);
    xSemaphoreTake(s_half.done, portMAX_DELAY);
}

static void send(const iris_rect_t *r)
{
    int w = r->x2 - r->x1 + 1, rows = (int)(s_disp->buf_act->data_size / 2) / w & ~1;
    bool pair = lv_display_is_double_buffered(s_disp);
    for (int y = r->y1; y <= r->y2; y += rows) {
        iris_rect_t part = {r->x1, y, r->x2, y + rows - 1 < r->y2 ? y + rows - 1 : r->y2};
        uint8_t *px = s_disp->buf_act->data;
        lv_draw_buf_reshape(s_disp->buf_act, LV_COLOR_FORMAT_RGB565, (uint32_t)w, (uint32_t)(part.y2 - part.y1 + 1), LV_STRIDE_AUTO);
        if (!pair) wait_sent();
        int64_t t0 = timing_now();
        mix_stripe((uint16_t *)px, &part);
        timing_add(SPAN_IRIS_MIX, timing_now() - t0);
        if (pair) wait_sent();
        lv_area_t a = {part.x1, part.y1, part.x2, part.y2};
        s_disp->flushing = 1;
        lv_display_send_event(s_disp, LV_EVENT_FLUSH_START, &a);
        s_flush(s_disp, &a, px);
        lv_display_send_event(s_disp, LV_EVENT_FLUSH_FINISH, &a);
        if (pair) s_disp->buf_act = s_disp->buf_act == s_disp->buf_1 ? s_disp->buf_2 : s_disp->buf_1;
        s_px += (int)lv_area_get_size(&a);
        s_sends++;
    }
}

static void finish(void)
{
    s_on = s_running = false;
    lv_display_set_flush_cb(s_disp, s_flush);
}

static void send_mix(void)
{
    iris_rect_t ring[IRIS_RECTS];
    int n = iris_rects(s_shown, s_radius, ring);
    s_shown = s_radius;
    for (int i = 0; i < s_redo_n; i++) {
        const lv_area_t *a = &s_redo[i];
        bool covered = false;
        for (int k = 0; k < n && !covered; k++)
            covered = a->x1 >= ring[k].x1 && a->y1 >= ring[k].y1 && a->x2 <= ring[k].x2 && a->y2 <= ring[k].y2;
        if (!covered) send(&(iris_rect_t){a->x1, a->y1, a->x2, a->y2});
    }
    s_redo_n = 0;
    for (int i = 0; i < n; i++) send(&ring[i]);
    if (s_shown >= IRIS_END) finish();
}

static void refresh_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (s_capturing) return;
    static int64_t started;
    if (code == LV_EVENT_REFR_START) {
        started = timing_now();
        s_through = s_on;
        s_px = s_sends = 0;
    }
    if (!s_on) return;
    if (code == LV_EVENT_RENDER_START) plan_drawing();
    if (code != LV_EVENT_REFR_READY || !s_running) return;
    timing_add(SPAN_IRIS_NEW, timing_now() - started);
    timing_add(SPAN_IRIS_NEW_PX, s_new_px);
    send_mix();
}

static void keep_cb(lv_display_t *disp, const lv_area_t *a, uint8_t *px)
{
    size_t w = (size_t)lv_area_get_width(a) * 2;
    for (int y = a->y1; y <= a->y2; y++, px += w) memcpy(s_keep + y * IRIS_W + a->x1, px, w);
    lv_display_flush_ready(disp);
}

void iris_fx_init(lv_display_t *disp)
{
    s_disp = disp;
    s_old = heap_caps_malloc(IRIS_W * IRIS_H * 2, MALLOC_CAP_SPIRAM);
    s_new = s_old ? heap_caps_malloc(IRIS_W * IRIS_H * 2, MALLOC_CAP_SPIRAM) : NULL;
    iris_map(s_map);
    s_pages = (iris_pages_t){s_new, s_old, s_map};
    s_half.go = xSemaphoreCreateBinary();
    s_half.done = xSemaphoreCreateBinary();
    bool ready = s_new && s_half.go && s_half.done &&
                 xTaskCreatePinnedToCoreWithCaps(half_task, "iris", 2560, NULL, 6, NULL, 1, MALLOC_CAP_SPIRAM) == pdPASS;
    if (!ready) {
        heap_caps_free(s_new);
        heap_caps_free(s_old);
        s_old = NULL;
        ESP_LOGW("cinder", "no memory for the iris reveal: pages change with the strip wipe");
        return;
    }
    lv_display_add_event_cb(disp, refresh_cb, LV_EVENT_REFR_START, NULL);
    lv_display_add_event_cb(disp, refresh_cb, LV_EVENT_RENDER_START, NULL);
    lv_display_add_event_cb(disp, refresh_cb, LV_EVENT_REFR_READY, NULL);
}

static bool capture_page(void)
{
    lv_obj_update_layout(lv_screen_active());
    lv_obj_update_layout(lv_layer_top());
    if (s_disp->inv_p) lv_refr_now(s_disp);
    s_flush = s_disp->flush_cb;
    s_keep = s_old;
    s_capturing = true;
    lv_display_set_flush_cb(s_disp, keep_cb);
    lv_area_t a = disc_box(IRIS_R);
    bool drawn = lv_inv_area(s_disp, &a) == LV_RESULT_OK && s_disp->inv_p > 0;
    lv_refr_now(s_disp);
    lv_display_set_flush_cb(s_disp, s_flush);
    s_capturing = false;
    return drawn;
}

static void capture_mix(void)
{
    iris_rect_t r[IRIS_RECTS];
    int n = iris_rects(0, s_shown, r);
    for (int i = 0; i < n; i++) iris_mix(s_old + r[i].y1 * IRIS_W + r[i].x1, IRIS_W, &s_pages, &r[i], s_shown);
}

bool iris_fx_capture(void)
{
    if (!s_old) return false;
    int64_t t0 = timing_now();
    if (s_on) capture_mix();
    bool kept = s_on || capture_page();
    timing_add(SPAN_IRIS_KEEP, timing_now() - t0);
    return kept;
}

bool iris_fx_capturing(void) { return s_capturing; }

void iris_fx_start(void)
{
    s_keep = s_new;
    lv_display_set_flush_cb(s_disp, keep_cb);
    s_on = true;
    s_running = false;
    s_radius = s_shown = s_drawn_rows = s_later_n = s_redo_n = 0;
}

void iris_fx_set(int radius)
{
    static const lv_area_t corner = {0, 0, 1, 1};
    if (!s_on) return;
    s_running = true;
    if (radius > s_radius) s_radius = radius;
    lv_inv_area(s_disp, &corner);
}

uint16_t *iris_fx_frame(int *radius)
{
    *radius = s_radius;
    return s_on && s_running ? s_new : NULL;
}

void iris_fx_painted(const lv_area_t *a) { send_again(a); }

void iris_fx_cancel(void)
{
    if (!s_on) return;
    finish();
    lv_obj_invalidate(lv_screen_active());
}

bool iris_fx_sent(int *px, int *sends)
{
    *px = s_px;
    *sends = s_sends;
    return s_through;
}
