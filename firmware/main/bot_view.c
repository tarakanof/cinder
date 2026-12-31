#include "bot_view.h"

#include <assert.h>
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "arc_text.h"
#include "bot_face.h"
#include "bot_paint.h"
#include "two_core.h"
#include "draw/sw/lv_draw_sw_mask_private.h"
#include "label_wipe.h"
#include "offline_glyph.h"
#include "bot_raster.h"
#include "bot_shape.h"
#include "rim_slots.h"
#include "glint_art.h"
#include "timing.h"
#include "tool_marks.h"
#include "usage.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

/* Driver frame 472 x 466; the visible circle is 466 across (docs/llm.md). */
#define SCREEN_W 472
#define SCREEN_H 466
#define CX 236.0
#define CY 233.0
#define FILL 0.84
#define HOP_SCALE 0.45
#define RIM_PX 9.0

#define EYE_BUF_W 220
#define EYE_BUF_H 260

typedef struct {
    lv_obj_t *canvas;
    uint8_t *buf, *base;
    int w, h;
    int x, y;
} canvas_t;

#define EYE_HALF_PIXELS (EYE_BUF_W * EYE_BUF_H / 2)
static canvas_t s_eye[2];
static SemaphoreHandle_t s_eye_go, s_eye_done;
static void eye_task(void *arg);
typedef struct {
    int x, y, w, h;
    bp_ring_t ring;
    uint16_t pixels[SCREEN_W * SCREEN_H];
} rim_image_t;

static lv_obj_t *s_rim_canvas;
static const rim_image_t *s_rim_image;
static rim_slots_t s_slots;
static TaskHandle_t s_rim_task;
static int s_rim_want = -1, s_rim_face = -1;
static float s_rim_ratio = 1.0f;
static int s_rim_pose_dy;
static int64_t s_rim_asked;
static int s_rim_shape = -1;
static bot_mood_t s_rim_mood = (bot_mood_t)-1;
static int s_rim_dy;
static lv_obj_t *s_badge_gap, *s_badge_dot;
#define LABEL_W BOT_VIEW_LABEL_W
#define LABEL_H BOT_VIEW_LABEL_H
#define LABEL_X ((int)CX - LABEL_W / 2)
#define LABEL_Y BOT_VIEW_LABEL_Y
#define LABEL_R 176.0f
#define LABEL_ICON_CELL 4
#define LABEL_ICON_MAX_W TOOL_MARK_MAX_W
#define LABEL_ICON_H TOOL_MARK_H
#define LABEL_ICON_R 146
#define LABEL_ICON_SUB_R 128
#define LABEL_SUB_R 147.0f
static lv_obj_t *s_label;
static uint16_t *s_label_buf;
static uint32_t *s_label_scratch;
static int s_label_cx, s_label_cy;
static int s_label_sx, s_label_sy;
static int s_label_opa = 255;
static uint32_t *s_icon_buf;
static lv_area_t s_icon_box = {0, 0, -1, -1};
static bool s_icon_off;
static ember_host_info_t s_host = {.color = -1};
static bool s_label_dirty = true, s_label_late;
static int s_label_mood = -1;
static int s_scratch_mood = -1, s_ahead_mood = -1, s_letters_mood = -1, s_letters_at;
#define LETTERS_A_FRAME 4
static lv_area_t s_scratch_icon, s_scratch_box;
static bool s_opt_label = true, s_opt_glint = true;
#define LABEL_WIPE_R 150.0
static uint8_t *s_label_alpha0;
static uint16_t *s_label_bin;
static lw_angles_t s_angles;
static int s_label_w, s_label_h;
static bool s_label_binned;
typedef struct {
    int16_t x0, y0, x1, y1;
} bin_box_t;
static EXT_RAM_BSS_ATTR bin_box_t s_bin_box[LW_BINS];
static label_wipe_t s_wipe;
static bool s_merge, s_wipe_on;
static double s_r;

#define GLINT_TAIL_DEG 40.0f
#define GLINT_MIX 0.85f
#define GLINT_PERIOD_S 3
#define GLINT_REACH 7
#define GLINT_FPS 60
#define GLINT_STEP_S (1.0 / GLINT_FPS)
#define GLINT_STEPS (GLINT_PERIOD_S * GLINT_FPS)
static EXT_RAM_BSS_ATTR uint8_t s_glint_mask[14 * 1024];
_Static_assert(GLINT_STEPS == sizeof GLINT_ART / sizeof GLINT_ART[0], "glint frame count");
static lv_obj_t *s_glint;
static lv_image_dsc_t s_glint_img;
static int s_glint_idx = -1;
static int s_drawn_glint = -1;
static bool s_glint_changed;

bool bot_view_take_glint_draw(void)
{
    bool changed = s_glint_changed;
    s_glint_changed = false;
    return changed;
}
static int s_glint_dy;
static void glint_draw_cb(lv_event_t *e);

static EXT_RAM_BSS_ATTR struct {
    uint8_t *mask;
    lv_image_dsc_t img;
    int x, y, w, h, dy;
    bool want, on;
} s_hint;

static EXT_RAM_BSS_ATTR struct {
    uint8_t *mask;
    lv_image_dsc_t img;
    int x, y, w, h, dy;
    uint32_t rgb, drawn_rgb;
    int opa, drawn_opa;
    bool on;
} s_tint;

#define OFFLINE_RGB 0x5A5A5A
#define AGE_W 140
static lv_obj_t *s_offline;
static EXT_RAM_BSS_ATTR lv_image_dsc_t s_offline_img;
static EXT_RAM_BSS_ATTR uint8_t s_offline_a8[OFFLINE_GLYPH_W * OFFLINE_GLYPH_H];
static bool s_offline_on;
static lv_obj_t *s_age;
static char s_age_txt[16];

static uint32_t mood_rgb(bot_mood_t m)
{
    switch (m) {
    case BOT_WORKING: return 0x2EE85E;
    case BOT_WAITING: return 0xFFC14D;
    case BOT_ERROR:   return 0xFF3A3A;
    case BOT_DONE:    return 0x4FA9FF;
    default:          return 0x888888;
    }
}

static lv_obj_t *circle_create(lv_obj_t *parent, lv_color_t color)
{
    lv_obj_t *c = lv_obj_create(parent);
    lv_obj_remove_style_all(c);
    lv_obj_set_style_radius(c, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(c, color, 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(c, LV_OBJ_FLAG_HIDDEN);
    return c;
}

static lv_obj_t *canvas_create(lv_obj_t *parent)
{
    lv_obj_t *c = lv_canvas_create(parent);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_CLICKABLE);
    return c;
}

static void to_screen(const bot_pose_t *p, double x, double y, double *sx, double *sy)
{
    double by = p->offset_y * HOP_SCALE - (1 - p->scale_y) + p->scale_y * y;
    *sx = CX + s_r * (p->offset_x + p->scale_x * x);
    *sy = CY - s_r * by;
}

typedef struct {
    double bx[BOT_RING_POINTS], by[BOT_RING_POINTS];
    float rx[BOT_RING_POINTS + 1], ry[BOT_RING_POINTS + 1];
    int segs[BOT_RING_POINTS];
    bot_raster_scratch_t scratch;
} rim_work_t;

#define RIM_STRIP_ROWS 16

static bool rim_raster(rim_image_t *img, unsigned gen, int shape, int tone, float sx, float sy, rim_work_t *wk)
{
    double *bx = wk->bx, *by = wk->by;
    float *rx = wk->rx, *ry = wk->ry;
    int *segs = wk->segs;
    int64_t t0 = timing_now();
    bot_pose_t pose = {.scale_x = sx, .scale_y = sy};
    bot_body_ring(shape, bx, by);
    int x0 = SCREEN_W, y0 = SCREEN_H, x1 = 0, y1 = 0;
    int pad = (int)ceil(RIM_PX / 2) + 1;
    for (int i = 0; i < BOT_RING_POINTS; i++) {
        double px, py;
        to_screen(&pose, bx[i], by[i], &px, &py);
        if ((int)px - pad < x0) x0 = (int)px - pad;
        if ((int)py - pad < y0) y0 = (int)py - pad;
        if ((int)px + pad > x1) x1 = (int)px + pad;
        if ((int)py + pad > y1) y1 = (int)py + pad;
        rx[i] = (float)px;
        ry[i] = (float)py;
        segs[i] = i;
    }
    rx[BOT_RING_POINTS] = rx[0];
    ry[BOT_RING_POINTS] = ry[0];
    img->x = x0 < 0 ? 0 : x0 & ~1;
    img->y = y0 < 0 ? 0 : y0 & ~1;
    img->w = (x1 >= SCREEN_W ? SCREEN_W : (x1 | 1) + 1) - img->x;
    img->h = (y1 >= SCREEN_H ? SCREEN_H : (y1 | 1) + 1) - img->y;
    for (int y = 0; y < img->h; y += RIM_STRIP_ROWS) {
        if (!rim_job_live(&s_slots.job, gen)) return false;
        bot_raster_stroke(&wk->scratch, img->pixels + y * img->w, NULL, img->w, LV_MIN(RIM_STRIP_ROWS, img->h - y), img->x, img->y + y, rx, ry, BOT_RING_POINTS, segs,
                          (float)(RIM_PX / 2), mood_rgb(bot_rim_mood(tone)), bot_rim_alpha(tone));
    }
    bp_ring_scan(&img->ring, img->pixels, img->x, img->y, img->w, img->h);
    timing_add(SPAN_RIM, timing_now() - t0);
    return true;
}

static bool rim_raster_cb(void *ctx, void *buf, unsigned gen, int shape, int tone, float sx, float sy) { return rim_raster(buf, gen, shape, tone, sx, sy, ctx); }

static void rim_yield(void *ctx)
{
    (void)ctx;
    vTaskDelay(1);
}

static void rim_task(void *arg)
{
    (void)arg;
    static EXT_RAM_BSS_ATTR rim_work_t work;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        rim_slots_run(&s_slots, rim_raster_cb, rim_yield, &work);
    }
}

