#include "stats_task.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "bot_view.h"
#include "chase_ctl.h"
#include "diag.h"
#include "diag_refr.h"
#include "display/lv_display_private.h"
#include "ember_client.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "http_conn.h"
#include "iris_fx.h"
#include "moment_view.h"
#include "music_view.h"
#include "ota_client.h"
#include "ota_face.h"
#include "refr_stats.h"
#include "page_fx.h"
#include "timing.h"

static const char *TAG = "cinder";

#define STATS_PERIOD_MS 30000
#define LVGL_STALL_CHECKS 2

static const char *const MOOD_NAMES[] = {"idle", "sleepy", "working", "waiting", "error", "done"};

static double s_fps_since;

static int64_t s_refr_start_us;
static int s_refr_count;
static int64_t s_refr_total_us, s_refr_max_us;
static int s_frame_kind;
typedef struct {
    unsigned frames, gaps, over_33, max_us, hist[65];
} glint_stats_t;

static glint_stats_t s_glint_stats;
static int64_t s_last_glint;

static void glint_ready(int64_t now)
{
    glint_stats_t *g = &s_glint_stats;
    g->frames++;
    int64_t us = now - s_last_glint;
    if (s_last_glint && us < 500000) {
        g->gaps++;
        unsigned ms = (us + 999) / 1000;
        g->hist[ms < 64 ? ms : 64]++;
        if (us > 33333) g->over_33++;
        if (us > g->max_us) g->max_us = us;
    }
    s_last_glint = now;
}

static void log_glint(const glint_stats_t *g, double win)
{
    if (!g->frames) return;
    unsigned p95 = 0, sum = g->hist[0];
    while (p95 < 64 && sum * 100 < g->gaps * 95) sum += g->hist[++p95];
    ESP_LOGI(TAG, "glint refresh: %u steps, %.1f/s, %u gaps, p95 %u%s ms, max %.1f ms, %u over 33.3 ms",
             g->frames, g->frames / win, g->gaps, p95, p95 == 64 ? "+" : "", g->max_us / 1000.0, g->over_33);
}
static refr_stats_t s_refr;
static portMUX_TYPE s_refr_mux = portMUX_INITIALIZER_UNLOCKED;
static EXT_RAM_BSS_ATTR refr_area_t s_refr_areas[LV_INV_BUF_SIZE];
static atomic_uint s_loop_ticks;

static double now_s(void) { return esp_timer_get_time() / 1e6; }

void stats_refr_init(void)
{
    refr_stats_init(&s_refr, esp_timer_get_time());
    diag_attach_refr(&s_refr, &s_refr_mux);
}

static int64_t s_wipe_frame_us, s_wipe_prepared_us;

static int64_t s_last_ready, s_next_ready;

static EXT_RAM_BSS_ATTR int64_t s_arrive_frame_us, s_arrive_prepared_us, s_arrive_ready_us;

static void arrive_prepared(int64_t frame_us)
{
    if (s_arrive_frame_us) timing_add(SPAN_ARRIVE_FRAME, frame_us - s_arrive_frame_us);
    s_arrive_frame_us = frame_us;
    s_arrive_prepared_us = esp_timer_get_time();
}

static void arrive_ready(int64_t now, int64_t drawing_us, int px)
{
    if (!s_arrive_prepared_us || !px) return;
    if (s_arrive_ready_us) timing_add(SPAN_ARRIVE_GAP, now - s_arrive_ready_us);
    timing_add(SPAN_ARRIVE_BUSY, now - s_arrive_frame_us);
    timing_add(SPAN_ARRIVE_PREP, s_arrive_prepared_us - s_arrive_frame_us);
    timing_add(SPAN_ARRIVE_DRAW, drawing_us);
    timing_add(SPAN_ARRIVE_PX, px);
    s_arrive_ready_us = now;
    s_arrive_prepared_us = 0;
}

void stats_frame_prepared(double frame_s, bool wiping, bool arriving)
{
    if (arriving) arrive_prepared((int64_t)(frame_s * 1e6));
    else s_arrive_frame_us = s_arrive_prepared_us = s_arrive_ready_us = 0;
    if (!wiping && !s_last_ready && !s_next_ready) return;
    s_wipe_frame_us = (int64_t)(frame_s * 1e6);
    s_wipe_prepared_us = esp_timer_get_time();
}

