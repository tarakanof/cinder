#include "bot_face.h"

#include <math.h>
#include <stdatomic.h>
#include <string.h>

#include "bot_paint.h"
#include "bot_sol.h"
#include "comet.h"
#include "config_store.h"
#include "draw/lv_draw_label_private.h"
#include "draw/lv_draw_private.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "iris.h"
#include "iris_fx.h"
#include "join_view.h"
#include "misc/lv_area_private.h"
#include "moment_view.h"
#include "page_fx.h"
#include "timing.h"
#include "two_core.h"

#define SCREEN_W 472
#define SCREEN_H 466
#define FACE_X 3
#define FACE_PX 466
#define KEEP_INTERNAL (40 * 1024)
#define SPRITE_DY (-30)
#define NAME_Y 62
#define STATUS_Y 269
#define PLACE_Y 325
#define NOTE_SOL_Y 292
#define NOTE_COMET_Y 290
#define SHUT_S 0.09
#define OPEN_S 0.14
#define SHUT_ENOUGH 0.9
#define BACK_S 0.25
#define DRIFT_PX 6
#define GLYPHS (2 * BOT_MSG_MAX)
#define LINE_PAD 2
#define SHARE_PX 4000
#define SHARE_ROWS 12
#define PAINT_ROWS 24
#define HIDDEN_PX 5000
#define JOIN_PX 4000
#define BULLET "\xE2\x80\xA2 "
#define INK_SOL 0x451B12
#define INK_COMET 0xFFFDF4
#define INK_GOLD 0xFFE490
#define INK_CORAL 0xFF886A

_Static_assert(BOT_SOL_SIZE == FACE_PX && COMET_SIZE == FACE_PX, "both faces fill the round panel");
_Static_assert(sizeof(comet_dirty_t) < 512, "the dirty list goes on the LVGL task's stack");

static const char *TAG = "face";

typedef enum { LETTERS_NONE, LETTERS_READY, LETTERS_FAILED } letters_t;

static EXT_RAM_BSS_ATTR struct {
    lv_obj_t *page, *classic, *root, *face, *line[2], *name;
    void *state, *cache;
    uint8_t *letters;
    bp_mask_t mask[2];
    letters_t lettered;
    bot_style_t style;
    bot_style_save_t save;
    double name_until, push_at, last_t;
    bool fresh;
    bool text;
    double shut;
    bot_msg_t msg;
    int opa;
    comet_dirty_t hidden;
} F;

static EXT_RAM_BSS_ATTR struct {
    bp_glyph_t g[GLYPHS];
    int end[2];
} s_ink;

static bot_sol_t *sol(void) { return F.state; }
static comet_t *comet(void) { return F.state; }

static void drain(lv_layer_t *l)
{
    lv_display_t *d = lv_obj_get_display(F.face);
    while (l->draw_task_head) {
        lv_draw_dispatch_wait_for_request();
        if (lv_draw_dispatch_layer(d, l)) continue;
        lv_draw_wait_for_finish();
        lv_draw_dispatch_request();
    }
}

typedef struct {
    uint16_t *px;
    int stride, bx, by, bw, bh, cx, cy, cw;
} canvas_t;

static void draw_rows(const void *job, int from, int end)
{
    const canvas_t *c = job;
    if (F.style == BOT_STYLE_SOL) {
        bot_sol_target_t dst = {c->px, c->stride, c->bx, c->by, c->bw, c->bh};
        bot_sol_draw(sol(), &dst, &(bot_sol_box_t){c->cx, c->cy + from, c->cw, end - from});
    } else {
        comet_dst_t dst = {c->px, c->stride, {c->bx, c->by, c->bw, c->bh, false}};
        comet_draw(comet(), &dst, &(comet_rect_t){c->cx, c->cy + from, c->cw, end - from, false});
    }
}

static void face_event(lv_event_t *e)
{
    lv_area_t at;
    lv_obj_get_coords(lv_event_get_target_obj(e), &at);
    if (lv_event_get_code(e) == LV_EVENT_COVER_CHECK) {
        const lv_area_t *a = lv_event_get_cover_area(e);
        bool in = a->x1 >= at.x1 && a->y1 >= at.y1 && a->x2 <= at.x2 && a->y2 <= at.y2;
        if (in) lv_event_set_cover_res(e, LV_COVER_RES_COVER);
        return;
    }
    lv_layer_t *l = lv_event_get_layer(e);
    if (!F.state || !l->draw_buf || l->draw_buf->header.cf != LV_COLOR_FORMAT_RGB565) return;
    drain(l);
    int64_t t0 = timing_now();
    const canvas_t c = {(uint16_t *)l->draw_buf->data, (int)l->draw_buf->header.stride / 2, l->buf_area.x1 - at.x1, l->buf_area.y1 - at.y1,
                        lv_area_get_width(&l->buf_area), lv_area_get_height(&l->buf_area), l->_clip_area.x1 - at.x1, l->_clip_area.y1 - at.y1,
                        lv_area_get_width(&l->_clip_area)};
    int rows = lv_area_get_height(&l->_clip_area);
    if (rows * c.cw < SHARE_PX) {
        draw_rows(&c, 0, rows);
    } else {
        two_core_start(draw_rows, &c, rows, SHARE_ROWS);
        two_core_finish();
    }
    timing_add(SPAN_FACE_DRAW, timing_now() - t0);
}

static lv_obj_t *layer(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, SCREEN_W, SCREEN_H);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    return o;
}

lv_obj_t *bot_face_create(lv_obj_t *parent)
{
    F.page = parent;
    F.push_at = -1e9;
    F.classic = layer(parent);
    return F.classic;
}