void bot_view_create(lv_obj_t *parent)
{
    s_r = 233.0 * FILL;
    bot_shape_init();
    lw_angles_init(&s_angles);
    void *bufs[RIM_SLOTS];
    for (int v = 0; v < RIM_SLOTS; v++) {
        bufs[v] = heap_caps_malloc(sizeof(rim_image_t), MALLOC_CAP_SPIRAM);
        assert(bufs[v]);
    }
    rim_slots_init(&s_slots, bufs);
    s_rim_canvas = canvas_create(parent);
    lv_obj_add_flag(s_rim_canvas, LV_OBJ_FLAG_HIDDEN);
    s_glint = lv_obj_create(parent);
    lv_obj_remove_style_all(s_glint);
    lv_obj_set_size(s_glint, SCREEN_W, SCREEN_H);
    lv_obj_remove_flag(s_glint, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_glint, glint_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    s_badge_gap = circle_create(parent, lv_color_black());
    s_badge_dot = circle_create(parent, lv_color_hex(mood_rgb(BOT_IDLE)));
    for (int e = 0; e < 2; e++) {
        s_eye[e].buf = heap_caps_malloc(EYE_BUF_W * EYE_BUF_H, MALLOC_CAP_SPIRAM);
        assert(s_eye[e].buf);
        s_eye[e].base = s_eye[e].buf;
        s_eye[e].canvas = canvas_create(parent);
        lv_obj_set_style_image_recolor(s_eye[e].canvas, lv_color_hex(0xF4F4F2), 0);
    }
    s_label_buf = heap_caps_malloc(LABEL_W * LABEL_H * 3, MALLOC_CAP_SPIRAM);
    s_label_scratch = heap_caps_malloc(LABEL_W * LABEL_H * 4, MALLOC_CAP_SPIRAM);
    s_label_alpha0 = heap_caps_malloc(LABEL_W * LABEL_H, MALLOC_CAP_SPIRAM);
    s_label_bin = heap_caps_malloc(LABEL_W * LABEL_H * sizeof *s_label_bin, MALLOC_CAP_SPIRAM);
    assert(s_label_scratch && s_label_alpha0 && s_label_bin);
    s_icon_buf = heap_caps_malloc(LABEL_ICON_MAX_W * LABEL_ICON_H * 4, MALLOC_CAP_SPIRAM);
    assert(s_label_buf && s_icon_buf);
    s_label = canvas_create(parent);
    lv_obj_add_flag(s_label, LV_OBJ_FLAG_HIDDEN);
    offline_glyph_raster(s_offline_a8);
    s_offline_img = (lv_image_dsc_t){
        .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_A8, .w = OFFLINE_GLYPH_W, .h = OFFLINE_GLYPH_H,
                   .stride = OFFLINE_GLYPH_W},
        .data_size = OFFLINE_GLYPH_W * OFFLINE_GLYPH_H,
        .data = s_offline_a8,
    };
    s_offline = lv_image_create(parent);
    lv_image_set_src(s_offline, &s_offline_img);
    lv_obj_set_style_image_recolor(s_offline, lv_color_hex(OFFLINE_RGB), 0);
    lv_obj_set_pos(s_offline, (int)CX - OFFLINE_GLYPH_W / 2, (int)CY + BOT_VIEW_OFFLINE_DY - OFFLINE_GLYPH_H / 2);
    lv_obj_remove_flag(s_offline, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_offline, LV_OBJ_FLAG_HIDDEN);
    s_age = lv_label_create(parent);
    lv_obj_set_style_text_font(s_age, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_age, lv_color_hex(OFFLINE_RGB), 0);
    lv_obj_set_style_text_align(s_age, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_size(s_age, AGE_W, lv_font_get_line_height(&lv_font_montserrat_14));
    lv_label_set_long_mode(s_age, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_pos(s_age, (int)CX - AGE_W / 2, (int)CY + BOT_VIEW_OFFLINE_DY + OFFLINE_GLYPH_H / 2 + 2);
    lv_obj_remove_flag(s_age, LV_OBJ_FLAG_CLICKABLE);
    lv_label_set_text_static(s_age, s_age_txt);
    lv_obj_add_flag(s_age, LV_OBJ_FLAG_HIDDEN);
    if (xTaskCreatePinnedToCoreWithCaps(rim_task, "rim", 2560, NULL, 2, &s_rim_task, 1, MALLOC_CAP_SPIRAM) != pdPASS)
        esp_system_abort("bot_view: rim task not created");
    s_eye_go = xSemaphoreCreateBinary();
    s_eye_done = xSemaphoreCreateBinary();
    assert(s_eye_go && s_eye_done);
    if (xTaskCreatePinnedToCore(eye_task, "eye", 2560, NULL, 5, NULL, 1) != pdPASS)
        esp_system_abort("bot_view: eye raster task not created");
}

double bot_view_radius_px(void) { return s_r; }

static uint32_t argb(uint32_t rgb) { return 0xFF000000u | rgb; }

static int s_icon_w, s_icon_h;

static void icon_fill_mark(const uint8_t *mask, int w, int h, uint32_t rgb)
{
    s_icon_w = w;
    s_icon_h = h;
    for (int i = 0; i < w * h; i++) s_icon_buf[i] = ((uint32_t)mask[i] << 24) | rgb;
}

static void icon_fill(const uint8_t body[8], const uint8_t feat[8], uint32_t body_rgb, uint32_t feat_rgb)
{
    s_icon_w = s_icon_h = 8 * LABEL_ICON_CELL;
    for (int y = 0; y < s_icon_h; y++) {
        for (int x = 0; x < s_icon_w; x++) {
            int cy = y / LABEL_ICON_CELL, cx = x / LABEL_ICON_CELL;
            uint8_t bit = (uint8_t)(0x80 >> cx);
            s_icon_buf[y * s_icon_w + x] = (feat[cy] & bit)   ? argb(feat_rgb)
                                           : (body[cy] & bit) ? argb(body_rgb)
                                                              : 0;
        }
    }
}

static uint16_t *s_frame;
static int s_open_r;
static bot_view_painted_t s_painted;
static bot_view_later_t s_later;
static bot_view_sweep_t s_sweep;
static lv_area_t s_sweep_dots;
static bool s_quiet;
static EXT_RAM_BSS_ATTR bp_boxes_t s_dirty;
static EXT_RAM_BSS_ATTR bp_ring_t s_was;
static bool s_ring_dirty, s_badge_moves, s_live, s_swept;
typedef struct {
    int x, y;
    float in, out;
    lv_area_t box;
} arc_t;
#define ARCS 4
static EXT_RAM_BSS_ATTR arc_t s_arcs[ARCS];
static int s_arcs_n;

static lv_point_t origin(void)
{
    lv_area_t c;
    lv_obj_get_coords(s_glint, &c);
    return (lv_point_t){c.x1, c.y1};
}

static void area_add(lv_area_t *a, bool *any, int x1, int y1, int x2, int y2)
{
    if (x2 < x1 || y2 < y1) return;
    if (!*any) {
        *a = (lv_area_t){x1, y1, x2, y2};
        *any = true;
        return;
    }
    if (x1 < a->x1) a->x1 = x1;
    if (y1 < a->y1) a->y1 = y1;
    if (x2 > a->x2) a->x2 = x2;
    if (y2 > a->y2) a->y2 = y2;
}

static bool recording(void) { return (s_frame || s_ring_dirty || s_live) && lv_obj_is_visible(lv_obj_get_parent(s_label)); }

/* LVGL: a layout pass with invalidation off also swallows the pending moves of other objects, so those go first (docs/features.md, Mood changes in a reveal). */
static bool quiet_begin(void)
{
    if (s_quiet || !recording()) return false;
    lv_obj_update_layout(s_label);
    lv_display_enable_invalidation(lv_obj_get_display(s_label), false);
    return s_quiet = true;
}

static void quiet_end(bool mine)
{
    if (!mine) return;
    lv_obj_update_layout(s_label);
    lv_display_enable_invalidation(lv_obj_get_display(s_label), true);
    s_quiet = false;
}

static void dirty_add(const lv_area_t *a) { bp_box(&s_dirty, (iris_rect_t){a->x1, a->y1, a->x2, a->y2}); }

static void dirty_arc(int x, int y, float in, float out, const lv_area_t *box)
{
    if (s_arcs_n == ARCS) dirty_add(box);
    else s_arcs[s_arcs_n++] = (arc_t){x, y, in, out, {box->x1 & ~1, box->y1 & ~1, box->x2 | 1, box->y2 | 1}};
}

static void dirty_obj(lv_obj_t *obj)
{
    lv_area_t a;
    if (!s_quiet || lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN)) return;
    lv_obj_update_layout(obj);
    lv_obj_get_coords(obj, &a);
    dirty_add(&a);
}

static void label_place(void)
{
    lv_obj_set_pos(s_label, LABEL_X + s_label_cx + s_label_sx, LABEL_Y + s_label_cy + s_label_sy + s_rim_dy);
}

static void label_bins(void)
{
    if (s_label_binned) return;
    s_label_binned = true;
    for (int b = 0; b < LW_BINS; b++) s_bin_box[b] = (bin_box_t){INT16_MAX, INT16_MAX, -1, -1};
    for (int y = 0; y < s_label_h; y++)
        for (int x = 0; x < s_label_w; x++) {
            int i = y * s_label_w + x;
            if (!s_label_alpha0[i]) {
                s_label_bin[i] = UINT16_MAX;
                continue;
            }
            int b = lw_label_bin(&s_angles, LABEL_X + s_label_cx + x - (int)CX, LABEL_Y + s_label_cy + y - (int)CY);
            s_label_bin[i] = (uint16_t)b;
            bin_box_t *bb = &s_bin_box[b];
            if (x < bb->x0) bb->x0 = (int16_t)x;
            if (x > bb->x1) bb->x1 = (int16_t)x;
            if (y < bb->y0) bb->y0 = (int16_t)y;
            if (y > bb->y1) bb->y1 = (int16_t)y;
        }
}

static void label_wiped(uint8_t *alpha)
{
    if (!s_wipe.count) return;
    label_bins();
    for (int i = 0; i < s_label_w * s_label_h; i++)
        if (s_label_bin[i] != UINT16_MAX && lw_has(&s_wipe, s_label_bin[i])) alpha[i] = 0;
}

static void icon_apply(void)
{
    if (s_icon_box.x2 < s_icon_box.x1 || s_icon_box.y2 < s_icon_box.y1) return;
    uint8_t *alpha = (uint8_t *)(s_label_buf + s_label_w * s_label_h);
    for (int y = s_icon_box.y1; y <= s_icon_box.y2; y++)
        for (int x = s_icon_box.x1; x <= s_icon_box.x2; x++) {
            int i = y * s_label_w + x;
            alpha[i] = s_icon_off ? 0 : s_label_alpha0[i];
        }
}

static void label_unwipe(void)
{
    if (!s_wipe.count) return;
    memcpy((uint8_t *)(s_label_buf + s_label_w * s_label_h), s_label_alpha0, (size_t)(s_label_w * s_label_h));
    lw_clear(&s_wipe);
    lv_obj_invalidate(s_label);
}

static void label_bounds(const uint32_t *src)
{
    int x0 = LABEL_W, y0 = LABEL_H, x1 = -1, y1 = -1;
    for (int y = 0; y < LABEL_H; y++)
        for (int x = 0; x < LABEL_W; x++)
            if (src[y * LABEL_W + x] >> 24) {
                if (x < x0) x0 = x;
                if (x > x1) x1 = x;
                if (y < y0) y0 = y;
                if (y > y1) y1 = y;
            }
    if (x1 < 0) x0 = y0 = 0, x1 = y1 = 1;
    x0 &= ~1, y0 &= ~1;
    int w = (x1 - x0 + 2) & ~1, h = (y1 - y0 + 2) & ~1;
    if (x0 + w > LABEL_W) w = LABEL_W - x0;
    if (y0 + h > LABEL_H) h = LABEL_H - y0;
    s_scratch_box = (lv_area_t){x0, y0, x0 + w - 1, y0 + h - 1};
}

static void label_crop(const uint32_t *src)
{
    const int x0 = s_scratch_box.x1, y0 = s_scratch_box.y1, w = lv_area_get_width(&s_scratch_box), h = lv_area_get_height(&s_scratch_box);
    uint8_t *alpha = (uint8_t *)(s_label_buf + w * h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint32_t c = src[(y0 + y) * LABEL_W + x0 + x];
            s_label_buf[y * w + x] = (uint16_t)(((c >> 8) & 0xF800) | ((c >> 5) & 0x07E0) | ((c >> 3) & 0x001F));
            alpha[y * w + x] = (uint8_t)(c >> 24);
        }
    s_label_cx = x0;
    s_label_cy = y0;
    s_label_w = w;
    s_label_h = h;
    s_icon_box = s_scratch_icon;
    if (s_icon_box.x2 >= s_icon_box.x1) {
        lv_area_t b = {s_icon_box.x1 - x0, s_icon_box.y1 - y0, s_icon_box.x2 - x0, s_icon_box.y2 - y0};
        if (b.x1 < 0) b.x1 = 0;
        if (b.y1 < 0) b.y1 = 0;
        if (b.x2 > w - 1) b.x2 = w - 1;
        if (b.y2 > h - 1) b.y2 = h - 1;
        s_icon_box = b;
    }
    memcpy(s_label_alpha0, alpha, (size_t)(w * h));
    s_label_binned = false;
    label_wiped(alpha);
    icon_apply();
    lv_canvas_set_buffer(s_label, s_label_buf, w, h, LV_COLOR_FORMAT_RGB565A8);
    label_place();
}

static int arc_line(lv_layer_t *layer, const lv_font_t *font, const char *text, float r, uint32_t rgb, int from, int end)
{
    float w[EMBER_LABEL_MAX];
    arc_item_t it[EMBER_LABEL_MAX];
    int n = 0;
    for (const char *p = text; *p && n < EMBER_LABEL_MAX; p++)
        w[n++] = (float)lv_font_get_glyph_width(font, (uint8_t)p[0], (uint8_t)p[1]);
    if (from >= n || end <= 0) return n;
    arc_text_layout((float)(CX - LABEL_X), (float)(CY - LABEL_Y), r, w, n, it);
    for (int i = from < 0 ? 0 : from; i < n && i < end; i++) {
        lv_draw_letter_dsc_t d;
        lv_draw_letter_dsc_init(&d);
        d.font = font;
        d.color = lv_color_hex(rgb);
        d.opa = LV_OPA_COVER;
        d.unicode = (uint8_t)text[i];
        d.rotation = (int32_t)lroundf(it[i].rot_deg * 10);
        lv_point_t pt = {(int32_t)lroundf(it[i].x), (int32_t)lroundf(it[i].y)};
        lv_draw_letter(layer, &d, &pt);
    }
    return n;
}

static bool label_render(bot_mood_t mood, int letters)
{
    if (s_scratch_mood == (int)mood) return true;
    const bool fresh = s_letters_mood != (int)mood;
    if (fresh) s_letters_at = 0, s_scratch_mood = -1;
    s_letters_mood = (int)mood;
    uint32_t mood_c = mood_rgb(mood);
    uint32_t text_c = s_host.color >= 0 ? (uint32_t)s_host.color : mood_c;
    uint8_t body[8], feat[8];
    uint32_t mark_rgb = 0;
    int mark_w = 0, mark_h = 0;
    bool marked = bot_label_mark(mood);
    const uint8_t *mark = marked ? tool_mark(s_host.tool, &mark_rgb, &mark_w, &mark_h) : NULL;
    bool icon = marked && (mark || arc_tool_icon(s_host.tool, body, feat));
    const char *sub = mood == BOT_WAITING || mood == BOT_DONE ? s_host.sub : "";

    /* LVGL cannot render into RGB565A8: draw ARGB8888, keep the drawn bounds. */
    uint32_t *scratch = s_label_scratch;
    lv_obj_t *tmp = lv_canvas_create(NULL);
    lv_canvas_set_buffer(tmp, scratch, LABEL_W, LABEL_H, LV_COLOR_FORMAT_ARGB8888);
    if (fresh) lv_canvas_fill_bg(tmp, lv_color_black(), LV_OPA_TRANSP);
    lv_layer_t layer;
    lv_canvas_init_layer(tmp, &layer);
    static lv_image_dsc_t img;
    if (!fresh) {
    } else if (icon) {
        if (mark) icon_fill_mark(mark, mark_w, mark_h, mark_rgb);
        else icon_fill(body, feat, text_c, mood_c);
        img = (lv_image_dsc_t){
            .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_ARGB8888, .w = s_icon_w,
                       .h = s_icon_h, .stride = s_icon_w * 4},
            .data_size = s_icon_w * s_icon_h * 4,
            .data = (const uint8_t *)s_icon_buf,
        };
        /* LV_CACHE_DEF_SIZE is 0: no image cache, so the same source with new pixels draws fresh. */
        lv_draw_image_dsc_t d;
        lv_draw_image_dsc_init(&d);
        d.src = &img;
        int x = (int)(CX - LABEL_X), y = (int)(CY - LABEL_Y) + (sub[0] ? LABEL_ICON_SUB_R : LABEL_ICON_R);
        lv_area_t a = {x - s_icon_w / 2, y - s_icon_h, x - s_icon_w / 2 + s_icon_w - 1, y - 1};
        lv_draw_image(&layer, &d, &a);
        s_scratch_icon = a;
    } else {
        s_scratch_icon = (lv_area_t){0, 0, -1, -1};
    }
    int from = s_letters_at, end = from + letters;
    int n = arc_line(&layer, &lv_font_montserrat_30, s_host.text, LABEL_R, text_c, from, end);
    n += arc_line(&layer, &lv_font_montserrat_18, sub, LABEL_SUB_R, text_c, from - n, end - n);
    lv_canvas_finish_layer(tmp, &layer);
    lv_obj_delete(tmp);
    s_letters_at = end;
    if (end < n) return false;
    label_bounds(scratch);
    s_scratch_mood = (int)mood;
    s_letters_mood = -1;
    return true;
}

