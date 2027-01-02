#include "wx_stage.h"

#include <string.h>

#include "bot_paint.h"
#include "display/lv_display_private.h"
#include "draw/sw/lv_draw_sw_mask_private.h"
#include "esp_attr.h"
#include "font/fmt_txt/lv_font_fmt_txt.h"
#include "iris_fx.h"
#include "misc/lv_text_private.h"
#include "page_fx.h"
#include "wx_layers.h"

#define NODES 112
#define SEEN_OPA 2
#define FULL_OPA 253
#define DOT 8

enum { BOX, IMAGE, LABEL };

enum {
    LAG_SHOW = 1, LAG_BUFFER = 2, LAG_POS = 4, LAG_SIZE = 8, LAG_OPA = 16, LAG_COLOR = 32, LAG_TEXT = 64, LAG_MARKUP = 128,
    LAG_ALIGN = 256, LAG_REDRAW = 512, LAG_SHIFT = 1024,
};

typedef struct {
    int16_t x1, y1, x2, y2;
} area_t;

typedef struct {
    lv_obj_t *o;
    void *buf;
    const char *text;
    const lv_font_t *font;
    uint32_t rgb;
    int up, x, y, w, h;
    area_t ink, glass;
    uint16_t lag;
    uint8_t kind, cf, align, opa, space;
    bool on, markup, changed;
} node_t;

typedef struct {
    int x, y, opa;
    area_t clip;
    bool on, changed;
} place_t;

static EXT_RAM_BSS_ATTR node_t s_node[NODES];
static EXT_RAM_BSS_ATTR place_t s_place[NODES];
static EXT_RAM_BSS_ATTR wx_layer_t s_layer[WX_LAYERS];
static EXT_RAM_BSS_ATTR bp_boxes_t s_wait;
static EXT_RAM_BSS_ATTR uint8_t s_dot[DOT * DOT];
static EXT_RAM_BSS_ATTR int s_n, s_layers, s_dx, s_dy;
static const void *s_none;
static bool s_direct, s_lags, s_changed;

static const area_t NOWHERE = {0, 0, -1, -1};

static bool empty(const area_t *a) { return a->x1 > a->x2 || a->y1 > a->y2; }

static area_t meet(area_t a, area_t b)
{
    return (area_t){LV_MAX(a.x1, b.x1), LV_MAX(a.y1, b.y1), LV_MIN(a.x2, b.x2), LV_MIN(a.y2, b.y2)};
}

static area_t at(int x, int y, int w, int h) { return (area_t){(int16_t)x, (int16_t)y, (int16_t)(x + w - 1), (int16_t)(y + h - 1)}; }

static uint16_t rgb565(uint32_t rgb) { return lv_color_to_u16(lv_color_hex(rgb)); }

static node_t *node(const lv_obj_t *o) { return lv_obj_get_user_data((lv_obj_t *)o); }

static node_t *change(lv_obj_t *o, uint16_t lag)
{
    node_t *n = node(o);
    n->lag |= lag;
    n->changed = true;
    s_changed = s_lags = true;
    return n;
}

typedef struct {
    int x, y, w, h;
    const uint8_t *bits;
    uint32_t rgb;
} glyph_t;

typedef void (*glyph_fn_t)(const glyph_t *g, void *ctx);

static uint32_t hex(const char *s)
{
    uint32_t v = 0;
    for (int i = 0; i < 6; i++) v = v << 4 | (uint32_t)(s[i] <= '9' ? s[i] - '0' : (s[i] | 32) - 'a' + 10);
    return v;
}

static bool typeset(const node_t *n, glyph_fn_t fn, void *ctx)
{
    uint32_t at = 0, rgb = n->rgb;
    bool colored = false;
    for (int x = 0; n->text[at];) {
        if (n->markup && n->text[at] == '#') {
            colored = !colored;
            rgb = colored ? hex(n->text + at + 1) : n->rgb;
            at += colored ? 8 : 1;
            continue;
        }
        uint32_t letter, next;
        lv_text_encoded_letter_next_2(n->text, &letter, &next, &at);
        lv_font_glyph_dsc_t g;
        if (letter == '\n' || !lv_font_get_glyph_dsc(n->font, &g, letter, next)) return false;
        const lv_font_fmt_txt_dsc_t *f = g.resolved_font->dsc;
        if (g.format != LV_FONT_GLYPH_FORMAT_A4 || f->bitmap_format != LV_FONT_FMT_TXT_PLAIN || g.stride) return false;
        if (g.box_w && g.box_h)
            fn(&(glyph_t){x + g.ofs_x, n->font->line_height - n->font->base_line - g.box_h - g.ofs_y, g.box_w, g.box_h,
                          f->glyph_bitmap + f->glyph_dsc[g.gid.index].bitmap_index, rgb}, ctx);
        if (g.adv_w) x += g.adv_w + (int8_t)n->space;
    }
    return true;
}

