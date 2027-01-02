#pragma once

#include <stdbool.h>

#include "bot_behavior.h"
#include "bot_style.h"
#include "ember_host.h"
#include "lvgl.h"

/* The bot page's face: Classic (bot_view.c, on its own layer), Sol or Comet (docs/features.md, bot face selection).
   LVGL task only. */

/* parent: the bot page root. Returns the layer bot_view_create draws Classic on. Before the moment views, which lie above
   every face. */
lv_obj_t *bot_face_create(lv_obj_t *parent);
/* The stored face, after moment_view_create and join_view_create. A face without memory leaves Classic on. */
void bot_face_start(int stored, double t);
bot_style_t bot_face_style(void);
/* False: Classic, which bot_view draws. */
bool bot_face_styled(void);
/* steps > 0: swipes to the left. Shows the face and its name. */
void bot_face_swipe(int steps, double t);
/* The name of a swipe lies over the page: nothing may paint past LVGL. */
bool bot_face_named(void);
/* A tap or push the bot answers. */
void bot_face_push(double t);
/* The page hides: drops the name. */
void bot_face_leave(void);
/* Every frame on any page, after the page changes of that frame: ends the name, puts the join label's plate on only over a shown Sol or
   Comet, and hands a rested choice to the config store; now: at once. */
void bot_face_tick(double t, bool now);

/* Bytes behind Comet's cache: a status's two lines, one byte a pixel. */
#define BOT_FACE_LETTERS (300 * 54 + 240 * 34)

typedef struct {
    double t;
    const bot_pose_t *pose;
    double lid;        /* the arrival's closure, 0 open */
    bool revealing;    /* a page reveal runs: spend as little as possible beside it */
    double iris_at;    /* when an iris began to open over the page, 0 without one */
    bool gaze;         /* a knob look, a scripted act or tracking: the pose's gaze wins over Comet's own */
    int act_eyes;      /* a scripted bot_eyes_t, -1 none */
    double turn;       /* the knob's angle, radians clockwise */
    bool offline;
    const char *age;
    const ember_host_info_t *host;
    bool show_host;
    bool music;
} bot_face_in_t;

/* Bot page frames while bot_face_styled: steps the face and its text. True when something is to redraw. */
bool bot_face_frame(const bot_face_in_t *in);