static void label_draw(void)
{
    int64_t started = timing_now();
    label_render(s_rim_mood, 2 * EMBER_LABEL_MAX);
    label_crop(s_label_scratch);
    timing_add(SPAN_HOST_LABEL, timing_now() - started);
    s_label_mood = (int)s_rim_mood;
    s_label_dirty = false;
}

static bool label_wanted(bot_mood_t mood)
{
    return s_opt_label && s_host.text[0] && (mood == BOT_WAITING || mood == BOT_ERROR || mood == BOT_WORKING || mood == BOT_DONE);
}

static void host_sync(void)
{
    s_label_late = lv_obj_has_flag(lv_obj_get_parent(s_label), LV_OBJ_FLAG_HIDDEN);
    if (s_label_late) return;
    bool show = label_wanted(s_rim_mood), draw = show && (s_label_dirty || s_label_mood != (int)s_rim_mood);
    if (!draw && show != lv_obj_has_flag(s_label, LV_OBJ_FLAG_HIDDEN)) return;
    bool quiet = quiet_begin();
    dirty_obj(s_label);
    if (draw) label_draw();
    if (show) lv_obj_remove_flag(s_label, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_label, LV_OBJ_FLAG_HIDDEN);
    dirty_obj(s_label);
    quiet_end(quiet);
}

