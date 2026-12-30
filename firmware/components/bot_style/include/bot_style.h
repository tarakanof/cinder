#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "bot_behavior.h"
#include "ember_host.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The bot page's faces in swipe order. The values are stored in NVS: append, never reorder. */
typedef enum { BOT_STYLE_CLASSIC, BOT_STYLE_SOL, BOT_STYLE_COMET, BOT_STYLES } bot_style_t;

#define BOT_STYLE_NAME_S 1.5
#define BOT_STYLE_SAVE_S 2.0
/* Most bytes a face may hold, also while other pages show (docs/features.md, bot face selection). */
#define BOT_STYLE_HEAP_MAX (104 * 1024)

/* A stored value; Classic for anything unknown. */
bot_style_t bot_style_from(int stored);
const char *bot_style_name(bot_style_t s);
/* steps > 0: swipes to the left, the next face. Wraps both ways. */
bot_style_t bot_style_step(bot_style_t s, int steps);

/* The delayed save: one write once the face has rested for BOT_STYLE_SAVE_S, none when it is back on the saved one. */
typedef struct {
    bot_style_t saved, want;
    double at;
} bot_style_save_t;

void bot_style_save_init(bot_style_save_t *s, bot_style_t saved);
void bot_style_save_want(bot_style_save_t *s, bot_style_t want, double t);
/* True once per save, which the caller then makes; now: without the wait. */
bool bot_style_save_due(bot_style_save_t *s, double t, bool now);

/* What Sol and Comet write under their eyes. STATUS: a word and a smaller line that says where. NOTE and ALERT: one
   sentence in top, for up to two equal lines; ALERT also calms the face. */
typedef enum { BOT_MSG_NONE, BOT_MSG_STATUS, BOT_MSG_NOTE, BOT_MSG_ALERT } bot_msg_kind_t;

#define BOT_MSG_MAX 48

typedef struct {
    bot_msg_kind_t kind;
    char top[BOT_MSG_MAX], sub[BOT_MSG_MAX];
    char brief[EMBER_LABEL_MAX + 1]; /* STATUS: sub without the host, for when both do not fit */
} bot_msg_t;

typedef struct {
    bot_mood_t face;    /* bot_pose_t.face */
    bool offline;
    const char *age;    /* offline: how old the last answer is, "" or NULL unknown */
    const ember_host_info_t *host;
    bool show_host;     /* the source_label setting */
    const char *moment; /* the playing moment's line, NULL none */
    bool attention;     /* that moment asks for a hand at the printer */
    bool music;         /* the headphones are on: they need the whole face */
} bot_msg_in_t;

void bot_msg_pick(const bot_msg_in_t *in, bot_msg_t *out);

#ifdef __cplusplus
}
#endif
