#pragma once

#include <stdint.h>

#define SPAN_GAPS 30
#define SPAN_STRIPS 24

/* Microseconds, except SPAN_WIPE_PX, SPAN_IRIS_NEW_PX, SPAN_FACE_PX and SPAN_ARRIVE_PX (pixels) and SPAN_WIPE_SENDS (transfers), per refresh. */
typedef enum {
    SPAN_UPDATE,
    SPAN_FADE,
    SPAN_LABEL,
    SPAN_V15_RENDER,
    SPAN_ARC_TEXT,
    SPAN_RING,
    SPAN_M8,
    SPAN_COVER_FETCH,
    SPAN_COVER_DECODE,
    SPAN_RIM,
    SPAN_LARGE,
    SPAN_FULL,
    SPAN_SWITCH,
    SPAN_WIPE,
    SPAN_WX_BAKE,
    SPAN_WX_READY,
    SPAN_WIPE_LAST,
    SPAN_REVEAL,
    SPAN_FIRST_DRAW,
    SPAN_BOT_SETUP,
    SPAN_BOT_POSE,
    SPAN_BOT_TICK,
    SPAN_WIPE_ONE,
    SPAN_WIPE_MULTI,
    SPAN_WIPE_IO,
    SPAN_WIPE_CPU,
    SPAN_WIPE_GAP,
    SPAN_WIPE_PREP,
    SPAN_WIPE_WAIT,
    SPAN_PRE_NAV,
    SPAN_NAV,
    SPAN_WX_HIDE,
    SPAN_WX_DETACH,
    SPAN_WX_FREE,
    SPAN_FX,
    SPAN_POLL,
    SPAN_DISPATCH,
    SPAN_MOMENTS,
    SPAN_POSE_CALC,
    SPAN_BOT_BIND,
    SPAN_MID_START,
    SPAN_MID_POLL,
    SPAN_MID_INPUT,
    SPAN_MID_MOMENTS,
    SPAN_MID_CALC,
    SPAN_MID_BIND,
    SPAN_MID_POSE,
    SPAN_MID_TICK,
    SPAN_MID_FX,
    SPAN_HOST_LABEL,
    SPAN_LABEL_AHEAD,
    SPAN_LAST_PREP,
    SPAN_LAST_WAIT,
    SPAN_LAST_IO,
    SPAN_LAST_GAP,
    SPAN_LAST_POSE,
    SPAN_LAST_PLAIN,
    SPAN_LAST_MULTI,
    SPAN_LAST_ONE,
    SPAN_NEXT_DRAW,
    SPAN_NEXT_GAP,
    SPAN_NEXT_IDLE,
    SPAN_NEXT_PREP,
    SPAN_NEXT_WAIT,
    SPAN_NEXT_POSE,
    SPAN_NEXT_PLAIN,
    SPAN_NEXT_EMPTY,
    SPAN_AFTER_GAP,
    SPAN_AFTER_IDLE,
    SPAN_AFTER_PREP,
    SPAN_AFTER_DRAW,
    SPAN_IRIS_KEEP,
    SPAN_IRIS_MIX,
    SPAN_IRIS_NEW,
    SPAN_IRIS_NEW_PX,
    SPAN_WIPE_PX,
    SPAN_WIPE_SENDS,
    SPAN_FACE_STEP,
    SPAN_FACE_DRAW,
    SPAN_FACE_PX,
    SPAN_FACE_LATE,
    SPAN_SWEEP,
    SPAN_RIM_WAIT,
    SPAN_WX_LATE,
    SPAN_ARRIVE_FRAME,
    SPAN_ARRIVE_GAP,
    SPAN_ARRIVE_BUSY,
    SPAN_ARRIVE_PREP,
    SPAN_ARRIVE_DRAW,
    SPAN_ARRIVE_PX,
    SPAN_STRIP_GAP,
    SPAN_STRIP_PREP = SPAN_STRIP_GAP + SPAN_GAPS,
    SPAN_STRIP_DRAW = SPAN_STRIP_PREP + SPAN_STRIPS,
    SPAN_STRIP_FRAME = SPAN_STRIP_DRAW + SPAN_STRIPS,
    SPAN_COUNT = SPAN_STRIP_FRAME + SPAN_STRIPS
} span_id_t;

typedef struct {
    uint32_t n;
    int64_t total_us, max_us;
} span_t;

typedef struct {
    span_t span[SPAN_COUNT];
    int64_t since_us;
} span_stats_t;

const char *span_name(int id);
void span_stats_init(span_stats_t *s, int64_t now_us);
void span_stats_add(span_stats_t *s, int id, int64_t us);
int64_t span_avg_us(const span_t *sp);