static void label_ahead(void)
{
    int next = s_rim_want < 0 ? (int)s_rim_mood : (int)bot_rim_mood(s_rim_want);
    bool swap = next != (int)s_rim_mood, settled = next == s_ahead_mood;
    s_ahead_mood = next;
    if (swap ? !settled : !s_label_dirty) return;
    if (label_wanted((bot_mood_t)next) && next != s_scratch_mood) {
        int64_t started = timing_now();
        label_render((bot_mood_t)next, LETTERS_A_FRAME);
        timing_add(SPAN_LABEL_AHEAD, timing_now() - started);
    } else if (!swap) {
        host_sync();
    }
}

void bot_view_set_host(const ember_host_info_t *host)
{
    bool changed = strcmp(host->text, s_host.text) || host->color != s_host.color || host->tool != s_host.tool;
    bool sub_changed = strcmp(host->sub, s_host.sub);
    if (!changed && !sub_changed) return;
    s_host = *host;
    s_scratch_mood = s_letters_mood = -1;
    if (!changed && s_label_mood != BOT_WAITING && s_label_mood != BOT_DONE) return;
    s_label_dirty = true;
    if (!s_frame) host_sync();
}

bool bot_view_icon_off(bool off, lv_area_t *a)
{
    *a = (lv_area_t){0, 0, -1, -1};
    if (off != s_icon_off) {
        s_icon_off = off;
        icon_apply();
    }
    if (s_icon_box.x2 < s_icon_box.x1 || lv_obj_has_flag(s_label, LV_OBJ_FLAG_HIDDEN)) return false;
    lv_point_t o = origin();
    int lx = LABEL_X + s_label_cx + s_label_sx + o.x, ly = LABEL_Y + s_label_cy + s_label_sy + s_rim_dy + o.y;
    *a = (lv_area_t){(lx + s_icon_box.x1) & ~1, (ly + s_icon_box.y1) & ~1, (lx + s_icon_box.x2) | 1, (ly + s_icon_box.y2) | 1};
    return true;
}

void bot_view_icon_redraw(const lv_area_t *a)
{
    lv_obj_invalidate_area(s_label, a);
}

void bot_view_set_offline(bool on)
{
    if (on == s_offline_on || !s_offline) return;
    s_offline_on = on;
    if (on) lv_obj_remove_flag(s_offline, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_offline, LV_OBJ_FLAG_HIDDEN);
}

void bot_view_set_age(const char *age)
{
    if (!s_age) return;
    if (!s_offline_on || !age) age = "";
    if (strcmp(age, s_age_txt) != 0) {
        strlcpy(s_age_txt, age, sizeof s_age_txt);
        lv_label_set_text_static(s_age, s_age_txt);
    }
    if (s_age_txt[0]) lv_obj_remove_flag(s_age, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_age, LV_OBJ_FLAG_HIDDEN);
}

void bot_view_set_options(bool source_label, bool working_ring)
{
    if (source_label == s_opt_label && working_ring == s_opt_glint) return;
    s_opt_label = source_label;
    s_opt_glint = working_ring;
    host_sync();
}

static void hint_area(lv_area_t *a)
{
    lv_point_t o = origin();
    int y = s_hint.y + s_hint.dy + o.y;
    *a = (lv_area_t){s_hint.x + o.x, y, s_hint.x + o.x + s_hint.w - 1, y + s_hint.h - 1};
}

static void hint_draw(lv_layer_t *layer)
{
    lv_draw_image_dsc_t d;
    lv_draw_image_dsc_init(&d);
    d.src = &s_hint.img;
    d.recolor = lv_color_hex(USAGE_RED);
    lv_area_t a;
    hint_area(&a);
    lv_draw_image(layer, &d, &a);
}

static void tint_area(lv_area_t *a)
{
    lv_point_t o = origin();
    int y = s_tint.y + s_tint.dy + o.y;
    *a = (lv_area_t){s_tint.x + o.x, y, s_tint.x + o.x + s_tint.w - 1, y + s_tint.h - 1};
}

static void tint_draw(lv_layer_t *layer)
{
    lv_draw_image_dsc_t d;
    lv_draw_image_dsc_init(&d);
    d.src = &s_tint.img;
    d.recolor = lv_color_hex(s_tint.drawn_rgb);
    d.opa = (lv_opa_t)s_tint.drawn_opa;
    lv_area_t a;
    tint_area(&a);
    lv_draw_image(layer, &d, &a);
}

static void glint_draw_cb(lv_event_t *e)
{
    if (s_tint.on) tint_draw(lv_event_get_layer(e));
    if (s_hint.on) hint_draw(lv_event_get_layer(e));
    if (s_glint_idx < 0) return;
    if (s_drawn_glint != s_glint_idx) {
        s_drawn_glint = s_glint_idx;
        s_glint_changed = true;
    }
    const glint_step_t *st = &GLINT_ART[s_glint_idx];
    s_glint_img = (lv_image_dsc_t){
        .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_A8, .w = st->box.w, .h = st->box.h,
                   .stride = st->box.w},
        .data_size = (uint32_t)(st->box.w * st->box.h),
        .data = s_glint_mask,
    };
    lv_draw_image_dsc_t d;
    lv_draw_image_dsc_init(&d);
    d.src = &s_glint_img;
    d.recolor = lv_color_hex(ring_glint_color(mood_rgb(s_rim_mood), GLINT_MIX));
    lv_point_t o = origin();
    int x = st->box.x + o.x, y = st->box.y + s_glint_dy + o.y;
    lv_area_t a = {x, y, x + st->box.w - 1, y + st->box.h - 1};
    lv_draw_image(lv_event_get_layer(e), &d, &a);
}

void bot_view_sweep(bot_view_sweep_t sweep, const lv_area_t *dots)
{
    s_sweep = sweep;
    s_sweep_dots = *dots;
    s_live = sweep && s_badge_moves && !s_rim_dy && !s_rim_pose_dy;
    s_badge_moves = false;
}

static float glint_head(int idx) { return (float)idx * 360.0f / GLINT_STEPS - 90.0f; }

static void glint_invalidate(int idx, int previous)
{
    lv_point_t o = origin();
    lv_area_t a;
    bool any = false;
    int steps[] = {idx, previous};
    for (int i = 0; i < 2 && steps[i] >= 0; i++) {
        const ring_glint_box_t *b = &GLINT_ART[steps[i]].box;
        int x = b->x + o.x, y = b->y + s_glint_dy + o.y;
        area_add(&a, &any, x, y, x + b->w - 1, y + b->h - 1);
    }
    if (!any) return;
    if (recording()) dirty_arc((int)CX + o.x, (int)CY + s_glint_dy + o.y, (float)s_r - GLINT_REACH, (float)s_r + GLINT_REACH, &a);
    else lv_obj_invalidate_area(s_glint, &a);
}

static void glint_hide(void)
{
    int shown = s_glint_idx;
    s_drawn_glint = -1;
    s_glint_idx = -1;
    if (shown >= 0) glint_invalidate(shown, -1);   /* the object stays: hiding it would invalidate the whole screen */
}

void bot_view_label_fx(float opa, int shift_x, int shift_y)
{
    int o = (int)(opa * 8 + 0.5f) * 255 / 8;
    if (o != s_label_opa) {
        s_label_opa = o;
        lv_obj_set_style_opa(s_label, (lv_opa_t)o, 0);
    }
    if (shift_x != s_label_sx || shift_y != s_label_sy) {
        s_label_sx = shift_x;
        s_label_sy = shift_y;
        label_place();
    }
}

static bool s_glint_force;
static bool s_lap_on;
static double s_lap_at;

void bot_view_glint_force(bool on) { s_glint_force = on; }

static bool glint_enabled(void)
{
    return (s_glint_force || (s_opt_glint && s_rim_mood == BOT_WORKING)) && s_rim_shape == 0;
}

static int glint_step(double t) { return (int)fmod(floor(t / GLINT_STEP_S), GLINT_STEPS); }

int bot_view_glint_delay_ms(double t)
{
    double phase = fmod(t, GLINT_STEP_S);
    int delay = (int)lround((GLINT_STEP_S - phase) * 1000) + 2;
    return delay < 12 ? 12 : delay;
}