void stats_refr_cb(lv_event_t *e)
{
    if (iris_fx_capturing()) return;
    int64_t now = esp_timer_get_time();
    lv_display_t *disp = lv_event_get_current_target(e);
    lv_event_code_t code = lv_event_get_code(e);
    static int64_t io_at, io_us, prev_ready;
    static int flushes;
    if (code == LV_EVENT_FLUSH_WAIT_START || code == LV_EVENT_FLUSH_START) {
        io_at = now;
        if (code == LV_EVENT_FLUSH_START) flushes++;
        return;
    }
    if (code == LV_EVENT_FLUSH_WAIT_FINISH || code == LV_EVENT_FLUSH_FINISH) {
        io_us += now - io_at;
        return;
    }
    if (code == LV_EVENT_REFR_START) {
        io_us = 0;
        flushes = 0;
        s_refr_start_us = now;
        refr_stats_begin(&s_refr, s_frame_kind);
        s_frame_kind = 0;
        return;
    }
    if (code == LV_EVENT_RENDER_START) {
        int n = disp->inv_p > LV_INV_BUF_SIZE ? LV_INV_BUF_SIZE : (int)disp->inv_p;
        for (int i = 0; i < n; i++)
            s_refr_areas[i] = (refr_area_t){disp->inv_areas[i].x1, disp->inv_areas[i].y1, disp->inv_areas[i].x2,
                                            disp->inv_areas[i].y2};
        refr_stats_render(&s_refr, s_refr_areas, disp->inv_area_joined, n);
        return;
    }
    int64_t d = now - s_refr_start_us;
    static double last_wipe;
    static int strip;
    static int64_t prev_frame;
    double wipe = page_fx_wipe_start();
    int px = (int)s_refr.cur_px, sent, sends;
    bool iris = iris_fx_sent(&sent, &sends);
    if (iris) px = sent, flushes = sends;
    arrive_ready(now, d, px ? px + (iris ? 0 : sent) : 0);
    if (s_refr.cur_px >= 140000) timing_add(SPAN_LARGE, d);
    if (s_refr.cur_px >= 200000) timing_add(SPAN_FULL, d);
    if (wipe && px) {
        s_last_ready = s_next_ready = 0;
        if (wipe != last_wipe) {
            timing_add(SPAN_SWITCH, now - (int64_t)(wipe * 1e6));
            timing_add(SPAN_FIRST_DRAW, d);
            strip = 0;
            prev_frame = s_wipe_frame_us;
            prev_ready = iris ? now : 0;
        } else {
            timing_add(SPAN_WIPE, d);
            timing_add(SPAN_WIPE_PX, px);
            timing_add(SPAN_WIPE_SENDS, flushes);
            if (strip < SPAN_GAPS && prev_ready) timing_add(SPAN_STRIP_GAP + strip, now - prev_ready);
            if (strip >= SPAN_STRIPS) strip++;
            else {
                timing_add(SPAN_STRIP_DRAW + strip, d);
                if (s_wipe_prepared_us) {
                    timing_add(SPAN_STRIP_PREP + strip, s_wipe_prepared_us - s_wipe_frame_us);
                    if (prev_frame) timing_add(SPAN_STRIP_FRAME + strip, s_wipe_frame_us - prev_frame);
                }
                strip++;
            }
            prev_frame = s_wipe_prepared_us ? s_wipe_frame_us : 0;
            if (s_wipe_prepared_us) {
                timing_add(SPAN_WIPE_PREP, s_wipe_prepared_us - s_wipe_frame_us);
                timing_add(SPAN_WIPE_WAIT, s_refr_start_us - s_wipe_prepared_us);
            }
            timing_add(flushes > 1 ? SPAN_WIPE_MULTI : SPAN_WIPE_ONE, d);
            timing_add(SPAN_WIPE_IO, io_us);
            timing_add(SPAN_WIPE_CPU, d - io_us);
            if (prev_ready) timing_add(SPAN_WIPE_GAP, now - prev_ready);
            prev_ready = now;
        }
        last_wipe = wipe;
    } else if (!wipe && last_wipe && px) {
        timing_add(SPAN_WIPE_LAST, d);
        if (s_wipe_prepared_us) {
            timing_add(SPAN_LAST_PREP, s_wipe_prepared_us - s_wipe_frame_us);
            timing_add(SPAN_LAST_WAIT, s_refr_start_us - s_wipe_prepared_us);
        }
        timing_add(SPAN_LAST_IO, io_us);
        timing_add(s_refr.cur & 1 ? SPAN_LAST_POSE : SPAN_LAST_PLAIN, d);
        timing_add(flushes > 1 ? SPAN_LAST_MULTI : SPAN_LAST_ONE, d);
        if (prev_ready) timing_add(SPAN_LAST_GAP, now - prev_ready);
        s_last_ready = now;
        timing_add(SPAN_REVEAL, now - (int64_t)(last_wipe * 1e6));
        last_wipe = 0;
    } else if (s_last_ready && s_refr.cur_px) {
        if (s_wipe_prepared_us && s_wipe_frame_us >= s_last_ready) {
            timing_add(SPAN_NEXT_IDLE, s_wipe_frame_us - s_last_ready);
            timing_add(SPAN_NEXT_PREP, s_wipe_prepared_us - s_wipe_frame_us);
            timing_add(SPAN_NEXT_WAIT, s_refr_start_us - s_wipe_prepared_us);
        }
        timing_add(s_refr.cur & 1 ? SPAN_NEXT_POSE : SPAN_NEXT_PLAIN, d);
        timing_add(SPAN_NEXT_DRAW, d);
        timing_add(SPAN_NEXT_GAP, now - s_last_ready);
        s_last_ready = 0;
        s_next_ready = now;
    } else if (s_last_ready && s_wipe_prepared_us) {
        timing_add(SPAN_NEXT_EMPTY, now - s_last_ready);
    } else if (s_next_ready && s_refr.cur_px) {
        if (s_wipe_prepared_us && s_wipe_frame_us >= s_next_ready) {
            timing_add(SPAN_AFTER_IDLE, s_wipe_frame_us - s_next_ready);
            timing_add(SPAN_AFTER_PREP, s_wipe_prepared_us - s_wipe_frame_us);
        }
        timing_add(SPAN_AFTER_DRAW, d);
        timing_add(SPAN_AFTER_GAP, now - s_next_ready);
        s_next_ready = 0;
    }
    s_wipe_prepared_us = 0;
    bool glint = bot_view_take_glint_draw();
    taskENTER_CRITICAL(&s_refr_mux);
    bool drew = refr_stats_end(&s_refr, d);
    if (drew && glint) glint_ready(now);
    s_refr_count++;
    s_refr_total_us += d;
    if (d > s_refr_max_us) s_refr_max_us = d;
    taskEXIT_CRITICAL(&s_refr_mux);
    if (drew) ota_client_note_frame();
    diag_note_frame(d);
}

