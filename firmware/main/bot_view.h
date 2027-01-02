#pragma once

#include "bot_behavior.h"
#include "ember_host.h"
#include "iris.h"
#include "lvgl.h"

#define BOT_VIEW_EYE_SCALE 1.15
#define BOT_VIEW_OFFLINE_DY 140
#define BOT_VIEW_LABEL_W 340
#define BOT_VIEW_LABEL_H 116
#define BOT_VIEW_LABEL_Y 312

/* parent: the bot page root, full screen at 0,0; its translate moves the whole view (docs/features.md, bot face orbit). */
void bot_view_create(lv_obj_t *parent);
/* LVGL task only; t: the frame's time, bot_pose's clock. */
void bot_view_update(const bot_pose_t *p, double t);
/* Retry on false. Covered eyes can finish early, visible eyes always finish in this call. */
bool bot_view_update_rows(const bot_pose_t *p, double t, int y1, int y2);
double bot_view_radius_px(void);
/* LVGL task only; text "" hides the label. */
void bot_view_set_host(const ember_host_info_t *host);
/* LVGL task only. */
void bot_view_set_options(bool source_label, bool working_ring);
/* LVGL task only: the usage limit hint, a short red arc on the round outline's rim; it hides while the outline is not
   the round base (squash variants, the error triangle). */
void bot_view_set_hint(bool on);
/* LVGL task only: the round base outline fades toward rgb at opa 0..255 (a print moment, docs/features.md); it shows
   only while the outline is the round base, like the usage hint. 0 clears it. The first nonzero opa allocates and
   rasterizes the ring mask (PSRAM, kept). */
void bot_view_set_tint(uint32_t rgb, int opa);
/* LVGL task only: the link glyph under the face. */
void bot_view_set_offline(bool on);
/* LVGL task only: how old Ember's last answer is, under the link glyph. Shown only while the glyph is; "" or NULL hides it. */
void bot_view_set_age(const char *age);
/* t in seconds; LVGL task only. Returns true when it invalidated a step. */
bool bot_view_tick(double t, bool wiping);
bool bot_view_take_glint_draw(void);
int bot_view_glint_delay_ms(double t);
/* LVGL task only: a demo's chase shows the glint in any mood with the round outline, working ring setting or not. */
void bot_view_glint_force(bool on);
/* Screen degrees, 0 = 3 o'clock, clockwise. */
bool bot_view_glint_deg(double t, float *deg);
/* Opacity 0..1, offset in px; LVGL task only. */
void bot_view_label_fx(float opa, int shift_x, int shift_y);
/* Draws the eyes of a pose expected next on the other core; an update with exactly those eyes then takes them. */
void bot_view_prepare(const bot_pose_t *p);
/* begin, end: around each run of rows calls, neither across a refresh of LVGL, which drops its circle masks at the end of one. rows: paints what changed in rows from to end - 1 of frame, no row twice, on both cores at a time. last: no rows follow; some may be missing when the frame is no longer needed. step: how many rows a call gets, from a multiple of it, at least 8. */
typedef struct {
    int step;
    void (*begin)(void);
    void (*rows)(int from, int end);
    void (*end)(bool last);
} bot_view_rows_ops_t;
/* Takes the painting over: every row must be in frame before it is read or anything else draws there, and all before the next bot_view call of the next frame. False: it cannot. */
typedef bool (*bot_view_later_t)(const bot_view_rows_ops_t *ops);
/* While frame (472 x 466 RGB565, the page as LVGL draws it) is set, bot_view_tick paints what changed straight into it, or has later do it, each area reported to painted, not to LVGL; nothing outside the bot page may lie over it. Beyond radius px from the centre nothing shows yet: the glint waits. NULL ends it. */
typedef void (*bot_view_painted_t)(const lv_area_t *a);
void bot_view_direct(uint16_t *frame, int radius, bot_view_painted_t painted, bot_view_later_t later);
/* begin: right before the areas go out; false: the page can no longer be painted, and nothing goes out. paint: rows of r, packed, to out, on both cores. end: always, last. */
typedef struct {
    bool (*begin)(void);
    void (*paint)(uint16_t *out, const iris_rect_t *r);
    void (*end)(bool sent);
} bot_view_sweep_ops_t;
/* Sends the areas, top to bottom, after this frame's refresh. False: it cannot. */
typedef bool (*bot_view_sweep_t)(const iris_rect_t *r, int n, const bot_view_sweep_ops_t *ops);
/* Without a frame a new outline, and everything that changes while the badge moves, goes out through sweep, only where it changed; NULL: LVGL redraws it. Set it only when nothing but the page dots (their area, or an empty one) may lie over the bot page. */
void bot_view_sweep(bot_view_sweep_t sweep, const lv_area_t *dots);
/* Before bot_view_update each frame; both false restores a wiped label. LVGL task only. */
void bot_view_chase(bool merge, bool wipe);
/* LVGL task only: the tool icon of the host label steps aside (off) or returns. a: its screen box, even-aligned; false
   (a empty) when the label shows no icon. Redraws nothing: bot_view_icon_redraw(a) does. */
bool bot_view_icon_off(bool off, lv_area_t *a);
void bot_view_icon_redraw(const lv_area_t *a);
/* LVGL task only, every frame on any page before bot_pose: bot_rim_ready's input; shown: the bot page shows (off it, bases only). */
bool bot_view_rim_feed(bot_mood_t m, bool asleep, bool shown);
/* LVGL task only, every frame on any page right after bot_pose: the outline follows the pose's face (swaps while hidden too). */
void bot_view_rim_pose(const bot_pose_t *p, double t);
/* LVGL task only: true drops the background outline job until false, which redoes it. */
void bot_view_rim_hold(bool hold);