static int lap_step(double t)
{
    if (!s_lap_on || !s_opt_glint || s_rim_mood != BOT_DONE || s_rim_shape != 0) return -1;
    return bot_lap_step(s_lap_at, t, GLINT_STEP_S, GLINT_STEPS);
}

bool bot_view_glint_deg(double t, float *deg)
{
    if (!glint_enabled()) return false;
    *deg = glint_head(glint_step(t));
    return true;
}

static void rim_sync(double t);

void bot_view_set_hint(bool on) { s_hint.want = on; }

static void hint_invalidate(void)
{
    lv_area_t a;
    hint_area(&a);
    lv_obj_invalidate_area(s_glint, &a);
}

static bool hint_mask(void)
{
    if (s_hint.mask) return true;
    float hw = (float)(RIM_PX / 2);
    usage_arc_box((float)CX, (float)CY, (float)s_r, hw, USAGE_HINT_A0, USAGE_HINT_A1, &s_hint.x, &s_hint.y, &s_hint.w, &s_hint.h);
    s_hint.mask = heap_caps_malloc((size_t)(s_hint.w * s_hint.h), MALLOC_CAP_SPIRAM);
    if (!s_hint.mask) return false;
    usage_arc_mask((float)CX, (float)CY, (float)s_r, hw, USAGE_HINT_A0, USAGE_HINT_A1, s_hint.x, s_hint.y, s_hint.w, s_hint.h,
                   s_hint.mask);
    s_hint.img = (lv_image_dsc_t){
        .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_A8, .w = (uint32_t)s_hint.w, .h = (uint32_t)s_hint.h,
                   .stride = (uint32_t)s_hint.w},
        .data_size = (uint32_t)(s_hint.w * s_hint.h),
        .data = s_hint.mask,
    };
    return true;
}

static bool hint_sync(void)
{
    bool on = s_hint.want && s_slots.shown == RIM_SLOT_BASE && s_rim_shape == 0 &&
              !lv_obj_has_flag(s_rim_canvas, LV_OBJ_FLAG_HIDDEN) && hint_mask();
    if (on == s_hint.on && (!on || s_hint.dy == s_rim_dy)) return false;
    if (s_hint.on) hint_invalidate();
    s_hint.on = on;
    s_hint.dy = s_rim_dy;
    if (on) hint_invalidate();
    return true;
}

static bool tint_mask(void)
{
    if (s_tint.mask) return true;
    const float hw = (float)(RIM_PX / 2), r = (float)s_r, cx = (float)CX, cy = (float)CY, m = hw + 2;
    s_tint.x = ((int)floorf(cx - r - m)) & ~1;
    s_tint.y = (int)floorf(cy - r - m);
    s_tint.w = (((int)ceilf(cx + r + m) - s_tint.x) + 2) & ~1;
    s_tint.h = (int)ceilf(cy + r + m) - s_tint.y + 1;
    s_tint.mask = heap_caps_malloc((size_t)(s_tint.w * s_tint.h), MALLOC_CAP_SPIRAM);
    if (!s_tint.mask) return false;
    const float in = r - hw - 1, out = r + hw + 1;
    for (int j = 0; j < s_tint.h; j++)
        for (int i = 0; i < s_tint.w; i++) {
            float dx = (float)(s_tint.x + i) + 0.5f - cx, dy = (float)(s_tint.y + j) + 0.5f - cy, d2 = dx * dx + dy * dy;
            float c = 0;
            if (d2 >= in * in && d2 <= out * out) {
                c = 0.5f + hw - fabsf(sqrtf(d2) - r);
                c = c < 0 ? 0 : c > 1 ? 1 : c;
            }
            s_tint.mask[j * s_tint.w + i] = (uint8_t)(c * 255.0f + 0.5f);
        }
    s_tint.img = (lv_image_dsc_t){
        .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_A8, .w = (uint32_t)s_tint.w, .h = (uint32_t)s_tint.h,
                   .stride = (uint32_t)s_tint.w},
        .data_size = (uint32_t)(s_tint.w * s_tint.h),
        .data = s_tint.mask,
    };
    return true;
}

void bot_view_set_tint(uint32_t rgb, int opa)
{
    s_tint.rgb = rgb;
    s_tint.opa = opa < 0 ? 0 : opa > 255 ? 255 : opa;
    if (rgb) tint_mask();
    if (s_tint.opa == 0 && s_tint.on) {
        lv_area_t a;
        tint_area(&a);
        lv_obj_invalidate_area(s_glint, &a);
        s_tint.on = false;
    }
}

static bool tint_sync(void)
{
    bool on = s_tint.opa > 0 && s_slots.shown == RIM_SLOT_BASE && s_rim_shape == 0 &&
              !lv_obj_has_flag(s_rim_canvas, LV_OBJ_FLAG_HIDDEN) && s_tint.mask;
    if (on == s_tint.on && (!on || (s_tint.dy == s_rim_dy && s_tint.drawn_opa == s_tint.opa && s_tint.drawn_rgb == s_tint.rgb))) return false;
    lv_area_t a;
    if (s_tint.on) {
        tint_area(&a);
        lv_obj_invalidate_area(s_glint, &a);
    }
    s_tint.on = on;
    s_tint.dy = s_rim_dy;
    s_tint.drawn_opa = s_tint.opa;
    s_tint.drawn_rgb = s_tint.rgb;
    if (on) {
        tint_area(&a);
        lv_obj_invalidate_area(s_glint, &a);
    }
    return true;
}

static bool glint_tick(double t, bool wiping)
{
    bool hint = hint_sync();
    hint |= tint_sync();
    int lap = glint_enabled() ? -1 : lap_step(t);
    bool on = (glint_enabled() || lap >= 0) && s_slots.shown == RIM_SLOT_BASE;
    if (!on) {
        glint_hide();
        return hint;
    }
    if (s_glint_dy != s_rim_dy) {
        if (s_glint_idx >= 0 && recording()) {
            const ring_glint_box_t *b = &GLINT_ART[s_glint_idx].box;
            lv_point_t o = origin();
            dirty_add(&(lv_area_t){b->x + o.x, b->y + s_glint_dy + o.y, b->x + o.x + b->w - 1, b->y + s_glint_dy + o.y + b->h - 1});
        }
        s_glint_dy = s_rim_dy;
    }
    int idx = lap >= 0 ? lap : glint_step(t);
    if (wiping && lap < 0 && s_glint_idx >= 0) {
        int next = (idx + 1) % GLINT_STEPS;
        if (s_glint_idx == next) return hint;
        if (idx == s_glint_idx && glint_step(t + 0.012) == next) idx = next;
    }
    if (idx == s_glint_idx || (s_frame && s_glint_idx >= 0 && s_open_r < s_r - GLINT_REACH)) return hint;
    const glint_step_t *st = &GLINT_ART[idx];
    ring_glint_unpack(&st->box, st->packed, s_glint_mask);
    int previous = s_glint_idx;
    s_glint_idx = idx;
    if (previous >= 0 && (idx - previous + GLINT_STEPS) % GLINT_STEPS * 360 > GLINT_TAIL_DEG * GLINT_STEPS) {
        glint_invalidate(previous, -1);
        previous = -1;
    }
    glint_invalidate(idx, previous);
    return true;
}

static void ring_place(bp_ring_t *out)
{
    const lv_point_t o = origin();
    *out = s_rim_image->ring;
    out->y += o.y + s_rim_dy;
    for (int k = 0; k < out->n; k++)
        for (int e = 0; e < 2; e++) {
            if (out->edge[k].x1[e] > out->edge[k].x2[e]) continue;
            out->edge[k].x1[e] += (int16_t)o.x;
            out->edge[k].x2[e] += (int16_t)o.x;
        }
}

static bool ring_begin(void)
{
    if (!s_rim_image || !lv_obj_is_visible(s_rim_canvas) || !(s_frame || (s_sweep && !s_rim_dy && !s_rim_pose_dy))) return false;
    if (!s_ring_dirty) ring_place(&s_was);
    s_ring_dirty = true;
    return quiet_begin();
}

static void rim_canvas_show(void *ctx, void *buf)
{
    (void)ctx;
    rim_image_t *img = buf;
    bool quiet = ring_begin();
    s_rim_image = img;
    lv_canvas_set_buffer(s_rim_canvas, img->pixels, img->w, img->h, LV_COLOR_FORMAT_RGB565);
    lv_obj_set_pos(s_rim_canvas, img->x, img->y + s_rim_dy);
    lv_obj_invalidate(s_rim_canvas);
    quiet_end(quiet);
}

static void rim_wake(void *ctx)
{
    (void)ctx;
    xTaskNotifyGive(s_rim_task);
}

static void rim_swapped(void *ctx, int key)
{
    (void)ctx;
    timing_add(SPAN_RIM_WAIT, timing_now() - s_rim_asked);
    s_rim_shape = key & BOT_RIM_TRIANGLE ? 1 : 0;
    s_rim_mood = bot_rim_mood(key);
    lv_obj_remove_flag(s_rim_canvas, LV_OBJ_FLAG_HIDDEN);
    bool quiet = quiet_begin();
    lv_obj_set_style_bg_color(s_badge_dot, lv_color_hex(mood_rgb(s_rim_mood)), 0);
    dirty_obj(s_badge_dot);
    quiet_end(quiet);
    host_sync();
}

static const rim_slots_ops_t RIM_OPS = {.show = rim_canvas_show, .wake = rim_wake, .swapped = rim_swapped};

