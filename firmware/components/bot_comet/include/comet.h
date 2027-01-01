#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "bot_behavior.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Face pixels: 0,0 is the top left of the 466 x 466 face, y down. */
#define COMET_SIZE 466
#define COMET_LAP_S 3.6
#define COMET_PUSH_S 0.74
#define COMET_MAX_RECTS 40
#define COMET_STARS 27
/* Nothing of the orbit is nearer to the centre than this, px. */
#define COMET_ORBIT_IN 169
#define COMET_SKY_N 861
#define COMET_TRAIL_N 188
#define COMET_HALO_N 212
#define COMET_TAIL_N 5

/* Text boxes nothing but the sky is ever drawn in while pose.text or pose.alert is set. */
#define COMET_TEXT_TOP ((comet_rect_t){83, 237, 300, 72, false})
#define COMET_TEXT_BOTTOM ((comet_rect_t){113, 309, 240, 40, false})

/* orbit: only what the comet covers, or covered a step before, changed in it. comet_draw then leaves the other pixels alone,
   so they must still be there. Set by comet_update with pose.fine; false is always right. */
typedef struct { int16_t x, y, w, h; bool orbit; } comet_rect_t;
typedef struct { int n; comet_rect_t r[COMET_MAX_RECTS]; } comet_dirty_t;

typedef enum { COMET_EYES_AUTO, COMET_EYES_OPEN, COMET_EYES_HAPPY, COMET_EYES_ANGRY } comet_eyes_t;

typedef struct {
    bot_mood_t mood;
    bool text;          /* the compact pose: eyes up, no smile, COMET_TEXT_* clear */
    bool alert;         /* the compact pose, eyes to the viewer, no comet, whatever the mood */
    bool gaze_on;       /* false: the renderer's own gaze (working follows the comet) */
    float gaze_x, gaze_y; /* -1..1, y down: bot_pose_t's gaze_y negated */
    bool arriving;      /* the arrival's lids: the explicit gaze (with gaze_on) at once, not by the 160 ms glide */
    comet_eyes_t eyes;  /* not AUTO: a scripted costume, which also stops the eyes following the comet */
    float shut_l, shut_r; /* 0 open, 1 shut; l is the eye on the left of the screen */
    float lids;         /* 0 open, 1 shut: the arrival's lids, over both eyes */
    float push;         /* 0..1, comet_push */
    bool fine;          /* list more and smaller areas: the caller paints them itself, so one more costs little */
    double orbit_from;  /* nobody sees the orbit before this time: until then it is drawn, and rests, where it will be */
} comet_pose_t;

/* Internal to the component. */
typedef struct {
    uint8_t text, warm, shape[2], shut[2], comet;
    int8_t gx, gy;
    uint16_t q;
} comet_scene_t;
/* An ink times its alpha, red and blue in one word, over 1 - a of what lies below. */
typedef struct { uint32_t rb; uint16_t g; uint8_t a, hw; } comet_stamp_t;
/* A ring pixel: turns from 12 o'clock / 65536 and distance from the orbit / 256 px. */
typedef struct { uint16_t angle, off; } comet_polar_t;

/* Caller-owned, about 8 KB, no pointers into itself and nothing to free. One task at a time. */
typedef struct {
    bool ready, fresh, orbiting;
    double t, orbit_at;
    float follow, base_x, base_y, orbit_x, orbit_y;
    int64_t star_slot;
    comet_scene_t scene;
    float head[COMET_TAIL_N + 1][2], was[COMET_TAIL_N + 1][2];
    bool was_comet;
    uint8_t star[COMET_STARS];
    float star_x[COMET_STARS], star_y[COMET_STARS];
    uint32_t sky[COMET_SKY_N];
    comet_stamp_t trail[COMET_TRAIL_N];
    comet_stamp_t halo[COMET_HALO_N];
    const uint16_t *sky_px;
    const comet_polar_t *ring;
    uint16_t ring_at[COMET_SIZE / 2 + 1];
    uint8_t ring_x[COMET_SIZE / 2];
} comet_t;

/* An RGB565 buffer (native byte order) holding face rect `at`; stride in pixels. */
typedef struct {
    uint16_t *px;
    int stride;
    comet_rect_t at;
} comet_dst_t;

/* Bytes of the optional cache, 4-byte aligned: the sky's dithered colours by radius and the orbit's ring. PSRAM will do. */
size_t comet_cache_bytes(void);
/* False when c is NULL (a failed caller allocation); every other call then does nothing. cache may be NULL or too small:
   every pixel is the same without it, only slower. It must outlive c. */
bool comet_init(comet_t *c, void *cache, size_t cache_bytes, double now);
/* Steps to monotonic time t (seconds) and lists what changed since the last call: even-aligned rects, at most
   COMET_MAX_RECTS. The whole face after comet_init and comet_invalidate. */
void comet_update(comet_t *c, const comet_pose_t *pose, double t, comet_dirty_t *out);
/* The next update reports the whole face: the page returns, or its pixels were lost. */
void comet_invalidate(comet_t *c);
/* Paints the last update's face where clip (NULL: everything), dst->at and the face meet; other pixels stay. */
void comet_draw(const comet_t *c, const comet_dst_t *dst, const comet_rect_t *clip);
/* The push reaction since_s after a tap: 0 outside 0..COMET_PUSH_S. */
float comet_push(double since_s);
/* The comet's head in degrees clockwise from 12 o'clock; false while there is none. */
bool comet_head_deg(const comet_t *c, float *deg);

#ifdef __cplusplus
}
#endif
