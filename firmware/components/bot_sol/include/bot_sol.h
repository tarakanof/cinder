#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "bot_behavior.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BOT_SOL_SIZE 466
#define BOT_SOL_KNOTS 240
#define BOT_SOL_SECTORS 8
#define BOT_SOL_MAX_DIRTY (BOT_SOL_SECTORS + 1)
#define BOT_SOL_SHAPES 7
/* Areas per step, face included, when the input leaves areas at 0: at rest, and while sound, a push or a turn moves the aura. */
#define BOT_SOL_AREAS_CALM 2
#define BOT_SOL_AREAS_LIVELY 4
/* A longer gap between steps than this redraws the panel once. */
#define BOT_SOL_JUMP_S 0.25
#define BOT_SOL_PUSH_S 0.74
/* Nothing of the aura is nearer to the centre than this, px. */
#define BOT_SOL_AURA_IN 162
/* Screen rows free for straight labels once bot_sol_label_alpha is above 0. */
#define BOT_SOL_LABEL_Y1 238
#define BOT_SOL_LABEL_Y2 350

typedef enum { BOT_SOL_FACE, BOT_SOL_STATUS, BOT_SOL_ALERT } bot_sol_pose_t;

/* Screen pixels of the 466 px face. */
typedef struct {
    int x, y, w, h;
} bot_sol_box_t;

typedef struct {
    double t;       /* monotonic seconds */
    bot_mood_t mood; /* bot_pose_t.face, so shapes swap behind the lids */
    bot_sol_pose_t pose;
    float gaze_x, gaze_y; /* -1..1, y down */
    float lid_l, lid_r;   /* 0 open, 1 shut; l is the eye on the screen's left */
    float arrival;        /* 0 open, 1 shut: a floor for both lids */
    float push;           /* 0..1, see bot_sol_push */
    float turn;           /* radians, clockwise; the aura takes the shorter way round */
    float level;          /* playback amplitude 0..1; 0, negative or NaN without sound */
    int areas;            /* most areas a step may return, 0 for the defaults */
    bool hold_aura;       /* nobody sees the aura: it stays as drawn, and catches up area by area afterwards */
} bot_sol_input_t;

typedef struct {
    int n;
    bot_sol_box_t box[BOT_SOL_MAX_DIRTY]; /* even x, y, w and h */
} bot_sol_dirty_t;

/* px[0] is screen pixel (x, y); stride counts pixels; native-endian RGB565. */
typedef struct {
    uint16_t *px;
    int stride;
    int x, y, w, h;
} bot_sol_target_t;

typedef struct {
    int16_t x0, y0, x1, y1, x2, y2, rx, ry;
    uint8_t kind, alpha, r, g, b, pad;
} bot_sol_shape_t;

typedef struct {
    uint16_t angle, radius;
} bot_sol_polar_t;

/* Caller-owned and private: read it only through the functions below. No pointers into itself. */
typedef struct {
    const bot_sol_polar_t *polar;
    double t;
    bool started, night;
    float energy, flare, crown, restless;
    float level, angle, compact, sleep, alert;
    float sine[BOT_SOL_KNOTS + BOT_SOL_KNOTS / 4];
    int16_t want[BOT_SOL_KNOTS][4];
    int16_t held[BOT_SOL_KNOTS + 1][4];
    uint16_t calm[BOT_SOL_KNOTS]; /* pixels free of a contour per 1/64 px of distance to it, in 1/65536 */
    uint8_t age[BOT_SOL_SECTORS];
    uint32_t core[BOT_SOL_SIZE];
    uint16_t polar_off[BOT_SOL_SIZE / 2 + 1];
    uint8_t polar_x[BOT_SOL_SIZE / 2];
    bot_sol_shape_t shape[BOT_SOL_SHAPES];
} bot_sol_t;

/* Bytes of the optional polar cache, 4-byte aligned; PSRAM will do. */
size_t bot_sol_cache_bytes(void);
/* cache may be NULL or too small: every pixel is the same without it, only slower. It must outlive s. */
void bot_sol_init(bot_sol_t *s, void *cache, size_t cache_bytes);
/* Advances the face and returns what to redraw. Every returned box must be drawn from this state before the next step. */
bot_sol_dirty_t bot_sol_step(bot_sol_t *s, const bot_sol_input_t *in);
/* The current state inside clip (NULL: all of dst), clipped to dst and the panel. Reads s only. */
void bot_sol_draw(const bot_sol_t *s, const bot_sol_target_t *dst, const bot_sol_box_t *clip);
/* Opacity 0..1 for the labels: 0 until the face has left their rows and again before it returns; stays 1 between STATUS and ALERT. */
float bot_sol_label_alpha(const bot_sol_t *s);
/* Half the width free around the centre column on screen row y, at any sound level; 0 outside the label rows. */
int bot_sol_label_half_width(int y);
/* The push value age seconds after a push. */
float bot_sol_push(double age);

#ifdef __cplusplus
}
#endif