void bot_view_direct(uint16_t *frame, int radius, bot_view_painted_t painted, bot_view_later_t later)
{
    s_later = later;
    s_frame = frame;
    s_open_r = radius;
    s_painted = painted;
    rim_slots_few(&s_slots, frame != NULL, &RIM_OPS);
}

static void rim_sync(double t)
{
    if (s_rim_want < 0) return;
    int v = rim_slots_sync(&s_slots, s_rim_want, s_rim_face, s_rim_ratio, t, &RIM_OPS);
    if (v == s_slots.shown && s_rim_pose_dy == s_rim_dy) return;
    if (v != s_slots.shown) rim_slots_show(&s_slots, v, &RIM_OPS);
    bool quiet = s_rim_pose_dy != s_rim_dy ? ring_begin() : quiet_begin();
    if (s_rim_pose_dy != s_rim_dy) {
        dirty_obj(s_label);
        s_rim_dy = s_rim_pose_dy;
        if (s_rim_image) lv_obj_set_pos(s_rim_canvas, s_rim_image->x, s_rim_image->y + s_rim_dy);
        label_place();
        dirty_obj(s_label);
    }
    quiet_end(quiet);
}

bool bot_view_rim_feed(bot_mood_t m, bool asleep, bool shown)
{
    if (!s_rim_task) return true;
    return rim_slots_feed(&s_slots, bot_rim_key(m, asleep), shown, &RIM_OPS);
}

void bot_view_rim_pose(const bot_pose_t *p, double t)
{
    if (!s_rim_task) return;
    int was = s_rim_want;
    s_rim_want = bot_rim_key(p->mood, p->asleep);
    if (s_rim_want != was) s_rim_asked = timing_now();
    s_rim_face = bot_rim_key(p->face, p->asleep);
    rim_sync(t);
}

static void eye_box(const double *xs, const double *ys, int n, double width, int *ox, int *oy, int *w, int *h)
{
    float hw = (float)width / 2;
    double minx = 1e9, miny = 1e9, maxx = -1e9, maxy = -1e9;
    for (int i = 0; i < n; i++) {
        minx = fmin(minx, xs[i]); maxx = fmax(maxx, xs[i]);
        miny = fmin(miny, ys[i]); maxy = fmax(maxy, ys[i]);
    }
    *ox = ((int)floor(minx - hw - 1)) & ~1;
    *oy = ((int)floor(miny - hw - 1)) & ~1;
    *w = (((int)ceil(maxx + hw + 1) - *ox) + 1) & ~1;
    *h = (((int)ceil(maxy + hw + 1) - *oy) + 1) & ~1;
    if (*w > EYE_BUF_W) *w = EYE_BUF_W;
    if (*h > EYE_BUF_H) *h = EYE_BUF_H;
}

typedef struct {
    canvas_t *eye;
    const double *xs, *ys;
    int n;
    double width, lid, keep;
    int ox, oy, w, h;
} eye_job_t;

static eye_job_t s_eye_job[2];
static bool s_pair_pending;
static canvas_t s_back[2];
static double s_back_x[2][BOT_STROKE_MAX], s_back_y[2][BOT_STROKE_MAX];

static void eye_raster(bot_raster_scratch_t *scratch, eye_job_t *j)
{
    canvas_t *eye = j->eye;
    float hw = (float)j->width / 2;
    eye_box(j->xs, j->ys, j->n, j->width, &j->ox, &j->oy, &j->w, &j->h);
    float lid_y = (float)bot_lid_line_y(j->ys, j->n, j->width, j->lid, j->keep);
    bot_raster_lid_box(lid_y, &j->oy, &j->h);
    int w = j->w, h = j->h;
    if (w * h > EYE_HALF_PIXELS && eye->buf != eye->base) {
        eye->buf = eye->base;
        eye->w = 0;
    }
    float fx[BOT_STROKE_MAX], fy[BOT_STROKE_MAX];
    int segs[BOT_STROKE_MAX];
    for (int i = 0; i < j->n; i++) { fx[i] = (float)j->xs[i]; fy[i] = (float)j->ys[i]; }
    for (int i = 0; i + 1 < j->n; i++) segs[i] = i;
    eye->w = w;
    eye->h = h;
    bot_raster_stroke_below(scratch, NULL, eye->buf, lid_y, w, h, j->ox, j->oy, fx, fy, j->n - 1, segs,
                            hw, 0xF4F4F2, 1.0f);
}

static void eyes_show(const eye_job_t j[2])
{
    bool quiet = quiet_begin();
    for (int e = 0; e < 2; e++) dirty_obj(s_eye[e].canvas);
    for (int e = 0; e < 2; e++) {
        canvas_t *eye = j[e].eye;
        lv_canvas_set_buffer(eye->canvas, eye->buf, j[e].w, j[e].h, LV_COLOR_FORMAT_A8);
        lv_obj_set_pos(eye->canvas, j[e].ox, j[e].oy);
        lv_obj_invalidate(eye->canvas);
        eye->x = j[e].ox;
        eye->y = j[e].oy;
    }
    for (int e = 0; e < 2; e++) dirty_obj(s_eye[e].canvas);
    quiet_end(quiet);
}

typedef struct {
    bp_layers_t layers;
    lv_draw_sw_mask_radius_param_t mask[2];
    bool ringed;
} paint_t;
static paint_t s_paint;
static EXT_RAM_BSS_ATTR bp_ring_t s_is;
static atomic_int s_paint_px, s_paint_us;
static EXT_RAM_BSS_ATTR bp_boxes_t s_job_boxes;
static EXT_RAM_BSS_ATTR arc_t s_job_arcs[ARCS];
static int s_job_arcs_n;

static void disc_add(bp_disc_t *d, lv_obj_t *obj, uint32_t rgb, lv_draw_sw_mask_radius_param_t *mask)
{
    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    *d = (bp_disc_t){0};
    if (lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN) || lv_area_get_width(&a) < 2) return;
    *d = (bp_disc_t){.x = a.x1, .y = a.y1, .d = lv_area_get_width(&a), .color = lv_color_to_u16(lv_color_hex(rgb)), .mask = mask};
    lv_draw_sw_mask_radius_init(mask, &a, d->d / 2, false);
}

static void layers_begin(void)
{
    bp_layers_t *l = &s_paint.layers;
    const lv_point_t o = origin();
    lv_area_t a;
    ring_place(&s_is);
    *l = (bp_layers_t){.page = {o.x, o.y, o.x + SCREEN_W - 1, o.y + SCREEN_H - 1}, .rim = {s_rim_image->x + o.x, s_rim_image->y + s_rim_dy + o.y, s_rim_image->w, s_rim_image->h, s_rim_image->pixels}, .ring = &s_is};
    if (s_hint.on) {
        hint_area(&a);
        l->hint = (bp_mask_t){a.x1, a.y1, s_hint.w, s_hint.h, s_hint.mask, lv_color_to_u16(lv_color_hex(USAGE_RED))};
    }
    if (s_glint_idx >= 0) {
        const ring_glint_box_t *b = &GLINT_ART[s_glint_idx].box;
        l->glint = (bp_mask_t){b->x + o.x, b->y + s_glint_dy + o.y, b->w, b->h, s_glint_mask, lv_color_to_u16(lv_color_hex(ring_glint_color(mood_rgb(s_rim_mood), GLINT_MIX)))};
    }
    disc_add(&l->disc[0], s_badge_gap, 0, &s_paint.mask[0]);
    disc_add(&l->disc[1], s_badge_dot, mood_rgb(s_rim_mood), &s_paint.mask[1]);
    for (int e = 0; e < 2; e++)
        if (s_eye[e].w > 0) l->eye[e] = (bp_mask_t){s_eye[e].x + o.x, s_eye[e].y + o.y, s_eye[e].w, s_eye[e].h, s_eye[e].buf, lv_color_to_u16(lv_color_hex(0xF4F4F2))};
    if (lv_obj_has_flag(s_label, LV_OBJ_FLAG_HIDDEN)) return;
    lv_obj_get_coords(s_label, &a);
    l->label.x = a.x1, l->label.y = a.y1, l->label.w = s_label_w, l->label.h = s_label_h;
    l->label.px = s_label_buf;
    l->label.a = (const uint8_t *)(s_label_buf + s_label_w * s_label_h);
}

static void layers_end(void)
{
    for (int i = 0; i < 2; i++)
        if (s_paint.layers.disc[i].d) lv_draw_sw_mask_free_param(&s_paint.mask[i]);
}

static int arc_row(const arc_t *r, uint16_t *out, int y)
{
    const float dy = (float)(y - r->y) + 0.5f, far = r->out * r->out - dy * dy, near = r->in * r->in - dy * dy;
    int px = 0;
    if (y < r->box.y1 || y > r->box.y2 || far <= 0) return 0;
    int xo = (int)ceilf(sqrtf(far)), xi = r->in > 0 && near > 0 ? (int)sqrtf(near) : 0;
    const int span[2][2] = {{r->x - xo, r->x - xi - 1}, {r->x + xi, r->x + xo - 1}};
    for (int i = 0; i < 2; i++) {
        int a = LV_MAX3(span[i][0], r->box.x1, 0), b = LV_MIN3(span[i][1], r->box.x2, SCREEN_W - 1);
        if (a > b) continue;
        bp_row(&s_paint.layers, out, y, a, b);
        px += b - a + 1;
    }
    return px;
}

