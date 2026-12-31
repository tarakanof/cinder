#include "iris_fx.h"

#include <stdatomic.h>
#include <string.h>

#include "core/lv_refr_private.h"
#include "display/lv_display_private.h"
#include "bot_paint.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "iris.h"
#include "misc/lv_area_private.h"
#include "timing.h"
#include "two_core.h"

#define BAND_ROWS 60
#define LATER 20
#define REDO 32
#define DUE_BLOCKS ((IRIS_H + 7) / 8)
#define PAGE_ROWS 8
#define MIX_ROWS 4
#define STRIPES 12
#define BAND_LEAD 48
#define BAND_WAITS 2
#define BUSY_PX 18000

static lv_display_t *s_disp;
static uint16_t *s_old, *s_new, *s_keep;
static EXT_RAM_BSS_ATTR uint8_t s_map[IRIS_MAP_BYTES];
static iris_pages_t s_pages;
static lv_display_flush_cb_t s_flush;
static bool s_on, s_capturing, s_running, s_through;
static int s_radius, s_shown, s_drawn_rows, s_waited, s_busy_px, s_px, s_sends, s_new_px;
static EXT_RAM_BSS_ATTR lv_area_t s_later[LATER], s_redo[REDO];
static EXT_RAM_BSS_ATTR iris_rect_t s_ring[IRIS_RECTS], s_rest[IRIS_REST];
static int s_later_n, s_redo_n;
static EXT_RAM_BSS_ATTR iris_rect_t s_swept[BP_BOXES];
static int s_swept_n;
static const bot_view_sweep_ops_t *s_ops;
static bool s_sweeping;
static const bot_view_sweep_ops_t *s_page_ops;
static const bot_view_rows_ops_t *s_due;
static bool s_due_open;
static int s_due_from;
enum { DUE, PAINTING, PAINTED };
static atomic_int s_block[DUE_BLOCKS];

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
    if (reaches(&a, s_shown - IRIS_BAND) && lv_area_intersect(&a, &a, &open)) add_area(s_redo, &s_redo_n, REDO, &a, IRIS_SEND_PX);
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

static bool band_waits(int busy_px)
{
    if (busy_px < BUSY_PX || s_drawn_rows >= IRIS_CY || s_drawn_rows < s_radius + BAND_LEAD || s_waited >= BAND_WAITS) return false;
    s_waited++;
    return true;
}

/* False: the block is not this core's to paint. */
static bool due_block(int i)
{
    int state = DUE, from = i * s_due->step, to = from + s_due->step;
    if (!atomic_compare_exchange_strong(&s_block[i], &state, PAINTING)) return false;
    s_due->rows(from, to < IRIS_H ? to : IRIS_H);
    atomic_store(&s_block[i], PAINTED);
    return true;
}

/* While the other core paints a block these rows need, this one paints blocks further down. */
static void due_rows(int from, int end)
{
    int step = s_due->step, all = (IRIS_H + step - 1) / step, last = (end - 1) / step, ahead = last + 1;
    for (int i = from / step; i <= last; i++) {
        if (due_block(i)) continue;
        while (atomic_load(&s_block[i]) != PAINTED)
            if (ahead < all) due_block(ahead++);
    }
}

static void due_open(void)
{
    if (s_due && !s_due_open) s_due->begin();
    s_due_open = s_due != NULL;
}

static void due_close(bool last)
{
    if (s_due_open) s_due->end(last);
    s_due_open = false;
    if (last) s_due = NULL;
}

static void due_blocks(const void *job, int from, int end)
{
    (void)job;
    for (int i = from; i < end; i++) due_block(s_due_from + i);
}

static void due_paint(int y1, int y2)
{
    due_open();
    s_due_from = y1 / s_due->step;
    two_core_start(due_blocks, NULL, y2 / s_due->step - s_due_from + 1, 1);
    two_core_finish();
}

static void due_now(void)
{
    if (!s_due) return;
    due_paint(0, IRIS_H - 1);
    due_close(true);
}

bool iris_fx_drawn(lv_area_t *rows)
{
    *rows = (lv_area_t){0, (IRIS_CY - s_drawn_rows) & ~1, IRIS_W - 1, ((IRIS_CY + s_drawn_rows + 1) & ~1) - 1};
    return s_drawn_rows > 0;
}