static void add_ink(const glyph_t *g, void *ctx)
{
    area_t *ink = ctx, a = at(g->x, g->y, g->w, g->h);
    *ink = empty(ink) ? a : (area_t){LV_MIN(ink->x1, a.x1), LV_MIN(ink->y1, a.y1), LV_MAX(ink->x2, a.x2), LV_MAX(ink->y2, a.y2)};
}

static void measure(node_t *n)
{
    lv_point_t size = {0};
    lv_text_get_size(&size, n->text, n->font, (int8_t)n->space, 0, LV_COORD_MAX, n->markup ? LV_TEXT_FLAG_RECOLOR : LV_TEXT_FLAG_NONE);
    n->w = size.x;
    n->h = size.y;
    n->ink = NOWHERE;
    typeset(n, add_ink, &n->ink);
}

static void placed(const node_t *n, int *x, int *y)
{
    const node_t *up = n->up < 0 ? n : &s_node[n->up];
    *x = n->x + (n->up < 0 ? s_dx : n->align == LV_ALIGN_TOP_MID ? up->w / 2 - n->w / 2 : n->align == LV_ALIGN_TOP_RIGHT ? up->w - n->w : 0);
    *y = n->y + (n->up < 0 ? s_dy : 0);
}

static void place_all(void)
{
    for (int i = 0; i < s_n; i++) {
        const node_t *n = &s_node[i];
        const place_t *up = n->up < 0 ? NULL : &s_place[n->up];
        place_t *p = &s_place[i];
        p->on = n->on && (!up || up->on);
        p->changed = n->changed || (up && up->changed);
        if (!p->on) continue;
        placed(n, &p->x, &p->y);
        p->opa = n->opa;
        area_t own = at(p->x, p->y, n->w, n->h);
        if (up) {
            p->x += up->x;
            p->y += up->y;
            if (up->opa < FULL_OPA) p->opa = p->opa * (255 * up->opa >> 8) >> 8;
            own = n->kind != LABEL ? at(p->x, p->y, n->w, n->h)
                                   : (area_t){(int16_t)(p->x + n->ink.x1), (int16_t)(p->y + n->ink.y1), (int16_t)(p->x + n->ink.x2), (int16_t)(p->y + n->ink.y2)};
        }
        p->clip = meet(own, up ? up->clip : (area_t){0, 0, IRIS_W - 1, IRIS_H - 1});
        if (p->opa <= SEEN_OPA || n->buf == s_none) p->clip = n->kind == BOX && p->opa > SEEN_OPA ? p->clip : NOWHERE;
    }
}

static void add_wait(const area_t *a)
{
    if (!empty(a)) bp_box(&s_wait, (iris_rect_t){a->x1, a->y1, a->x2, a->y2});
}

static void collect(void)
{
    if (!s_changed) return;
    s_changed = false;
    place_all();
    for (int i = 0; i < s_n; i++) {
        node_t *n = &s_node[i];
        const place_t *p = &s_place[i];
        if (!p->changed) continue;
        n->changed = false;
        if (n->kind == BOX) continue;
        area_t now = p->on ? p->clip : NOWHERE;
        add_wait(&n->glass);
        add_wait(&now);
        n->glass = now;
    }
}

