#pragma once

#include <stdbool.h>

#include "lvgl.h"

/* The iris reveal's half in LVGL's refresh: keeps the old page, limits each refresh to what the reveal changed and mixes
   the rendered stripes before they go to the panel (docs/features.md, Soft iris). LVGL task only. */

/* Once, before any other handler of the refresh events. Without memory for the old page every capture fails. */
void iris_fx_init(lv_display_t *disp);
/* Keeps what the panel shows, a running reveal's mix included. Before the page switch. False: no old page to reveal from. */
bool iris_fx_capture(void);
/* The refresh running now fills the kept page and sends nothing. */
bool iris_fx_capturing(void);
/* A reveal from the captured page, at radius 0. */
void iris_fx_start(void);
void iris_fx_set(int radius);
/* Ends a running reveal and redraws the screen whole. */
void iris_fx_cancel(void);