static void frame_rows(const void *job, int from, int end)
{
    (void)job;
    const bp_boxes_t *b = &s_job_boxes;
    int px = 0;
    for (int y = from; y < end; y++) {
        uint16_t *out = &s_frame[y * SCREEN_W];
        for (int i = 0; i < b->n; i++) {
            if (y < b->r[i].y1 || y > b->r[i].y2) continue;
            bp_row(&s_paint.layers, out, y, b->r[i].x1, b->r[i].x2);
            px += b->r[i].x2 - b->r[i].x1 + 1;
        }
        for (int i = 0; i < s_job_arcs_n; i++) px += arc_row(&s_job_arcs[i], out, y);
        if (!s_paint.ringed) continue;
        int x1[4], x2[4], n = bp_ring_spans(&s_was, &s_is, y, x1, x2);
        for (int i = 0; i < n; i++) {
            bp_row(&s_paint.layers, out, y, x1[i] < 0 ? 0 : x1[i], x2[i] < SCREEN_W ? x2[i] : SCREEN_W - 1);
            px += x2[i] - x1[i] + 1;
        }
    }
    atomic_fetch_add(&s_paint_px, px);
}

static void later_rows(int from, int end)
{
    int64_t started = timing_now();
    frame_rows(NULL, from, end);
    atomic_fetch_add(&s_paint_us, (int)(timing_now() - started));
}

static void later_end(bool last)
{
    layers_end();
    if (!last) return;
    timing_add(SPAN_FACE_LATE, atomic_load(&s_paint_us));
    timing_add(SPAN_FACE_PX, atomic_load(&s_paint_px));
}

static void frame_paint(void)
{
    static const bot_view_rows_ops_t LATER = {8, layers_begin, later_rows, later_end};
    int64_t started = timing_now();
    bool later = s_later && s_later(&LATER);
    s_paint.ringed = s_ring_dirty;
    s_job_boxes = s_dirty;
    memcpy(s_job_arcs, s_arcs, sizeof s_job_arcs);
    s_job_arcs_n = s_arcs_n;
    atomic_store(&s_paint_px, 0);
    atomic_store(&s_paint_us, 0);
    if (later) return;
    layers_begin();
    two_core_start(frame_rows, NULL, SCREEN_H, 8);
    two_core_finish();
    layers_end();
    timing_add(SPAN_FACE_DRAW, timing_now() - started);
    timing_add(SPAN_FACE_PX, atomic_load(&s_paint_px));
}

static void sweep_paint(uint16_t *out, const iris_rect_t *r)
{
    int w = r->x2 - r->x1 + 1;
    for (int y = r->y1; y <= r->y2; y++, out += w) bp_row(&s_paint.layers, out - r->x1, y, r->x1, r->x2);
}

static bool plain(void)
{
    return !bot_face_named() && s_rim_image && s_label_opa == 255 && !s_merge && !s_wipe_on && !s_offline_on && !s_tint.on && lv_obj_is_visible(s_rim_canvas);
}

static bool sweep_begin(void)
{
    if (!s_swept || !plain()) return false;
    layers_begin();
    if (s_glint_idx >= 0 && s_drawn_glint != s_glint_idx) {
        s_drawn_glint = s_glint_idx;
        s_glint_changed = true;
    }
    return true;
}

static void sweep_end(bool sent)
{
    if (sent) layers_end();
    else if (s_swept) lv_obj_invalidate(s_glint);
    s_ring_dirty = s_swept = false;
    s_dirty.n = 0;
}

static bool off_dots(bp_boxes_t *b)
{
    const lv_area_t d = {s_sweep_dots.x1 & ~1, s_sweep_dots.y1 & ~1, s_sweep_dots.x2 | 1, s_sweep_dots.y2 | 1};
    bool met = false;
    for (int i = 0; i < b->n; i++) {
        const iris_rect_t r = b->r[i];
        if (r.x2 < d.x1 || r.x1 > d.x2 || r.y2 < d.y1 || r.y1 > d.y2) continue;
        const iris_rect_t part[] = {{r.x1, r.y1, r.x2, d.y1 - 1}, {r.x1, r.y1 > d.y1 ? r.y1 : d.y1, d.x1 - 1, r.y2 < d.y2 ? r.y2 : d.y2}, {r.x1, d.y2 + 1, r.x2, r.y2}};
        if (r.x2 > d.x2 || b->n + 2 > BP_BOXES) return false;
        met = true;
        memmove(&b->r[i], &b->r[i + 1], (size_t)(--b->n - i) * sizeof r);
        for (int k = 0; k < 3; k++) {
            if (part[k].x1 > part[k].x2 || part[k].y1 > part[k].y2) continue;
            memmove(&b->r[i + 1], &b->r[i], (size_t)(b->n++ - i) * sizeof r);
            b->r[i++] = part[k];
        }
        i--;
    }
    if (met) lv_obj_invalidate_area(s_glint, &d);
    return true;
}

static void dirty_paint(void)
{
    static EXT_RAM_BSS_ATTR bp_boxes_t ring;
    if (!s_dirty.n && !s_ring_dirty && !s_arcs_n) return;
    ring.n = 0;
    bool frame = s_frame && plain();
    if (s_ring_dirty) {
        ring_place(&s_is);
        bp_ring_boxes(&s_was, &s_is, &ring);
    }
    if (frame) {
        frame_paint();
        for (int i = 0; i < s_arcs_n; i++) s_painted(&s_arcs[i].box);
        for (int i = 0; i < s_dirty.n; i++) s_painted(&(lv_area_t){s_dirty.r[i].x1, s_dirty.r[i].y1, s_dirty.r[i].x2, s_dirty.r[i].y2});
        for (int i = 0; i < ring.n; i++) s_painted(&(lv_area_t){ring.r[i].x1, ring.r[i].y1, ring.r[i].x2, ring.r[i].y2});
        s_ring_dirty = false;
    } else {
        for (int i = 0; i < s_arcs_n; i++) dirty_add(&s_arcs[i].box);
        s_arcs_n = 0;
        for (int i = 0; i < s_dirty.n; i++) bp_box(&ring, s_dirty.r[i]);
        static const bot_view_sweep_ops_t OPS = {sweep_begin, sweep_paint, sweep_end};
        if (!s_frame && (s_ring_dirty || s_live) && s_sweep && plain() && off_dots(&ring) && s_sweep(ring.r, ring.n, &OPS)) {
            s_swept = true;
            return;
        }
        for (int i = 0; i < s_dirty.n; i++) lv_obj_invalidate_area(s_glint, &(lv_area_t){s_dirty.r[i].x1, s_dirty.r[i].y1, s_dirty.r[i].x2, s_dirty.r[i].y2});
        if (s_ring_dirty) {
            lv_area_t whole;
            bool any = false;
            for (int i = 0; i < ring.n; i++) area_add(&whole, &any, ring.r[i].x1, ring.r[i].y1, ring.r[i].x2, ring.r[i].y2);
            if (any) lv_obj_invalidate_area(s_glint, &whole);
        }
        s_ring_dirty = false;
    }
    s_arcs_n = 0;
    s_dirty.n = 0;
}

static void eye_task(void *arg)
{
    (void)arg;
    static bot_raster_scratch_t scratch;
    for (;;) {
        xSemaphoreTake(s_eye_go, portMAX_DELAY);
        if (s_pair_pending) eye_raster(&scratch, &s_eye_job[0]);
        eye_raster(&scratch, &s_eye_job[1]);
        xSemaphoreGive(s_eye_done);
    }
}

static void eyes_wait(void)
{
    if (xSemaphoreTake(s_eye_done, pdMS_TO_TICKS(1000)) != pdTRUE) esp_system_abort("bot_view: eye raster task stalled 1 s");
}

static void eyes_prepare(const double ex[2][BOT_STROKE_MAX], const double ey[2][BOT_STROKE_MAX],
                         const bot_stroke_t st[2], const double width[2])
{
    if (s_pair_pending) return;
    const int half = EYE_HALF_PIXELS;
    for (int e = 0; e < 2; e++) {
        int x, y, w, h;
        eye_box(ex[e], ey[e], st[e].n, width[e], &x, &y, &w, &h);
        if (w * h > half || s_eye[e].w * s_eye[e].h > half) return;
        uint8_t *base = s_eye[e].base;
        s_back[e] = (canvas_t){.buf = s_eye[e].buf == base ? base + half : base};
        memcpy(s_back_x[e], ex[e], st[e].n * sizeof(double));
        memcpy(s_back_y[e], ey[e], st[e].n * sizeof(double));
        s_eye_job[e] = (eye_job_t){.eye = &s_back[e], .xs = s_back_x[e], .ys = s_back_y[e], .n = st[e].n,
                                   .width = width[e], .lid = st[e].lid, .keep = st[e].keep};
    }
    s_pair_pending = true;
    xSemaphoreGive(s_eye_go);
}

static bool eyes_accept(const double ex[2][BOT_STROKE_MAX], const double ey[2][BOT_STROKE_MAX],
                        const bot_stroke_t st[2], const double width[2], bool visible)
{
    if (!s_pair_pending) return false;
    if (visible) eyes_wait();
    else if (xSemaphoreTake(s_eye_done, 0) != pdTRUE) return false;
    s_pair_pending = false;
    for (int e = 0; e < 2; e++) {
        const eye_job_t *j = &s_eye_job[e];
        if (j->n != st[e].n || j->width != width[e] || j->lid != st[e].lid || j->keep != st[e].keep ||
            memcmp(j->xs, ex[e], j->n * sizeof(double)) || memcmp(j->ys, ey[e], j->n * sizeof(double))) return false;
    }
    for (int e = 0; e < 2; e++) {
        eye_job_t *j = &s_eye_job[e];
        j->eye = &s_eye[e];
        j->eye->w = j->w;
        j->eye->h = j->h;
        j->eye->buf = s_back[e].buf;
    }
    return true;
}