static void apply_lag(node_t *n)
{
    uint16_t lag = n->lag;
    n->lag = 0;
    if (lag & LAG_SHIFT) {
        lv_obj_set_style_translate_x(n->o, s_dx, 0);
        lv_obj_set_style_translate_y(n->o, s_dy, 0);
    }
    if (lag & LAG_BUFFER) lv_canvas_set_buffer(n->o, n->buf, n->w, n->h, n->cf);
    if (lag & LAG_SIZE) lv_obj_set_size(n->o, n->w, n->h);
    if (lag & LAG_MARKUP) lv_label_set_recolor(n->o, n->markup);
    if (lag & LAG_TEXT) lv_label_set_text_static(n->o, n->text);
    if (lag & LAG_ALIGN) lv_obj_align(n->o, n->align, n->x, n->y);
    else if (lag & LAG_POS) lv_obj_set_pos(n->o, n->x, n->y);
    if (lag & LAG_OPA && n->kind == BOX) lv_obj_set_style_opa(n->o, n->opa, 0);
    if (lag & LAG_OPA && n->kind == IMAGE) lv_obj_set_style_image_opa(n->o, n->opa, 0);
    if (lag & LAG_OPA && n->kind == LABEL) lv_obj_set_style_text_opa(n->o, n->opa, 0);
    if (lag & LAG_COLOR && n->kind == IMAGE) lv_obj_set_style_image_recolor(n->o, lv_color_hex(n->rgb), 0);
    if (lag & LAG_COLOR && n->kind == LABEL) lv_obj_set_style_text_color(n->o, lv_color_hex(n->rgb), 0);
    if (lag & LAG_SHOW && n->on) lv_obj_remove_flag(n->o, LV_OBJ_FLAG_HIDDEN);
    if (lag & LAG_SHOW && !n->on) lv_obj_add_flag(n->o, LV_OBJ_FLAG_HIDDEN);
    if (lag & LAG_REDRAW) lv_obj_invalidate(n->o);
}

static void apply_all(void)
{
    if (!s_lags) return;
    s_lags = false;
    for (int i = 0; i < s_n; i++)
        if (s_node[i].lag) apply_lag(&s_node[i]);
}

void ws_sync(void)
{
    if (!s_lags) return;
    lv_display_t *disp = lv_obj_get_display(s_node[0].o);
    lv_obj_update_layout(s_node[0].o);
    lv_display_enable_invalidation(disp, false);
    apply_all();
    lv_obj_update_layout(s_node[0].o);
    lv_display_enable_invalidation(disp, true);
}

static void redraw_wait(void)
{
    for (int i = 0; i < s_wait.n; i++) {
        const iris_rect_t *r = &s_wait.r[i];
        lv_obj_invalidate_area(lv_obj_get_screen(s_node[0].o), &(lv_area_t){r->x1, r->y1, r->x2, r->y2});
    }
    s_wait.n = 0;
}

typedef struct {
    const node_t *n;
    const place_t *p;
    bool ok;
} set_t;

static void add_layer(set_t *s, const wx_layer_t *l)
{
    if (l->x1 > l->x2 || l->y1 > l->y2) return;
    if (s_layers == WX_LAYERS) s->ok = false;
    else s_layer[s_layers++] = *l;
}

static void add_glyph(const glyph_t *g, void *ctx)
{
    set_t *s = ctx;
    area_t a = at(s->p->x + g->x, s->p->y + g->y, g->w, g->h), c = meet(a, s->p->clip);
    add_layer(s, &(wx_layer_t){c.x1, c.y1, c.x2, c.y2, a.x1, a.y1, (int16_t)g->w, WX_LAYER_GLYPH, (uint8_t)s->p->opa, rgb565(g->rgb), NULL, g->bits});
}

static bool waits(const area_t *a)
{
    for (int i = 0; i < s_wait.n; i++)
        if (s_wait.r[i].x1 <= a->x2 && s_wait.r[i].x2 >= a->x1 && s_wait.r[i].y1 <= a->y2 && s_wait.r[i].y2 >= a->y1) return true;
    return false;
}

static void add_node(set_t *s)
{
    const node_t *n = s->n;
    const area_t c = s->p->clip;
    if (n->kind == LABEL) {
        s->ok &= typeset(n, add_glyph, s);
        return;
    }
    wx_layer_t l = {c.x1, c.y1, c.x2, c.y2, (int16_t)s->p->x, (int16_t)s->p->y, (int16_t)n->w, WX_LAYER_COPY, (uint8_t)s->p->opa, rgb565(n->rgb), n->buf, n->buf};
    if (n->cf == LV_COLOR_FORMAT_RGB565A8) {
        l.kind = WX_LAYER_IMAGE;
        l.a += n->w * n->h * 2;
    } else if (n->cf == LV_COLOR_FORMAT_A8) {
        l.kind = WX_LAYER_MASK;
    }
    add_layer(s, &l);
}

