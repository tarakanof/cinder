#pragma once

#include "lvgl.h"
#include "pages.h"

/* The page reveal (the iris, or the strip wipe when the old page could not be kept) and the page dots on the top layer (docs/features.md, main.c split). LVGL task only. */

/* Once in app_main, after the pages. The setup face never creates them. */
void page_fx_create(void);
/* Before a page switch that ends in wipe_start: keeps the page on screen, which the iris reveals the next one over. */
void page_fx_leave(void);
/* After the switch. dir: 1 towards the next page, -1 back (the iris looks the same both ways). */
void wipe_start(int dir, double t);
/* Steps the page; no wipe and no dots when it stays. */
void page_go(pages_nav_t *nav, int steps, double t);
/* Switches to the page at position pos of the list (a jump, not a turn): the wipe goes the shorter way round the list (forward on a tie); no
   wipe and no dots when the user's page is already there. */
void page_jump(pages_nav_t *nav, int pos, double t);
/* Every frame: ends the dots and moves the wipe. */
void page_fx_frame(double t, bool loading);
double page_fx_wipe_start(void);
/* How far the arriving bot's lids are closed at t, 0 outside an iris. */
double page_fx_lid(double t);
bool page_fx_finishing(double t);
/* When the running iris began to open, 0 without one. */
double page_fx_iris_at(void);
/* No reveal draws this frame. */
bool page_fx_resting(void);
/* dt for a page's burn-in drift: 0 during a reveal, because a drift step redraws the whole page. */
double page_fx_drift_dt(double dt);
int page_fx_bot_period_ms(int normal);
int page_fx_resume_budget_ms(double t);
uint32_t page_fx_clip_areas(lv_area_t *areas, uint8_t *joined, uint32_t count, uint32_t capacity);
/* Whether nothing but the page dots lies over the page now. dots: where they show, x2 < x1 without any. */
bool page_fx_clear(lv_area_t *dots);
/* The page dots that show, 8 px circles from (x, y) down; 0: none. */
int page_fx_dots(int *x, int *y, int *pitch);
uint32_t page_fx_dot_rgb(int i);
/* A bot face painted area a straight into the iris's new page: it is sent, and what lies over it is drawn again. */
void page_fx_painted(const lv_area_t *a);
bool page_fx_clip_rows(int32_t *y1, int32_t *y2);
/* The page list changed: rebuilds dots that show. */
void dots_refresh(const pages_nav_t *nav);
/* The OTA face: stops the wipe, drops the dots. */
void page_fx_pause(void);