static bool eyes_draw(const double ex[2][BOT_STROKE_MAX], const double ey[2][BOT_STROKE_MAX], const bot_stroke_t st[2],
                      const double width[2], bool visible)
{
    static bot_raster_scratch_t scratch;
    if (!eyes_accept(ex, ey, st, width, visible)) {
        if (!visible) {
            eyes_prepare(ex, ey, st, width);
            return false;
        }
        for (int e = 0; e < 2; e++)
            s_eye_job[e] = (eye_job_t){.eye = &s_eye[e], .xs = ex[e], .ys = ey[e], .n = st[e].n,
                                       .width = width[e], .lid = st[e].lid, .keep = st[e].keep};
        xSemaphoreGive(s_eye_go);
        eye_raster(&scratch, &s_eye_job[0]);
        eyes_wait();
    }
    eyes_show(s_eye_job);
    return true;
}

bool bot_view_tick(double t, bool wiping)
{
    rim_sync(t);
    label_ahead();
    bool changed = glint_tick(t, wiping);
    dirty_paint();
    return changed;
}

void bot_view_chase(bool merge, bool wipe)
{
    s_merge = merge;
    s_wipe_on = wipe;
    if (!merge && !wipe) label_unwipe();
}

static void label_wipe_eyes(const lw_stroke_t ls[2], lv_area_t *a, bool *any)
{
    double from, to, outer;
    if (!lw_span(ls, 2, CX + s_label_sx, CY + s_rim_dy + s_label_sy, &from, &to, &outer) || outer < LABEL_WIPE_R) return;
    static uint16_t added[LW_BINS];
    int n = lw_add(&s_wipe, from, to, added, LW_BINS);
    label_bins();
    uint8_t *alpha = (uint8_t *)(s_label_buf + s_label_w * s_label_h);
    int lx = LABEL_X + s_label_cx + s_label_sx, ly = LABEL_Y + s_label_cy + s_label_sy + s_rim_dy;
    for (int k = 0; k < n && k < LW_BINS; k++) {
        const bin_box_t *bb = &s_bin_box[added[k]];
        if (bb->x1 < 0) continue;
        for (int y = bb->y0; y <= bb->y1; y++)
            for (int x = bb->x0; x <= bb->x1; x++)
                if (s_label_bin[y * s_label_w + x] == added[k]) alpha[y * s_label_w + x] = 0;
        if (!lv_obj_has_flag(s_label, LV_OBJ_FLAG_HIDDEN))
            area_add(a, any, lx + bb->x0, ly + bb->y0, lx + bb->x1, ly + bb->y1);
    }
}

static void eyes_merged(const double ex[2][BOT_STROKE_MAX], const double ey[2][BOT_STROKE_MAX], const bot_stroke_t st[2],
                        const double width[2])
{
    lv_area_t a;
    bool any = false;
    for (int e = 0; e < 2; e++) {
        if (s_eye[e].w > 0)
            area_add(&a, &any, s_eye[e].x, s_eye[e].y, s_eye[e].x + s_eye[e].w - 1, s_eye[e].y + s_eye[e].h - 1);
        int ox, oy, w, h;
        eye_box(ex[e], ey[e], st[e].n, width[e], &ox, &oy, &w, &h);
        area_add(&a, &any, ox, oy, ox + w - 1, oy + h - 1);
    }
    if (s_wipe_on) {
        lw_stroke_t ls[2] = {{ex[0], ey[0], st[0].n, width[0] / 2}, {ex[1], ey[1], st[1].n, width[1] / 2}};
        label_wipe_eyes(ls, &a, &any);
    }
    if (!any) return;
    lv_point_t o = origin();
    lv_area_move(&a, o.x, o.y);
    lv_obj_invalidate_area(s_glint, &a);
}

void bot_view_update(const bot_pose_t *p, double t)
{
    bot_view_update_rows(p, t, 0, SCREEN_H - 1);
}

static void eye_strokes(const bot_pose_t *p, bot_stroke_t st[2], double ex[2][BOT_STROKE_MAX], double ey[2][BOT_STROKE_MAX], double width[2])
{
    bot_eye_strokes(p, BOT_VIEW_EYE_SCALE, st);
    double k = s_r * (p->scale_x + p->scale_y) / 2;
    for (int e = 0; e < 2; e++) {
        for (int i = 0; i < st[e].n; i++) to_screen(p, st[e].x[i], st[e].y[i], &ex[e][i], &ey[e][i]);
        width[e] = st[e].width * k;
    }
}

static void circle_place(lv_obj_t *c, double x, double y, int r)
{
    lv_area_t was, to = {(int)lround(x) - r, (int)lround(y) - r, 0, 0};
    bool shown = !lv_obj_has_flag(c, LV_OBJ_FLAG_HIDDEN);
    if (shown && lv_obj_get_style_width(c, 0) == 2 * r && lv_obj_get_style_x(c, 0) == to.x1 && lv_obj_get_style_y(c, 0) == to.y1) return;
    bool quiet = quiet_begin();
    lv_obj_get_coords(c, &was);
    lv_obj_set_size(c, 2 * r, 2 * r);
    lv_obj_set_pos(c, to.x1, to.y1);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_HIDDEN);
    if (quiet) {
        lv_obj_update_layout(c);
        lv_obj_get_coords(c, &to);
        int r0 = shown ? lv_area_get_width(&was) / 2 : 0, cx = to.x1 + r, cy = to.y1 + r;
        if (shown && (was.x1 + r0 != cx || was.y1 + r0 != cy)) {
            dirty_add(&was);
            dirty_add(&to);
        } else {
            int in = (r0 < r ? r0 : r) - 2, out = (r0 < r ? r : r0) + 1;
            dirty_arc(cx, cy, (float)(in > 0 ? in : 0), (float)out, &(lv_area_t){cx - out, cy - out, cx + out - 1, cy + out - 1});
        }
    }
    quiet_end(quiet);
}

static void circle_hide(lv_obj_t *c)
{
    if (lv_obj_has_flag(c, LV_OBJ_FLAG_HIDDEN)) return;
    bool quiet = quiet_begin();
    dirty_obj(c);
    lv_obj_add_flag(c, LV_OBJ_FLAG_HIDDEN);
    quiet_end(quiet);
}

static void badge_show(const bot_pose_t *p)
{
    static double was;
    s_badge_moves |= p->badge != was;
    was = p->badge;
    if (p->badge <= 0.01) {
        circle_hide(s_badge_gap);
        circle_hide(s_badge_dot);
        return;
    }
    double cx, cy;
    bot_pose_t neutral = {.scale_x = 1, .scale_y = 1};
    to_screen(&neutral, cos(M_PI / 4) * 0.98, sin(M_PI / 4) * 0.98, &cx, &cy);
    cy += s_rim_dy;
    circle_place(s_badge_gap, cx, cy, (int)lround(0.3 * p->badge * s_r));
    circle_place(s_badge_dot, cx, cy, (int)lround(0.22 * p->badge * s_r));
}

void bot_view_prepare(const bot_pose_t *p)
{
    static EXT_RAM_BSS_ATTR bot_stroke_t st[2];
    static EXT_RAM_BSS_ATTR double ex[2][BOT_STROKE_MAX], ey[2][BOT_STROKE_MAX], width[2];
    eye_strokes(p, st, ex, ey, width);
    eyes_prepare(ex, ey, st, width);
}

bool bot_view_update_rows(const bot_pose_t *p, double t, int y1, int y2)
{
    /* Static, not stack: large locals overflowed the BSP's 8 KB LVGL task stack. */
    static bot_stroke_t st[2];
    static double ex[2][BOT_STROKE_MAX], ey[2][BOT_STROKE_MAX], width[2];

    s_rim_ratio = (float)(p->scale_y / p->scale_x);
    /* Even offsets only: the panel driver rounds areas to 2 px. */
    int dy = bot_rim_dy(p, s_r, HOP_SCALE);
    s_rim_pose_dy = dy;
    s_lap_on = p->lap;
    s_lap_at = p->lap_at;
    rim_sync(t);
    if (s_label_late) host_sync();

    eye_strokes(p, st, ex, ey, width);
    bool visible = y1 <= 0 && y2 >= SCREEN_H - 1;
    if (!visible) {
        int dy = origin().y;
        for (int e = 0; e < 2 && !visible; e++) {
            int x, y, w, h;
            eye_box(ex[e], ey[e], st[e].n, width[e], &x, &y, &w, &h);
            int old = s_eye[e].y + dy;
            visible = (y + dy <= y2 && y + dy + h > y1) || (s_eye[e].h > 0 && old <= y2 && old + s_eye[e].h > y1);
        }
    }
    if (visible && (s_merge || (glint_enabled() && !recording()))) eyes_merged(ex, ey, st, width);
    bool drawn = (visible || !s_wipe_on) && eyes_draw(ex, ey, st, width, visible);

    badge_show(p);
    return drawn;
}

void bot_view_rim_hold(bool hold)
{
    if (!s_rim_task) return;
    rim_slots_hold(&s_slots, hold, &RIM_OPS);
}