static void dot_alpha(void)
{
    const lv_area_t a = {0, 0, DOT - 1, DOT - 1};
    lv_draw_sw_mask_radius_param_t m;
    lv_draw_sw_mask_radius_init(&m, &a, LV_RADIUS_CIRCLE, false);
    void *list[] = {&m, NULL};
    memset(s_dot, 255, sizeof s_dot);
    for (int y = 0; y < DOT; y++) {
        uint8_t *row = s_dot + y * DOT;
        if (lv_draw_sw_mask_apply(list, row, 0, y < DOT / 2 ? y : DOT - 1 - y, DOT) == LV_DRAW_SW_MASK_RES_TRANSP) memset(row, 0, DOT);
    }
    lv_draw_sw_mask_free_param(&m);
}

static void add_dots(set_t *s, bool whole)
{
    int x, y, pitch, n = page_fx_dots(&x, &y, &pitch);
    for (int i = 0; i < n; i++, y += pitch) {
        const area_t a = at(x, y, DOT, DOT);
        if (whole || waits(&a)) add_layer(s, &(wx_layer_t){a.x1, a.y1, a.x2, a.y2, a.x1, a.y1, DOT, WX_LAYER_MASK, 255, rgb565(page_fx_dot_rgb(i)), NULL, s_dot});
    }
}

static bool layers_begin(bool whole)
{
    lv_area_t dots;
    s_layers = 0;
    if (!page_fx_clear(&dots)) return false;
    place_all();
    set_t s = {.ok = true};
    for (int i = 0; i < s_n; i++) {
        s.n = &s_node[i];
        s.p = &s_place[i];
        if (s.n->kind != BOX && s.p->on && !empty(&s.p->clip) && (whole || waits(&s.p->clip))) add_node(&s);
    }
    add_dots(&s, whole);
    return s.ok;
}

static bool sweep_begin(void) { return layers_begin(false) && s_wait.n; }

static bool page_begin(void) { return layers_begin(true); }

static void sweep_paint(uint16_t *out, const iris_rect_t *r) { wx_layers_paint(s_layer, s_layers, out, r->x1, r->y1, r->x2, r->y2); }

static void sweep_end(bool sent)
{
    if (sent) s_wait.n = 0;
    else redraw_wait();
}

static void page_end(bool painted) { (void)painted; }

void ws_page(bool on)
{
    static const bot_view_sweep_ops_t OPS = {page_begin, sweep_paint, page_end};
    iris_fx_page(on ? &OPS : NULL);
}

/* The 2 x 2 px corner is iris_fx_sweep starting a refresh, not a redraw of the page. */
static void refresh_cb(lv_event_t *e)
{
    lv_display_t *disp = lv_event_get_current_target(e);
    if (!s_lags) return;
    lv_obj_update_layout(s_node[0].o);
    for (uint32_t i = 0; i < disp->inv_p; i++) {
        if (disp->inv_areas[i].x2 <= 1 && disp->inv_areas[i].y2 <= 1) continue;
        ws_sync();
        return;
    }
}

static void add_nodes(lv_obj_t *o, int up)
{
    if (s_n == NODES) return;
    int me = s_n++;
    node_t *n = &s_node[me];
    *n = (node_t){.o = o, .up = up, .on = !lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN), .opa = 255, .glass = NOWHERE, .align = LV_ALIGN_TOP_LEFT,
                  .x = lv_obj_get_style_x(o, 0), .y = lv_obj_get_style_y(o, 0), .w = lv_obj_get_width(o), .h = lv_obj_get_height(o)};
    if (lv_obj_check_type(o, &lv_canvas_class)) {
        const lv_draw_buf_t *b = lv_canvas_get_draw_buf(o);
        n->kind = IMAGE;
        n->buf = b->data;
        n->cf = b->header.cf;
        n->rgb = lv_color_to_u32(lv_obj_get_style_image_recolor(o, 0)) & 0xFFFFFF;
    } else if (lv_obj_check_type(o, &lv_label_class)) {
        n->kind = LABEL;
        n->font = lv_obj_get_style_text_font(o, 0);
        n->space = (uint8_t)lv_obj_get_style_text_letter_space(o, 0);
        n->align = lv_obj_get_style_align(o, 0);
        n->opa = lv_obj_get_style_text_opa(o, 0);
        n->rgb = lv_color_to_u32(lv_obj_get_style_text_color(o, 0)) & 0xFFFFFF;
        n->text = lv_label_get_text(o);
        measure(n);
    }
    lv_obj_set_user_data(o, n);
    for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++) add_nodes(lv_obj_get_child(o, (int32_t)i), me);
}

