#pragma once

#include "join_label.h"
#include "lvgl.h"

#define JOIN_VIEW_W 240
#define JOIN_VIEW_Y (-40)

/* LVGL task only; call join_view_create before the others (docs/features.md, bot face orbit). */
void join_view_create(void);
/* Shows l (hidden for JOIN_NONE); detail as in join_label_text: the SSID or the pairing code. */
void join_view_show(join_label_t l, const char *detail);
/* A dark plate under both lines, for a bright face behind them. Redraws only on a change, so every frame may call it. */
void join_view_plate(bool on);
/* The bot orbit's offset in px, applied to both lines. */
void join_view_shift(int dx, int dy);