void stats_note_loop(void) { atomic_fetch_add_explicit(&s_loop_ticks, 1, memory_order_relaxed); }

void stats_note_frame_kind(int kind) { s_frame_kind |= kind; }

void stats_fps_start(void) { s_fps_since = now_s(); }

static void lvgl_stall_check(void)
{
    static unsigned last;
    static int same;
    unsigned tick = atomic_load(&s_loop_ticks);
    if (tick != last || ota_client_verifying() || ota_face_requested()) same = 0;
    else same++;
    last = tick;
    if (same > LVGL_STALL_CHECKS) return;
    int s = LVGL_STALL_CHECKS * STATS_PERIOD_MS / 1000;
    switch (diag_stall_check(same == LVGL_STALL_CHECKS)) {
    case DEV_STALL_ABORT:
        ESP_LOGE(TAG, "LVGL loop stalled for %d s: restarting", s);
        abort();
    case DEV_STALL_LOG:
        ESP_LOGE(TAG, "LVGL loop stalled for %d s: not restarting (%d stall resets in a row)", s, DEV_STALL_MAX_RESETS);
        break;
    case DEV_STALL_NONE:
        break;
    }
}

static void stats_task(void *arg)
{
    (void)arg;
    static EXT_RAM_BSS_ATTR http_conn_stats_t prev, ns;
    static EXT_RAM_BSS_ATTR refr_kind_t kc[REFR_KINDS], kt;
    static EXT_RAM_BSS_ATTR dev_wifi_t w;
    int failed_logged = 0, refused_logged = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(STATS_PERIOD_MS));
        diag_track();
        chase_ctl_orbit_reap();
        double t = now_s();
        stats_sample_t app = stats_app_sample();
        static glint_stats_t glint;
        taskENTER_CRITICAL(&s_refr_mux);
        glint = s_glint_stats;
        memset(&s_glint_stats, 0, sizeof s_glint_stats);
        int n = s_refr_count;
        int64_t total = s_refr_total_us, mx = s_refr_max_us;
        s_refr_count = 0;
        s_refr_total_us = s_refr_max_us = 0;
        int64_t win_us = refr_stats_take(&s_refr, esp_timer_get_time(), kc, &kt);
        taskEXIT_CRITICAL(&s_refr_mux);
        http_conn_get_stats(&ns);
        ESP_LOGI(TAG, "pose redraws %.1f/s | screen refreshes %d, avg %.1f ms, max %.1f ms | mood %s | page %d",
                 app.frames / (t - s_fps_since), n, n ? total / 1000.0 / n : 0.0, mx / 1000.0, MOOD_NAMES[app.mood],
                 app.page);
        ESP_LOGI(TAG, "glint chase: phase %d, working %.0f of %.0f s, laps %d, eyes %d fps", app.chase_phase,
                 app.chase_work_s, app.chase_wait_s, app.chase_laps, app.chase_fps);
        int moments, bake_ms, failed, refused;
        moment_view_stats(&moments, &bake_ms, &failed, &refused);
        ESP_LOGI(TAG, "weather moments: %d shown, last bake %d ms", moments, bake_ms);
        if (failed > failed_logged) ESP_LOGE(TAG, "weather moments: %d starts since boot without the PSRAM arena or the bake task", failed);
        failed_logged = failed;
        if (refused > refused_logged) ESP_LOGE(TAG, "weather moments: %d clouds since boot refused by wx_cloud_shape, drawn blank", refused);
        refused_logged = refused;
        int music, paint_ms;
        music_view_stats(&music, &paint_ms);
        ESP_LOGI(TAG, "music moments: %d shown, sprites painted at boot in %d ms", music, paint_ms);
        static const char *const KIND[4] = {"other", "pose", "glint", "pose+glint"};
        for (int i = 0; i < REFR_KINDS; i++)
            if (kc[i].n)
                ESP_LOGI(TAG, "refresh %s: %d, avg %.1f ms, max %.1f ms, avg %lld px, max %d areas", KIND[i], kc[i].n,
                         kc[i].us / 1000.0 / kc[i].n, kc[i].us_max / 1000.0, kc[i].px / kc[i].n, kc[i].areas_max);
        double win = win_us > 0 ? win_us / 1e6 : 1;
        log_glint(&glint, win);
        ESP_LOGI(TAG, "invalidated: %lld areas (%.1f/s), %lld px (%.0f px/s) in %d refreshes over %.0f s", kt.areas,
                 kt.areas / win, kt.px, kt.px / win, kt.n, win);
        ESP_LOGI(TAG, "net: %" PRIu32 " req (%" PRIu32 " x 304), %" PRIu32 " B in, %" PRIu32 " failed, %" PRIu32
                 " retried, %" PRIu32 " new connections | internal free %u B (largest %u B) | PSRAM free %u KB",
                 ns.requests - prev.requests, ns.not_modified - prev.not_modified, ns.rx_bytes - prev.rx_bytes,
                 ns.failures - prev.failures, ns.retries - prev.retries,
                 ns.connects - prev.connects, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                 (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
        int rssi = 0;
        bool assoc = ember_client_rssi(&rssi);
        ember_client_wifi(&w);
        ESP_LOGI(TAG, "wifi: RSSI %d dBm (min %d), channel %d, %" PRIu32 " disconnects (last reason %d), %u beacon timeouts",
                 assoc ? rssi : 0, w.has_rssi_min ? w.rssi_min : 0, w.channel, w.disconnects, w.last_reason,
                 ember_client_beacon_timeouts());
        static EXT_RAM_BSS_ATTR char stacks[DIAG_STACKS_LINE_MAX];
        diag_stacks_line(stacks);
        ESP_LOGI(TAG, "stack free B: %s", stacks);
        lvgl_stall_check();
        prev = ns;
        s_fps_since = t;
    }
}

void stats_task_start(void)
{
    if (xTaskCreatePinnedToCoreWithCaps(stats_task, "stats", 4352, NULL, 1, NULL, tskNO_AFFINITY, MALLOC_CAP_SPIRAM) != pdPASS)
        ESP_LOGE(TAG, "stats task not created");
}