void ws_init(lv_obj_t *root, const void *none)
{
    s_none = none;
    s_n = 0;
    lv_obj_update_layout(root);
    add_nodes(root, -1);
    LV_ASSERT_MSG(s_n < NODES, "more weather objects than nodes");
    dot_alpha();
    lv_display_add_event_cb(lv_obj_get_display(root), refresh_cb, LV_EVENT_REFR_START, NULL);
}

void ws_begin(bool direct)
{
    s_direct = direct;
    if (direct) return;
    ws_sync();
    redraw_wait();
}

bool ws_end(void)
{
    static const bot_view_sweep_ops_t OPS = {sweep_begin, sweep_paint, sweep_end};
    bool changed = s_changed || s_wait.n;
    collect();
    if (s_direct && (!s_wait.n || iris_fx_sweep(s_wait.r, s_wait.n, &OPS))) return changed;
    if (s_direct) redraw_wait();
    s_wait.n = 0;
    apply_all();
    return changed;
}

void ws_show(lv_obj_t *o, bool on)
{
    if (node(o)->on != on) change(o, LAG_SHOW)->on = on;
}

bool ws_shown(const lv_obj_t *o) { return node(o)->on; }

void ws_buffer(lv_obj_t *canvas, void *buf, int w, int h, lv_color_format_t cf)
{
    node_t *n = change(canvas, LAG_BUFFER);
    n->buf = buf;
    n->w = w;
    n->h = h;
    n->cf = cf;
}

void ws_pos(lv_obj_t *o, int x, int y)
{
    if (node(o)->x == x && node(o)->y == y) return;
    node_t *n = change(o, LAG_POS);
    n->x = x;
    n->y = y;
}

void ws_x(lv_obj_t *o, int x) { ws_pos(o, x, node(o)->y); }

void ws_y(lv_obj_t *o, int y) { ws_pos(o, node(o)->x, y); }

void ws_size(lv_obj_t *box, int w, int h)
{
    if (node(box)->w == w && node(box)->h == h) return;
    node_t *n = change(box, LAG_SIZE);
    n->w = w;
    n->h = h;
}

void ws_opa(lv_obj_t *o, int opa)
{
    if (node(o)->opa != opa) change(o, LAG_OPA)->opa = (uint8_t)opa;
}

void ws_color(lv_obj_t *o, uint32_t rgb)
{
    if (node(o)->rgb != rgb) change(o, LAG_COLOR)->rgb = rgb;
}

void ws_text(lv_obj_t *label, const char *txt)
{
    node_t *n = change(label, LAG_TEXT);
    n->text = txt;
    measure(n);
}

void ws_markup(lv_obj_t *label, bool on)
{
    if (node(label)->markup == on) return;
    node_t *n = change(label, LAG_MARKUP);
    n->markup = on;
    measure(n);
}

void ws_align(lv_obj_t *label, lv_align_t align, int x, int y)
{
    node_t *n = node(label);
    if (n->align == align && n->x == x && n->y == y) return;
    change(label, LAG_ALIGN);
    n->align = align;
    n->x = x;
    n->y = y;
}

void ws_beside(lv_obj_t *label, const lv_obj_t *beside, int x, int y)
{
    const node_t *b = node(beside);
    int bx, by;
    placed(b, &bx, &by);
    ws_align(label, LV_ALIGN_TOP_LEFT, bx + b->w + x, by + b->h - node(label)->h + y);
}

void ws_redraw(lv_obj_t *o)
{
    if (node(o)->kind != BOX) {
        change(o, LAG_REDRAW);
        return;
    }
    node(o)->lag |= LAG_REDRAW;
    s_lags = true;
}

void ws_shift(int dx, int dy)
{
    if (dx == s_dx && dy == s_dy) return;
    s_dx = dx;
    s_dy = dy;
    change(s_node[0].o, LAG_SHIFT);
}
