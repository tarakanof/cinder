#pragma once

#include "lvgl.h"
#include "pages.h"

/* The page wipe and the page dots on the top layer (docs/features.md, main.c split). LVGL task only. */

/* Once in app_main, after the pages. The setup face never creates them. */
void page_fx_create(void);
/* dir: 1 towards the next page, -1 back. */
void wipe_start(int dir, double t);
/* Steps the page; no wipe and no dots when it stays. */
void page_go(pages_nav_t *nav, int steps, double t);
/* Switches to the page at position pos of the list (a jump, not a turn): the wipe goes the shorter way round the list (forward on a tie); no
   wipe and no dots when the user's page is already there. */
void page_jump(pages_nav_t *nav, int pos, double t);
/* Every frame: ends the dots and moves the wipe. */
void page_fx_frame(double t, bool loading);
double page_fx_wipe_start(void);
bool page_fx_finishing(double t);
int page_fx_bot_period_ms(int normal);
int page_fx_resume_budget_ms(double t);
uint32_t page_fx_clip_areas(lv_area_t *areas, uint8_t *joined, uint32_t count, uint32_t capacity);
bool page_fx_clip_rows(int32_t *y1, int32_t *y2);
/* The page list changed: rebuilds dots that show. */
void dots_refresh(const pages_nav_t *nav);
/* The OTA face: stops the wipe, drops the dots. */
void page_fx_pause(void);