static void detach(void)
{
    if (F.root) lv_obj_delete(F.root);
    F.root = F.face = F.line[0] = F.line[1] = NULL;
    heap_caps_free(F.state);
    heap_caps_free(F.cache);
    F.state = F.cache = NULL;
    F.letters = NULL;
    F.lettered = LETTERS_NONE;
}

static void *state_alloc(size_t n)
{
    void *p = NULL;
    if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL) >= KEEP_INTERNAL + n &&
        heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) >= 2 * n + KEEP_INTERNAL / 2)
        p = heap_caps_malloc(n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    return p ? p : heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
}

static bool attach(bot_style_t style, double t)
{
    F.state = state_alloc(style == BOT_STYLE_SOL ? sizeof(bot_sol_t) : sizeof(comet_t));
    if (!F.state) return false;
    size_t bytes = style == BOT_STYLE_SOL ? bot_sol_cache_bytes() : comet_cache_bytes(), letters = style == BOT_STYLE_COMET ? BOT_FACE_LETTERS : 0;
    F.cache = heap_caps_malloc(bytes + letters, MALLOC_CAP_SPIRAM);
    if (F.cache && letters) F.letters = (uint8_t *)F.cache + bytes;
    if (!F.cache) {
        ESP_LOGW(TAG, "%s draws slower without its cache: no block of %u B, PSRAM %u B free, largest %u B", bot_style_name(style), (unsigned)(bytes + letters),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
        bytes = 0;
    }
    if (style == BOT_STYLE_SOL) bot_sol_init(sol(), F.cache, bytes);
    else comet_init(comet(), F.cache, bytes, t);
    F.root = layer(F.page);
    lv_obj_move_to_index(F.root, 1);
    F.face = layer(F.root);
    lv_obj_set_pos(F.face, FACE_X, 0);
    lv_obj_set_size(F.face, FACE_PX, FACE_PX);
    lv_obj_add_event_cb(F.face, face_event, LV_EVENT_COVER_CHECK, NULL);
    lv_obj_add_event_cb(F.face, face_event, LV_EVENT_DRAW_MAIN, NULL);
    for (int i = 0; i < 2; i++) {
        F.line[i] = lv_label_create(F.root);
        lv_obj_remove_flag(F.line[i], LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_text_align(F.line[i], LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(F.line[i], LV_LABEL_LONG_DOT);
        lv_label_set_text(F.line[i], "");
        lv_obj_add_flag(F.line[i], LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_update_layout(F.root);
    return true;
}

static void hide(lv_obj_t *o, bool on)
{
    if (on == lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return;
    if (on) lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
}

static void use(bot_style_t style, double t)
{
    detach();
    if (style != BOT_STYLE_CLASSIC && !attach(style, t)) {
        ESP_LOGW(TAG, "no memory for %s: showing Classic", bot_style_name(style));
        style = BOT_STYLE_CLASSIC;
    }
    F.style = style;
    F.fresh = true;
    F.hidden.n = 0;
    F.text = false;
    F.shut = 0;
    F.opa = 0;
    memset(&F.msg, 0, sizeof F.msg);
    bool styled = style != BOT_STYLE_CLASSIC;
    hide(F.classic, styled);
    moment_view_look(styled ? SPRITE_DY : 0, styled);
}

void bot_face_start(int stored, double t)
{
    bot_style_t style = bot_style_from(stored);
    bot_style_save_init(&F.save, style);
    if (style != BOT_STYLE_CLASSIC) use(style, t);
}

bot_style_t bot_face_style(void) { return F.style; }

bool bot_face_styled(void) { return F.style != BOT_STYLE_CLASSIC; }

bool bot_face_named(void) { return F.name != NULL; }

void bot_face_leave(void)
{
    if (F.name) lv_obj_delete(F.name);
    F.name = NULL;
}

static void name_show(double t)
{
    if (!F.name) {
        F.name = lv_label_create(F.page);
        lv_obj_remove_flag(F.name, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_text_font(F.name, &lv_font_montserrat_30, 0);
        lv_obj_set_style_text_color(F.name, lv_color_white(), 0);
        lv_obj_set_style_bg_color(F.name, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(F.name, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(F.name, 20, 0);
        lv_obj_set_style_pad_hor(F.name, 18, 0);
        lv_obj_set_style_pad_ver(F.name, 4, 0);
        lv_obj_align(F.name, LV_ALIGN_TOP_MID, 0, NAME_Y);
    }
    lv_label_set_text_static(F.name, bot_style_name(F.style));
    F.name_until = t + BOT_STYLE_NAME_S;
}

void bot_face_swipe(int steps, double t)
{
    bot_style_t next = bot_style_step(F.style, steps);
    if (next != F.style) use(next, t);
    bot_style_save_want(&F.save, F.style, t);
    name_show(t);
}

void bot_face_push(double t) { F.push_at = t; }

void bot_face_tick(double t, bool now)
{
    if (F.name && t >= F.name_until) bot_face_leave();
    join_view_plate(bot_face_styled() && !lv_obj_has_flag(F.page, LV_OBJ_FLAG_HIDDEN));
    if (bot_style_save_due(&F.save, t, now)) config_store_want_bot_style((int)F.save.saved);
}

static int text_w(const char *s, int n, const lv_font_t *font)
{
    char cut[BOT_MSG_MAX];
    lv_point_t p;
    if (n >= (int)sizeof cut) n = (int)sizeof cut - 1;
    memcpy(cut, s, (size_t)n);
    cut[n] = 0;
    lv_text_get_size(&p, cut, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return p.x;
}

static int room(int cy, const lv_font_t *font)
{
    int base = cy + (font->line_height + 1) / 2 - font->base_line, top = base - font->line_height * 3 / 4, bottom = base + font->line_height / 5;
    if (F.style == BOT_STYLE_COMET) return bottom <= COMET_TEXT_TOP.y + COMET_TEXT_TOP.h ? COMET_TEXT_TOP.w : COMET_TEXT_BOTTOM.w;
    int a = bot_sol_label_half_width(top), b = bot_sol_label_half_width(bottom - 1);
    return 2 * (a < b ? a : b);
}

static bool fits(const char *s, int n, const lv_font_t *font, int cy) { return text_w(s, n, font) <= room(cy, font); }

static void line_set(int i, const char *s, const lv_font_t *font, int cy)
{
    lv_obj_t *l = F.line[i];
    int w = room(cy, font), spare = (w - text_w(s, (int)strlen(s), font)) / 2 - LINE_PAD, y = cy - font->line_height / 2;
    if (spare > 0) w -= 2 * spare;
    if (!strcmp(lv_label_get_text(l), s) && lv_obj_get_style_text_font(l, 0) == font && lv_obj_get_style_width(l, 0) == w && lv_obj_get_style_y(l, 0) == y) return;
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_size(l, w, font->line_height);
    lv_obj_align(l, LV_ALIGN_TOP_MID, 0, y);
    lv_label_set_text(l, s);
}

static void status_lay(const bot_msg_t *m)
{
    static const lv_font_t *const FONT[] = {&lv_font_montserrat_30, &lv_font_montserrat_24, &lv_font_montserrat_18};
    const char *s = m->sub;
    const lv_font_t *font = NULL;
    for (int i = 0; i < 3 && !font; i++)
        if (fits(m->sub, (int)strlen(m->sub), FONT[i], PLACE_Y)) font = FONT[i];
    for (int i = 1; i < 3 && !font && m->brief[0]; i++)
        if (fits(m->brief, (int)strlen(m->brief), FONT[i], PLACE_Y)) s = m->brief, font = FONT[i];
    line_set(0, m->top, &lv_font_montserrat_48, STATUS_Y);
    line_set(1, s, font ? font : FONT[2], PLACE_Y);
}

static int split(const char *s, const lv_font_t *font, int y1, int y2)
{
    int best = 0, least = 0;
    for (int i = 1; s[i]; i++) {
        if (s[i] != ' ' || !s[i + 1] || s[i - 1] == BULLET[2] || !fits(s, i, font, y1) || !fits(s + i + 1, (int)strlen(s + i + 1), font, y2)) continue;
        int a = text_w(s, i, font), b = text_w(s + i + 1, (int)strlen(s + i + 1), font), wide = a > b ? a : b;
        if (!best || wide < least) best = i, least = wide;
    }
    return best;
}

static const char *past_bullet(const char *s) { return strncmp(s, BULLET, strlen(BULLET)) ? s : s + strlen(BULLET); }

static void note_lay(const bot_msg_t *m)
{
    static const lv_font_t *const FONT[] = {&lv_font_montserrat_48, &lv_font_montserrat_30, &lv_font_montserrat_24, &lv_font_montserrat_18};
    int mid = F.style == BOT_STYLE_SOL ? NOTE_SOL_Y : NOTE_COMET_Y;
    for (int i = 0; i < 4; i++) {
        const lv_font_t *font = FONT[i];
        int y1 = mid - font->line_height / 2, y2 = y1 + font->line_height, at;
        if (fits(m->top, (int)strlen(m->top), font, mid)) {
            line_set(0, m->top, font, mid);
            line_set(1, "", font, y2);
            return;
        }
        if ((at = split(m->top, font, y1, y2)) > 0) {
            char first[BOT_MSG_MAX];
            memcpy(first, m->top, (size_t)at);
            first[at] = 0;
            line_set(0, first, font, y1);
            line_set(1, past_bullet(m->top + at + 1), font, y2);
            return;
        }
    }
    line_set(0, m->top, FONT[3], mid);
    line_set(1, "", FONT[3], mid + FONT[3]->line_height);
}

static void ink(const bot_msg_t *m, bot_mood_t face)
{
    bool status = m->kind == BOT_MSG_STATUS;
    uint32_t rgb[2] = {INK_SOL, INK_SOL};
    if (F.style == BOT_STYLE_COMET) {
        rgb[0] = INK_COMET;
        rgb[1] = !status ? INK_COMET : face == BOT_ERROR ? INK_CORAL : INK_GOLD;
    }
    for (int i = 0; i < 2; i++) {
        lv_color_t c = lv_color_hex(rgb[i]);
        if (!lv_color_eq(lv_obj_get_style_text_color(F.line[i], 0), c)) lv_obj_set_style_text_color(F.line[i], c, 0);
    }
}

static bool text_show(const bot_msg_t *m, bot_mood_t face, int opa)
{
    bool changed = false;
    if (m->kind != BOT_MSG_NONE) {
        ink(m, face);
        if (memcmp(m, &F.msg, sizeof *m) != 0) {
            if (m->kind == BOT_MSG_STATUS) status_lay(m);
            else note_lay(m);
            F.msg = *m;
            F.lettered = LETTERS_NONE;
            changed = true;
        }
    }
    if (opa == F.opa) return changed;
    for (int i = 0; i < 2; i++) {
        if (opa) lv_obj_set_style_text_opa(F.line[i], (lv_opa_t)opa, 0);
        hide(F.line[i], !opa);
    }
    F.opa = opa;
    return true;
}

static void redraw(int x, int y, int w, int h, int64_t *px)
{
    lv_area_t at;
    lv_obj_get_coords(F.face, &at);
    lv_area_t a = {at.x1 + x, at.y1 + y, at.x1 + x + w - 1, at.y1 + y + h - 1};
    lv_obj_invalidate_area(F.face, &a);
    *px += (int64_t)w * h;
}

static double seen_at(const bot_face_in_t *in, int r) { return in->iris_at > 0 ? in->iris_at + iris_time(r - DRIFT_PX) : 0; }

static void handoff(const bot_face_in_t *in, bool want, bool at_once, double dt)
{
    const bot_pose_t *p = in->pose;
    if (want == F.text) {
        F.shut = fmax(0, F.shut - dt / OPEN_S);
        return;
    }
    F.shut = fmin(1, F.shut + dt / SHUT_S);
    bool closed = fmax(fmax(F.shut, in->lid), fmin(p->lid_l, p->lid_r)) >= SHUT_ENOUGH;
    if (closed || at_once || p->face == BOT_SLEEPY) F.text = want;
    if (at_once) F.shut = 0;
}

typedef struct {
    uint16_t *px;
    lv_area_t at, rows;
    comet_rect_t dots;
    comet_dirty_t d;
    int open;
    bool bare, letters, kept;
    comet_rect_t top;
} paint_t;

static bool cross(const comet_rect_t *a, const comet_rect_t *b)
{
    return a->x < b->x + b->w && b->x < a->x + a->w && a->y < b->y + b->h && b->y < a->y + a->h;
}

static EXT_RAM_BSS_ATTR struct {
    bot_style_t style;
    comet_dst_t dst;
    int n, y1, y2;
    comet_rect_t r[2 * COMET_MAX_RECTS];
    bp_mask_t letters[2];
    uint16_t ink[2];
    uint8_t opa;
} s_job;
static atomic_int s_job_us;

static void sol_rect(const comet_rect_t *r)
{
    const comet_rect_t *at = &s_job.dst.at;
    const bot_sol_target_t dst = {s_job.dst.px, s_job.dst.stride, at->x, at->y, at->w, at->h};
    const iris_rect_t clip = {r->x, r->y, r->x + r->w - 1, r->y + r->h - 1};
    uint16_t *origin = s_job.dst.px - at->y * s_job.dst.stride - at->x;
    bot_sol_draw(sol(), &dst, &(bot_sol_box_t){r->x, r->y, r->w, r->h});
    for (int line = 0, i = 0; line < 2 && s_job.opa; line++)
        for (; i < s_ink.end[line]; i++) bp_glyph(&s_ink.g[i], s_job.ink[line], s_job.opa, origin, s_job.dst.stride, &clip);
}

static void job_rows(int from, int end)
{
    if (s_job.style != F.style || !F.state) return;
    int64_t t0 = timing_now();
    const int top = from > s_job.y1 ? from : s_job.y1, last = end <= s_job.y2 ? end - 1 : s_job.y2;
    from += s_job.dst.at.y, end += s_job.dst.at.y;
    for (int i = 0; i < s_job.n; i++) {
        comet_rect_t r = s_job.r[i];
        int y1 = r.y + r.h < end ? r.y + r.h : end;
        if (r.y < from) r.y = (int16_t)from;
        r.h = (int16_t)(y1 - r.y);
        if (r.h <= 0) continue;
        if (s_job.style == BOT_STYLE_SOL) sol_rect(&r);
        else comet_draw(comet(), &s_job.dst, &r);
    }
    for (int y = top; F.letters && y <= last; y++)
        for (int i = 0; i < 2; i++) bp_mask_row(&s_job.letters[i], s_job.dst.px + y * SCREEN_W, y, 0, SCREEN_W - 1);
    atomic_fetch_add(&s_job_us, (int)(timing_now() - t0));
}

static void job_begin(void) {}

static void job_end(bool last)
{
    if (last) timing_add(SPAN_FACE_LATE, atomic_load(&s_job_us));
}

static bool paint_start(paint_t *p, bool music)
{
    lv_area_t dots;
    p->px = iris_fx_frame(&p->open);
    if (!p->px || !p->open || !iris_fx_drawn(&p->rows) || bot_face_named() || music || moment_view_busy() || !page_fx_clear(&dots)) return false;
    lv_obj_get_coords(F.face, &p->at);
    p->dots = (comet_rect_t){dots.x1 - p->at.x1, dots.y1 - p->at.y1, lv_area_get_width(&dots), lv_area_get_height(&dots), false};
    return true;
}

static bool on_text(const comet_rect_t *r) { return cross(r, &COMET_TEXT_TOP) || cross(r, &COMET_TEXT_BOTTOM); }

static bool under_text(const paint_t *p, const comet_rect_t *r) { return p->bare && on_text(r) && !(p->kept && cross(r, &p->top)); }

static bool shows(const paint_t *p, const comet_rect_t *r)
{
    int x1 = p->at.x1 + r->x - IRIS_CX, x2 = x1 + r->w, y1 = p->at.y1 + r->y - IRIS_CY, y2 = y1 + r->h;
    int dx = x1 > 0 ? x1 : x2 < 0 ? -x2 : 0, dy = y1 > 0 ? y1 : y2 < 0 ? -y2 : 0;
    return dx * dx + dy * dy < p->open * p->open;
}

static void gather(comet_dirty_t *d, comet_rect_t r, int worth)
{
    for (int i = 0; i < d->n;) {
        const comet_rect_t a = d->r[i];
        int x = a.x < r.x ? a.x : r.x, y = a.y < r.y ? a.y : r.y;
        int w = (a.x + a.w > r.x + r.w ? a.x + a.w : r.x + r.w) - x, h = (a.y + a.h > r.y + r.h ? a.y + a.h : r.y + r.h) - y;
        if ((!worth && !cross(&a, &r)) || w * h > a.w * a.h + r.w * r.h + worth) {
            i++;
            continue;
        }
        r = (comet_rect_t){(int16_t)x, (int16_t)y, (int16_t)w, (int16_t)h, false};
        d->r[i] = d->r[--d->n];
        i = 0;
    }
    d->r[d->n++] = r;
}

static void lines_wipe(paint_t *p)
{
    lv_display_t *disp = lv_obj_get_display(F.face);
    if (p->d.n + 2 > COMET_MAX_RECTS) return;
    lv_display_enable_invalidation(disp, false);
    for (int i = 0; i < 2; i++) {
        lv_area_t a;
        lv_obj_get_coords(F.line[i], &a);
        hide(F.line[i], true);
        if (lv_area_get_width(&a) > 0 && lv_area_get_height(&a) > 0)
            gather(&p->d, (comet_rect_t){(int16_t)(a.x1 - p->at.x1), (int16_t)(a.y1 - p->at.y1), (int16_t)lv_area_get_width(&a), (int16_t)lv_area_get_height(&a), false}, 0);
    }
    lv_display_enable_invalidation(disp, true);
}

static struct {
    lv_area_t box, face;
    bp_mask_t *to;
    bool ok;
} s_letters;

static void letter_keep(lv_draw_task_t *t, lv_draw_glyph_dsc_t *g, lv_draw_fill_dsc_t *fill, const lv_area_t *area)
{
    (void)t, (void)area;
    if (fill || !g || g->format < LV_FONT_GLYPH_FORMAT_A1 || g->format > LV_FONT_GLYPH_FORMAT_A8) {
        s_letters.ok = false;
        return;
    }
    const lv_draw_buf_t *b = s_letters.ok ? lv_font_get_glyph_bitmap(g->g, g->_draw_buf) : NULL;
    if (!b) {
        s_letters.ok = false;
        return;
    }
    const lv_area_t *at = g->letter_coords, *box = &s_letters.box;
    for (int y = at->y1; y <= at->y2 && y <= box->y2; y++) {
        const uint8_t *a = b->data + (y - at->y1) * (int)b->header.stride;
        uint8_t *to = (uint8_t *)s_letters.to->a + (y - box->y1) * s_letters.to->w - box->x1;
        for (int x = at->x1; x <= at->x2; x++, a++) {
            if (!*a) continue;
            if (y < box->y1 || x < box->x1 || x > box->x2 || to[x]) {
                s_letters.ok = false;
                return;
            }
            to[x] = *a;
        }
    }
}

static letters_t letters_make(void)
{
    lv_area_t face;
    size_t used = 0;
    lv_obj_get_coords(F.face, &face);
    F.lettered = LETTERS_FAILED;
    for (int i = 0; i < 2; i++) {
        lv_area_t *box = &s_letters.box;
        lv_obj_get_coords(F.line[i], box);
        const int w = lv_area_get_width(box), h = lv_area_get_height(box);
        F.mask[i] = (bp_mask_t){0};
        if (!lv_label_get_text(F.line[i])[0] || w <= 0 || h <= 0) continue;
        if (used + (size_t)(w * h) > BOT_FACE_LETTERS) return F.lettered;
        lv_draw_label_dsc_t d;
        lv_draw_label_dsc_init(&d);
        d.text = lv_label_get_text(F.line[i]);
        lv_obj_init_draw_label_dsc(F.line[i], LV_PART_MAIN, &d);
        lv_draw_task_t t = {.draw_dsc = &d, .clip_area = *box};
        F.mask[i] = (bp_mask_t){box->x1 - face.x1, box->y1 - face.y1, w, h, F.letters + used, 0};
        memset(F.letters + used, 0, (size_t)(w * h));
        used += (size_t)(w * h);
        s_letters.to = &F.mask[i];
        s_letters.ok = true;
        lv_draw_label_iterate_characters(&t, &d, box, letter_keep);
        if (!s_letters.ok) return F.lettered;
    }
    return F.lettered = LETTERS_READY;
}

static void line_box(paint_t *p, int i, comet_rect_t *r, int *n)
{
    lv_area_t a;
    lv_obj_get_coords(F.line[i], &a);
    if (lv_area_get_width(&a) > 0 && lv_area_get_height(&a) > 0)
        r[(*n)++] = (comet_rect_t){(int16_t)(a.x1 - p->at.x1), (int16_t)(a.y1 - p->at.y1), (int16_t)lv_area_get_width(&a), (int16_t)lv_area_get_height(&a), false};
}

static void letters_show(paint_t *p, const bot_msg_t *m, bot_mood_t face, int64_t *px)
{
    lv_display_t *disp = lv_obj_get_display(F.face);
    comet_rect_t r[4];
    int n = 0;
    p->bare = F.text && !F.opa;
    p->letters = p->kept = false;
    if (!F.text || m->kind != BOT_MSG_STATUS || !F.letters || p->d.n + 4 > COMET_MAX_RECTS || (F.opa && !memcmp(m, &F.msg, sizeof *m))) return;
    lv_obj_update_layout(F.root);
    const bool kept = F.opa == 255 && F.msg.kind == BOT_MSG_STATUS && !strcmp(F.msg.top, m->top);
    for (int i = kept; i < 2 && F.opa; i++) line_box(p, i, r, &n);
    lv_display_enable_invalidation(disp, false);
    text_show(m, face, 255);
    lv_obj_update_layout(F.root);
    p->letters = (F.lettered == LETTERS_NONE ? letters_make() : F.lettered) == LETTERS_READY;
    lv_display_enable_invalidation(disp, true);
    if (!p->letters) {
        for (int i = 0; i < n; i++) redraw(r[i].x, r[i].y, r[i].w, r[i].h, px);
        for (int i = 0; i < 2; i++) lv_obj_invalidate(F.line[i]);
        return;
    }
    p->bare = true;
    if (kept) {
        int one = 0;
        line_box(p, 0, &p->top, &one);
        p->kept = one;
    }
    for (int i = kept; i < 2; i++) line_box(p, i, r, &n);
    for (int i = 0; i < n; i++) gather(&p->d, r[i], 0);
}

static void letters_place(const paint_t *p)
{
    for (int i = 0; i < 2; i++) {
        s_job.letters[i] = p->letters && !(p->kept && !i) ? F.mask[i] : (bp_mask_t){0};
        s_job.letters[i].x += p->at.x1;
        s_job.letters[i].y += p->at.y1;
        s_job.letters[i].color = lv_color_to_u16(lv_obj_get_style_text_color(F.line[i], 0));
    }
}

static void letters_ahead(const bot_face_in_t *in, const bot_msg_t *m)
{
    static EXT_RAM_BSS_ATTR bot_msg_t next;
    if (F.style != BOT_STYLE_COMET || !F.letters || F.opa || F.text || m->kind != BOT_MSG_NONE || in->pose->mood == in->pose->face) return;
    bot_msg_pick(&(bot_msg_in_t){.face = in->pose->mood, .offline = in->offline, .age = in->age, .host = in->host, .show_host = in->show_host}, &next);
    if (next.kind != BOT_MSG_STATUS) return;
    text_show(&next, in->pose->mood, 0);
    if (F.lettered != LETTERS_NONE) return;
    lv_obj_update_layout(F.root);
    letters_make();
}

static void trim(comet_dirty_t *d, int y1, int y2)
{
    int n = 0;
    for (int i = 0; i < d->n; i++) {
        comet_rect_t r = d->r[i];
        int a = r.y > y1 ? r.y : y1, b = r.y + r.h < y2 ? r.y + r.h : y2;
        if (a >= b) continue;
        r.y = (int16_t)a;
        r.h = (int16_t)(b - a);
        d->r[n++] = r;
    }
    d->n = n;
}

static void hidden_wait(paint_t *p, bool busy)
{
    comet_dirty_t *h = &F.hidden, *d = &p->d;
    int fresh = d->n, held, room = busy ? 0 : HIDDEN_PX;
    d->n = 0;
    for (int i = 0; i < fresh; i++) {
        const comet_rect_t r = d->r[i];
        gather(!shows(p, &r) && !under_text(p, &r) && h->n < COMET_MAX_RECTS ? h : d, r, 0);
    }
    held = h->n;
    h->n = 0;
    for (int i = 0; i < held; i++) {
        const comet_rect_t r = h->r[i];
        if (d->n == COMET_MAX_RECTS || (!shows(p, &r) && !under_text(p, &r) && room <= 0)) {
            h->r[h->n++] = r;
            continue;
        }
        room -= r.w * r.h;
        gather(d, r, 0);
    }
}

static bool hidden_shows(const paint_t *p)
{
    for (int i = 0; i < F.hidden.n; i++)
        if (shows(p, &F.hidden.r[i])) return true;
    return false;
}

static void hidden_redraw(int64_t *px)
{
    comet_dirty_t *h = &F.hidden;
    int held = h->n;
    h->n = 0;
    for (int i = 0; i < held; i++) gather(h, h->r[i], JOIN_PX);
    for (int i = 0; i < h->n; i++) redraw(h->r[i].x, h->r[i].y, h->r[i].w, h->r[i].h, px);
    h->n = 0;
}

static void paint(paint_t *p, int64_t *px)
{
    static const lv_area_t frame = {0, 0, SCREEN_W - 1, SCREEN_H - 1};
    bool under = false;
    for (int i = 0; i < p->d.n; i++) {
        const comet_rect_t *r = &p->d.r[i];
        if (F.text && on_text(r) && !under_text(p, r)) {
            redraw(r->x, r->y, r->w, r->h, px);
            continue;
        }
        s_job.r[s_job.n++] = *r;
        lv_area_t a = {(p->at.x1 + r->x) & ~1, (p->at.y1 + r->y) & ~1, (p->at.x1 + r->x + r->w - 1) | 1, (p->at.y1 + r->y + r->h - 1) | 1};
        *px += (int64_t)r->w * r->h;
        under |= cross(r, &p->dots);
        if (lv_area_intersect(&a, &a, &frame)) iris_fx_painted(&a);
    }
    if (under) redraw(p->dots.x, p->dots.y, p->dots.w, p->dots.h, px);
}

static void job_open(const paint_t *p)
{
    s_job.style = F.style;
    s_job.dst = (comet_dst_t){p->px, SCREEN_W, {(int16_t)-p->at.x1, (int16_t)-p->at.y1, SCREEN_W, SCREEN_H, false}};
    s_job.n = 0;
    s_job.y1 = p->rows.y1, s_job.y2 = p->rows.y2;
}

static void job_hand(void)
{
    static const bot_view_rows_ops_t LATER = {PAINT_ROWS, job_begin, job_rows, job_end};
    atomic_store(&s_job_us, 0);
    if (s_job.n) iris_fx_later(&LATER);
}

static void ink_keep(lv_draw_task_t *t, lv_draw_glyph_dsc_t *g, lv_draw_fill_dsc_t *fill, const lv_area_t *area)
{
    (void)t, (void)area;
    const lv_area_t *box = &s_letters.box;
    const lv_font_t *font = g ? g->g->resolved_font : NULL;
    int *n = &s_ink.end[1];
    if (!s_letters.ok) return;
    s_letters.ok = false;
    if (fill || !font || g->format != LV_FONT_GLYPH_FORMAT_A4 || font->get_glyph_bitmap != lv_font_get_bitmap_fmt_txt || g->g->stride || *n == GLYPHS) return;
    if (((const lv_font_fmt_txt_dsc_t *)font->dsc)->bitmap_format != LV_FONT_FMT_TXT_PLAIN) return;
    const lv_area_t *at = g->letter_coords;
    const int w = lv_area_get_width(at), h = (at->y2 < box->y2 ? at->y2 : box->y2) - at->y1 + 1;
    if (at->x1 < box->x1 || at->x2 > box->x2 || at->y1 < box->y1 || w > UINT8_MAX || h > UINT8_MAX) return;
    s_letters.ok = true;
    if (w <= 0 || h <= 0) return;
    g->g->req_raw_bitmap = 1;
    const uint8_t *a = font->get_glyph_bitmap(g->g, NULL);
    g->g->req_raw_bitmap = 0;
    s_letters.ok = a != NULL;
    if (a) s_ink.g[(*n)++] = (bp_glyph_t){a, (int16_t)(at->x1 - s_letters.face.x1), (int16_t)(at->y1 - s_letters.face.y1), (uint8_t)w, (uint8_t)h};
}

static letters_t ink_make(void)
{
    lv_obj_get_coords(F.face, &s_letters.face);
    s_ink.end[1] = 0;
    for (int i = 0; i < 2; i++) {
        lv_draw_label_dsc_t d;
        lv_obj_get_coords(F.line[i], &s_letters.box);
        s_letters.ok = true;
        if (lv_label_get_text(F.line[i])[0]) {
            lv_draw_label_dsc_init(&d);
            d.text = lv_label_get_text(F.line[i]);
            /* LVGL leaves the descriptor of a label at LV_OPA_MIN or less unfilled, its font too. */
            lv_obj_set_style_text_opa(F.line[i], LV_OPA_COVER, 0);
            lv_obj_init_draw_label_dsc(F.line[i], LV_PART_MAIN, &d);
            lv_obj_set_style_text_opa(F.line[i], (lv_opa_t)F.opa, 0);
            lv_draw_task_t t = {.draw_dsc = &d, .clip_area = s_letters.box};
            lv_draw_label_iterate_characters(&t, &d, &s_letters.box, ink_keep);
        }
        if (!s_letters.ok) return LETTERS_FAILED;
        if (!i) s_ink.end[0] = s_ink.end[1];
    }
    return LETTERS_READY;
}

static void ink_boxes(paint_t *p, comet_rect_t *r, int *n)
{
    for (int line = 0, i = 0; line < 2; line++) {
        if (F.lettered != LETTERS_READY) {
            const int k = *n, over = lv_font_get_line_height(lv_obj_get_style_text_font(F.line[line], 0)) / 4;
            line_box(p, line, r, n);
            if (*n > k) r[k] = (comet_rect_t){(int16_t)(r[k].x - over), (int16_t)(r[k].y - over), (int16_t)(r[k].w + 2 * over), (int16_t)(r[k].h + 2 * over), false};
            continue;
        }
        int x1 = FACE_PX, y1 = FACE_PX, x2 = 0, y2 = 0;
        for (; i < s_ink.end[line]; i++) {
            const bp_glyph_t *g = &s_ink.g[i];
            x1 = LV_MIN(x1, g->x), y1 = LV_MIN(y1, g->y), x2 = LV_MAX(x2, g->x + g->w), y2 = LV_MAX(y2, g->y + g->h);
        }
        if (x1 < x2) r[(*n)++] = (comet_rect_t){(int16_t)x1, (int16_t)y1, (int16_t)(x2 - x1), (int16_t)(y2 - y1), false};
    }
}

static int sol_paint(paint_t *p, const bot_sol_dirty_t *d, const bot_msg_t *m, bot_mood_t face, int opa, int64_t *px)
{
    lv_display_t *disp = lv_obj_get_display(F.face);
    comet_rect_t r[4];
    int n = 0;
    const bool wrote = opa != F.opa || (opa && m->kind != BOT_MSG_NONE && memcmp(m, &F.msg, sizeof *m));
    if (wrote && F.opa) ink_boxes(p, r, &n);
    lv_display_enable_invalidation(disp, false);
    text_show(m, face, opa);
    lv_obj_update_layout(F.root);
    if (opa && F.lettered == LETTERS_NONE) F.lettered = ink_make();
    lv_display_enable_invalidation(disp, true);
    if (wrote && opa) ink_boxes(p, r, &n);
    if (opa && F.lettered != LETTERS_READY) {
        for (int i = 0; i < d->n; i++) redraw(d->box[i].x, d->box[i].y, d->box[i].w, d->box[i].h, px);
        for (int i = 0; i < n; i++) redraw(r[i].x, r[i].y, r[i].w, r[i].h, px);
        for (int i = 0; i < 2 && wrote; i++) lv_obj_invalidate(F.line[i]);
        return d->n + n;
    }
    p->d.n = 0;
    for (int i = 0; i < d->n; i++) gather(&p->d, (comet_rect_t){(int16_t)d->box[i].x, (int16_t)d->box[i].y, (int16_t)d->box[i].w, (int16_t)d->box[i].h, false}, 0);
    for (int i = 0; i < n; i++) gather(&p->d, r[i], 0);
    trim(&p->d, p->rows.y1 - p->at.y1, p->rows.y2 + 1 - p->at.y1);
    job_open(p);
    s_job.opa = (uint8_t)opa;
    for (int i = 0; i < 2; i++) s_job.ink[i] = lv_color_to_u16(lv_obj_get_style_text_color(F.line[i], 0));
    paint(p, px);
    job_hand();
    return d->n + n;
}

static __attribute__((noinline)) int sol_step(const bot_face_in_t *in, const bot_msg_t *m, int *opa, int64_t *px)
{
    const bot_pose_t *p = in->pose;
    bot_sol_input_t s = {
        .t = in->t,
        .mood = p->face,
        .pose = m->kind == BOT_MSG_NONE ? BOT_SOL_FACE : m->kind == BOT_MSG_ALERT ? BOT_SOL_ALERT : BOT_SOL_STATUS,
        .gaze_x = (float)p->gaze_x,
        .gaze_y = (float)-p->gaze_y,
        .lid_l = (float)p->lid_l,
        .lid_r = (float)p->lid_r,
        .arrival = (float)in->lid,
        .push = bot_sol_push(in->t - F.push_at),
        .turn = (float)in->turn,
        .areas = in->revealing ? 1 : 0,
        .hold_aura = in->t < seen_at(in, BOT_SOL_AURA_IN),
    };
    paint_t direct;
    const bool paints = paint_start(&direct, in->music);
    const bot_sol_dirty_t d = bot_sol_step(sol(), &s);
    *opa = (int)lroundf(bot_sol_label_alpha(sol()) * (float)*opa);
    if (paints) return sol_paint(&direct, &d, m, p->face, *opa, px);
    for (int i = 0; i < d.n; i++) redraw(d.box[i].x, d.box[i].y, d.box[i].w, d.box[i].h, px);
    return d.n;
}

static __attribute__((noinline)) int comet_step(const bot_face_in_t *in, const bot_msg_t *m, int64_t *px)
{
    static const comet_eyes_t EYES[] = {[BOT_EYES_DASH] = COMET_EYES_OPEN, [BOT_EYES_ROUND] = COMET_EYES_OPEN,
                                        [BOT_EYES_HAPPY] = COMET_EYES_HAPPY, [BOT_EYES_ANGRY] = COMET_EYES_ANGRY};
    const bot_pose_t *p = in->pose;
    paint_t direct;
    bool paints = paint_start(&direct, in->music);
    comet_pose_t c = {
        .mood = p->face,
        .text = F.text,
        .alert = F.text && m->kind == BOT_MSG_ALERT,
        .gaze_on = in->gaze || in->lid > 0 || p->face != BOT_WORKING,
        .gaze_x = (float)p->gaze_x,
        .gaze_y = (float)-p->gaze_y,
        .arriving = in->lid > 0,
        .eyes = in->act_eyes >= 0 && in->act_eyes <= BOT_EYES_ANGRY ? EYES[in->act_eyes] : COMET_EYES_AUTO,
        .shut_l = (float)p->lid_l,
        .shut_r = (float)p->lid_r,
        .lids = (float)fmax(in->lid, F.shut),
        .push = comet_push(in->t - F.push_at),
        .orbit_from = seen_at(in, COMET_ORBIT_IN),
        .fine = paints,
    };
    comet_dirty_t *d = &direct.d;
    comet_update(comet(), &c, in->t, d);
    int n = d->n;
    if (paints) {
        const bool busy = F.text != (F.opa > 0) || (m->kind != BOT_MSG_NONE && memcmp(m, &F.msg, sizeof *m));
        if (F.opa && !F.text) lines_wipe(&direct);
        letters_show(&direct, m, p->face, px);
        trim(d, direct.rows.y1 - direct.at.y1, direct.rows.y2 + 1 - direct.at.y1);
        bool rests = in->t < c.orbit_from;
        for (int i = 0; i < d->n && rests; i++) d->r[i].orbit = false;
        job_open(&direct);
        letters_place(&direct);
        if (rests) hidden_wait(&direct, busy);
        paint(&direct, px);
        if (F.hidden.n && (!rests || hidden_shows(&direct))) {
            direct.d = F.hidden;
            F.hidden.n = 0;
            paint(&direct, px);
        }
        job_hand();
    } else {
        for (int i = 0; i < n; i++) redraw(d->r[i].x, d->r[i].y, d->r[i].w, d->r[i].h, px);
        hidden_redraw(px);
    }
    return n;
}

bool bot_face_frame(const bot_face_in_t *in)
{
    if (!F.state) return false;
    int64_t t0 = timing_now(), px = 0;
    double dt = F.fresh ? 0 : fmin(fmax(in->t - F.last_t, 0), 0.1);
    int line_opa;
    bool attention;
    const char *line = moment_view_line(&line_opa, &attention);
    static EXT_RAM_BSS_ATTR bot_msg_t m;
    bot_msg_pick(&(bot_msg_in_t){.face = in->pose->face, .offline = in->offline, .age = in->age, .host = in->host, .show_host = in->show_host,
                                 .moment = line, .attention = attention, .music = in->music}, &m);
    const bot_msg_t *said = m.kind == BOT_MSG_NONE ? &F.msg : &m;
    int n, opa = said->kind == BOT_MSG_STATUS ? 255 : m.kind == BOT_MSG_NONE ? 0 : line_opa;
    if (F.style == BOT_STYLE_SOL) {
        n = sol_step(in, &m, &opa, &px);
    } else {
        handoff(in, m.kind != BOT_MSG_NONE, F.fresh || in->t - F.last_t > BACK_S, dt);
        n = comet_step(in, &m, &px);
        if (!F.text) opa = 0;
    }
    bool wrote = text_show(&m, in->pose->face, opa);
    if (in->revealing) letters_ahead(in, &m);
    F.fresh = false;
    F.last_t = in->t;
    timing_add(SPAN_FACE_STEP, timing_now() - t0);
    timing_add(SPAN_FACE_PX, px);
    return n > 0 || wrote;
}
