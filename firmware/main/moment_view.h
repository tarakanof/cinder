#pragma once

#include <stdbool.h>

#include "lvgl.h"
#include "wx_moment.h"

/* The bot page's weather moments: the sprite box and the text line (docs/features.md, bot weather moments). LVGL task
   only, except the bake task this starts. */
void moment_view_create(lv_obj_t *parent);
/* Starts baking m's sprite; it plays once baked, the full variant not before WXM_PRE_S after t (the eyes' glide back to
   the viewer). False while a moment bakes or plays, or under the OTA hold. */
bool moment_view_start(const wxm_moment_t *m, double t);
/* The playing moment's time in s, from 0 on the call that starts it playing; -1 while none plays. */
double moment_view_poll(double t);
/* Bot page frames: shows the playing moment's frame at t and ends it after its last frame. */
void moment_view_frame(double t);
/* Cut short: the sprite and the text leave from where they are (wxm_abort_frame). */
void moment_view_abort(double t);
/* Hides it at once; a bake in flight is dropped when it lands. */
void moment_view_stop(void);
bool moment_view_busy(void);
/* OTA: stops the moment and starts no bake until released. */
void moment_view_hold(bool hold);
/* Moments off: frees the arena once nothing bakes or plays (the bake task stays, idle). The first start allocates it
   and the task. */
void moment_view_release(void);
/* Another face is on the page: the sprite plays dy px lower and, with own_line, the face shows the text itself
   (moment_view_line). A playing moment follows on its next frame. */
void moment_view_look(int dy, bool own_line);
/* The playing moment's text and opacity 0..255, NULL while none plays; attention: the printer needs a hand. */
const char *moment_view_line(int *opa, bool *attention);
/* For the stats log: moments shown since boot, the last bake's ms, starts that found no arena or task (retried after
   5 s; the trigger offers the moment again), clouds the bakes left blank (wxm_paint's count). */
void moment_view_stats(int *shown, int *bake_ms, int *failed, int *refused);
