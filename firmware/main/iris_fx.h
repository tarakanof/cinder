#pragma once

#include <stdbool.h>

#include "bot_view.h"
#include "lvgl.h"

/* The iris reveal's half in LVGL's refresh: while it runs LVGL draws the new page into memory, and each refresh sends the panel a mix of the two pages where the reveal moved (docs/features.md, Soft iris). LVGL task only. */

/* Once, before any other handler of the refresh events. Without memory for both pages every capture fails. */
void iris_fx_init(lv_display_t *disp);
/* Keeps what the panel shows, a running reveal's mix included. Before the page switch. False: no old page to reveal from. */
bool iris_fx_capture(void);
/* ops paints the whole page on screen, the page dots too, for the next captures; begin false: LVGL draws that one. NULL: LVGL draws them all. */
void iris_fx_page(const bot_view_sweep_ops_t *ops);
/* The refresh running now only fills the kept page. */
bool iris_fx_capturing(void);
/* A reveal from the captured page. Nothing is drawn before the first iris_fx_set. */
void iris_fx_start(void);
/* Every frame, before the outline can move: paints the rows of iris_fx_later that a missed refresh left. */
void iris_fx_catch_up(void);
void iris_fx_set(int radius);
/* The new page as drawn so far, for painting a small change without LVGL; NULL when no reveal draws one. radius: how far it is open. */
uint16_t *iris_fx_frame(int *radius);
/* The rows of the new page drawn so far, false while there are none. The others are still to be drawn whole: painting there is lost. */
bool iris_fx_drawn(lv_area_t *rows);
/* Even-aligned area just painted there. */
void iris_fx_painted(const lv_area_t *a);
/* bot_view_later_t: the rows go into the new page while the panel takes other pixels, those that LVGL draws into right before it does. */
bool iris_fx_later(const bot_view_rows_ops_t *ops);
/* bot_view_sweep_t, while no reveal runs. A later call replaces what still waits. */
bool iris_fx_sweep(const iris_rect_t *r, int n, const bot_view_sweep_ops_t *ops);
/* Ends a running reveal and redraws the screen whole. */
void iris_fx_cancel(void);
/* Whether the refresh running now goes through a reveal; the pixels and transfers sent so far, a sweep's too. */
bool iris_fx_sent(int *px, int *sends);