static void plan_drawing(void)
{
    lv_area_t *inv = s_disp->inv_areas;
    uint32_t n = s_disp->inv_p;
    int m = 0;
    lv_area_t ready;
    if (iris_fx_drawn(&ready) && s_running) {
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
    s_new_px = 0;
    for (int i = 0; i < m; i++) s_new_px += (int)lv_area_get_size(&inv[i]);
    int bands = s_running && !band_waits(s_new_px + s_busy_px) ? plan_bands(&inv[m]) : 0;
    for (int i = 0; i < bands; i++) s_new_px += (int)lv_area_get_size(&inv[m++]);
    s_busy_px = 0;
    memset(s_disp->inv_area_joined, 0, sizeof s_disp->inv_area_joined);
    s_disp->inv_p = (uint32_t)m;
    for (int i = 0; i < m && s_due; i++) due_paint(inv[i].y1, inv[i].y2);
    due_close(false);
}

typedef struct {
    iris_rect_t r;
    uint16_t *px;
    int from, end;
    atomic_int left;
} stripe_t;

/* Stripes that share a draw buffer: mixed as one job, each sent once its rows are mixed. */
typedef struct {
    lv_draw_buf_t *buf;
    int n, out, rows, px;
    stripe_t s[STRIPES];
} batch_t;

static batch_t s_batch[2];
static int s_at;
static bool s_filling, s_mixing;
static lv_draw_buf_t *s_wire;

static void mix_stripe(const stripe_t *s, int from, int end)
{
    int w = s->r.x2 - s->r.x1 + 1;
    uint16_t *out = s->px + from * w;
    const iris_rect_t r = {s->r.x1, s->r.y1 + from, s->r.x2, s->r.y1 + end - 1};
    if (s_sweeping) {
        s_ops->paint(out, &r);
        iris_wire(out, out, w * (end - from));
        return;
    }
    if (s_due) due_rows(r.y1, r.y2 + 1);
    iris_mix_wire(out, w, &s_pages, &r);
}

static void mix_rows(const void *job, int from, int end)
{
    (void)job;
    stripe_t *s = s_batch[s_at].s;
    for (int to; from < end; from = to, s++) {
        while (s->end <= from) s++;
        to = end < s->end ? end : s->end;
        mix_stripe(s, from - s->from, to - s->from);
        atomic_fetch_sub(&s->left, to - from);
    }
}

static lv_draw_buf_t *other_buf(const lv_draw_buf_t *buf)
{
    return lv_display_is_double_buffered(s_disp) && buf == s_disp->buf_1 ? s_disp->buf_2 : s_disp->buf_1;
}

/* The adapter would swap the bytes of the whole stripe on this core first, with nothing on the wire: RGB565_SWAPPED says it is done. */
static void flush(const stripe_t *s, lv_draw_buf_t *buf)
{
    lv_area_t a = {s->r.x1, s->r.y1, s->r.x2, s->r.y2};
    lv_color_format_t format = s_disp->color_format;
    s_disp->buf_act = s_wire = buf;
    lv_draw_buf_reshape(buf, LV_COLOR_FORMAT_RGB565, (uint32_t)lv_area_get_width(&a), (uint32_t)lv_area_get_height(&a), LV_STRIDE_AUTO);
    s_disp->flushing = 1;
    lv_display_send_event(s_disp, LV_EVENT_FLUSH_START, &a);
    s_disp->color_format = LV_COLOR_FORMAT_RGB565_SWAPPED;
    (s_sweeping ? s_disp->flush_cb : s_flush)(s_disp, &a, (uint8_t *)s->px);
    s_disp->color_format = format;
    lv_display_send_event(s_disp, LV_EVENT_FLUSH_FINISH, &a);
    s_px += (int)lv_area_get_size(&a);
    s_sends++;
}

/* Puts the next stripe on the wire if that is free and the stripe is mixed. */
static void feed(void)
{
    if (s_disp->flushing) return;
    batch_t *b = &s_batch[s_at ^ 1];
    if (b->out == b->n) b = &s_batch[s_at];
    if (b->out < b->n && !atomic_load(&b->s[b->out].left)) {
        flush(&b->s[b->out], b->buf);
        b->out++;
    }
}

static void wait_sent(void)
{
    lv_display_send_event(s_disp, LV_EVENT_FLUSH_WAIT_START, NULL);
    while (s_disp->flushing) {}
    lv_display_send_event(s_disp, LV_EVENT_FLUSH_WAIT_FINISH, NULL);
}

static void mix_finish(void)
{
    if (!s_mixing) return;
    int64_t spent = 0, t0;
    bool more;
    do {
        feed();
        t0 = timing_now();
        more = two_core_step();
        spent += timing_now() - t0;
    } while (more);
    t0 = timing_now();
    two_core_finish();
    s_mixing = false;
    if (!s_sweeping) timing_add(SPAN_IRIS_MIX, spent + timing_now() - t0);
}

static void send_all(batch_t *b)
{
    while (b->out < b->n) {
        wait_sent();
        feed();
    }
}

static void batch_mix(void)
{
    const batch_t *b = &s_batch[s_at];
    s_filling = false;
    if (!b->n) return;
    s_mixing = true;
    two_core_start(mix_rows, NULL, b->rows, MIX_ROWS);
}

static void batch_open(void)
{
    mix_finish();
    batch_t *b = &s_batch[s_at ^ 1];
    lv_draw_buf_t *buf = other_buf(s_batch[s_at].buf);
    send_all(b);
    if (!lv_display_is_double_buffered(s_disp)) send_all(&s_batch[s_at]);
    if (s_wire == buf) wait_sent();
    feed();
    b->buf = buf;
    b->n = b->out = b->rows = b->px = 0;
    s_at ^= 1;
    s_filling = true;
}

static void push(const iris_rect_t *r)
{
    int h = r->y2 - r->y1 + 1, px = (r->x2 - r->x1 + 1) * h;
    batch_t *b = &s_batch[s_at];
    if (s_filling && (b->n == STRIPES || b->px + px > (int)(b->buf->data_size / 2))) batch_mix();
    if (!s_filling) batch_open();
    b = &s_batch[s_at];
    stripe_t *s = &b->s[b->n++];
    s->r = *r;
    s->px = (uint16_t *)b->buf->data + b->px;
    s->from = b->rows;
    s->end = b->rows += h;
    atomic_store(&s->left, h);
    b->px += px;
}

static void send_begin(void)
{
    s_wire = other_buf(s_disp->buf_act);
    s_batch[0].n = s_batch[0].out = s_batch[1].n = s_batch[1].out = 0;
    s_batch[s_at].buf = s_wire;
}

/* Returns with the last stripe on the wire and LVGL's next buffer free. */
static void send_end(void)
{
    if (s_filling) batch_mix();
    mix_finish();
    send_all(&s_batch[s_at ^ 1]);
    send_all(&s_batch[s_at]);
    if (s_sends) s_disp->buf_act = other_buf(s_wire);
}

static void send(const iris_rect_t *r)
{
    int w = r->x2 - r->x1 + 1, rows = (int)(s_disp->buf_act->data_size / 2) / w & ~1;
    for (int y = r->y1; y <= r->y2; y += rows) push(&(iris_rect_t){r->x1, y, r->x2, y + rows - 1 < r->y2 ? y + rows - 1 : r->y2});
}

static void finish(void)
{
    s_on = s_running = false;
    due_close(true);
    lv_display_set_flush_cb(s_disp, s_flush);
}

static void send_mix(void)
{
    due_open();
    int n = iris_rects(s_shown, s_radius, s_ring);
    s_shown = s_radius;
    iris_open(&s_pages, s_shown);
    send_begin();
    for (int i = 0; i < n; i++) send(&s_ring[i]);
    for (int i = 0; i < s_redo_n; i++) {
        const lv_area_t *a = &s_redo[i];
        int m = iris_rest(&(iris_rect_t){a->x1, a->y1, a->x2, a->y2}, s_ring, n, s_rest);
        for (int k = 0; k < m; k++) send(&s_rest[k]);
    }
    send_end();
    s_redo_n = 0;
    if (s_shown >= IRIS_END) finish();
    else due_now();
}

static void sweep(void)
{
    int64_t t0 = timing_now();
    int n = s_swept_n;
    s_swept_n = 0;
    s_sweeping = s_ops->begin();
    send_begin();
    for (int i = 0; i < n && s_sweeping; i++) send(&s_swept[i]);
    send_end();
    s_ops->end(s_sweeping);
    if (s_sweeping) timing_add(SPAN_SWEEP, timing_now() - t0);
    s_sweeping = false;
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
    if (!s_on) {
        if (code == LV_EVENT_REFR_READY && s_swept_n) sweep();
        return;
    }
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
    s_flush = disp->flush_cb;
    s_old = heap_caps_malloc(IRIS_W * IRIS_H * 2, MALLOC_CAP_SPIRAM);
    s_new = s_old ? heap_caps_malloc(IRIS_W * IRIS_H * 2, MALLOC_CAP_SPIRAM) : NULL;
    iris_map(s_map);
    s_pages.fresh = s_new;
    s_pages.old = s_old;
    s_pages.map = s_map;
    if (!s_new) {
        heap_caps_free(s_old);
        s_old = NULL;
        ESP_LOGW("cinder", "no memory for the iris reveal: pages change with the strip wipe");
        return;
    }
    lv_display_add_event_cb(disp, refresh_cb, LV_EVENT_REFR_START, NULL);
    lv_display_add_event_cb(disp, refresh_cb, LV_EVENT_RENDER_START, NULL);
    lv_display_add_event_cb(disp, refresh_cb, LV_EVENT_REFR_READY, NULL);
}

static void page_rows(const void *job, int from, int end)
{
    (void)job;
    s_page_ops->paint(s_old + from * IRIS_W, &(iris_rect_t){0, from, IRIS_W - 1, end - 1});
}

static bool paint_page(void)
{
    if (!s_page_ops || !lv_display_is_invalidation_enabled(s_disp)) return false;
    int64_t t0 = timing_now();
    bool painted = s_page_ops->begin();
    if (painted) {
        two_core_start(page_rows, NULL, IRIS_H, PAGE_ROWS);
        two_core_finish();
        timing_add(SPAN_KEEP_PAINT, timing_now() - t0);
    }
    s_page_ops->end(painted);
    return painted;
}

static bool capture_page(void)
{
    lv_obj_update_layout(lv_screen_active());
    lv_obj_update_layout(lv_layer_top());
    if (s_disp->inv_p) lv_refr_now(s_disp);
    if (paint_page()) return true;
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
    due_now();
    int n = iris_rects(0, s_shown, s_ring);
    iris_open(&s_pages, s_shown);
    for (int i = 0; i < n; i++) iris_mix(s_old + s_ring[i].y1 * IRIS_W + s_ring[i].x1, IRIS_W, &s_pages, &s_ring[i]);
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

void iris_fx_page(const bot_view_sweep_ops_t *ops) { s_page_ops = ops; }

bool iris_fx_capturing(void) { return s_capturing; }

void iris_fx_start(void)
{
    s_keep = s_new;
    lv_display_set_flush_cb(s_disp, keep_cb);
    s_on = true;
    s_running = false;
    s_swept_n = 0;
    s_radius = s_shown = s_drawn_rows = s_waited = s_busy_px = s_later_n = s_redo_n = 0;
}

static const lv_area_t corner = {0, 0, 1, 1};

bool iris_fx_sweep(const iris_rect_t *r, int n, const bot_view_sweep_ops_t *ops)
{
    if (!s_new || s_on || n > BP_BOXES || lv_inv_area(s_disp, &corner) != LV_RESULT_OK) return false;
    memcpy(s_swept, r, (size_t)n * sizeof *r);
    s_swept_n = n;
    s_ops = ops;
    return true;
}

void iris_fx_catch_up(void) { due_now(); }

void iris_fx_set(int radius)
{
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

void iris_fx_painted(const lv_area_t *a)
{
    s_busy_px += (int)lv_area_get_size(a);
    send_again(a);
}

bool iris_fx_later(const bot_view_rows_ops_t *ops)
{
    if (!s_on || !s_running) return false;
    due_now();
    for (int i = 0; i < DUE_BLOCKS; i++) atomic_store(&s_block[i], DUE);
    s_due = ops;
    return true;
}

void iris_fx_cancel(void)
{
    if (!s_on && !s_swept_n) return;
    if (s_on) finish();
    s_swept_n = 0;
    lv_obj_invalidate(lv_screen_active());
}

bool iris_fx_sent(int *px, int *sends)
{
    *px = s_px;
    *sends = s_sends;
    return s_through;
}
