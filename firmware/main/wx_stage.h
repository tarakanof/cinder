#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"

/* The weather page's canvases, labels and boxes, changed through ws_* calls, which take the LVGL call's arguments. A frame's changes go either to LVGL, as if it had been called, or, when nothing but the page dots can lie over the page, straight to the panel: then the LVGL objects stay behind until LVGL has to draw the page (docs/features.md, The arrival of the weather page). LVGL task only. */

/* Once, after the last object under root exists; root lies on the active screen. none: the buffer of a canvas that shows nothing. */
void ws_init(lv_obj_t *root, const void *none);

/* on: root's page is the one on screen, and leaving it keeps it for the iris without LVGL. */
void ws_page(bool on);

/* Before a frame's changes. direct: they may go straight to the panel. */
void ws_begin(bool direct);
/* After them. True: something changed on the page. */
bool ws_end(void);
/* Brings the LVGL objects up to what is on screen, without a redraw. Before anything reads or draws them outside a refresh. */
void ws_sync(void);

void ws_show(lv_obj_t *o, bool on);
bool ws_shown(const lv_obj_t *o);
void ws_buffer(lv_obj_t *canvas, void *buf, int w, int h, lv_color_format_t cf);
void ws_pos(lv_obj_t *o, int x, int y);
void ws_x(lv_obj_t *o, int x);
void ws_y(lv_obj_t *o, int y);
void ws_size(lv_obj_t *box, int w, int h);
/* An image's, a text's or a box's opacity; a box's holds for everything in it. */
void ws_opa(lv_obj_t *o, int opa);
void ws_color(lv_obj_t *o, uint32_t rgb);
/* txt stays valid until the next ws_text. */
void ws_text(lv_obj_t *label, const char *txt);
void ws_markup(lv_obj_t *label, bool on);
void ws_align(lv_obj_t *label, lv_align_t align, int x, int y);
/* LV_ALIGN_OUT_RIGHT_BOTTOM of beside. */
void ws_beside(lv_obj_t *label, const lv_obj_t *beside, int x, int y);
/* A canvas with new pixels, or a box LVGL shall redraw in one area. */
void ws_redraw(lv_obj_t *o);
/* Moves root off its place. */
void ws_shift(int dx, int dy);
