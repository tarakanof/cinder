#pragma once

#include "comet.h"

#define CM_C 233
#define CM_TAU 6.28318531f
#define CM_LEVELS 88
#define CM_SHUT 128
#define CM_ORBIT_R 210.0f
#define CM_SPAN 1.72f
#define CM_TRAIL_LEAD 8
#define CM_STAR_R 194.0f
#define CM_STAR_STEP 0.22f
#define CM_STAR_N COMET_TAIL_N
#define CM_HALO_R 40.0f
#define CM_TWINKLE_R 2.0f
#define CM_HALO_SHOWN 200
/* Half pixels along the orbit per 1/65536 turn, in 1/2^20. */
#define CM_BACK_Q20 ((uint32_t)(CM_TAU * CM_ORBIT_R / 2 * 16 + 0.5f))

enum { CM_OPEN, CM_SHUT_LINE, CM_HAPPY, CM_ANGRY };

/* v within +-1024: the library's floorf and ceilf cost a call each. */
static inline int cm_floor(float v) { return (int)(v + 1024) - 1024; }
static inline int cm_ceil(float v) { return 1024 - (int)(1024 - v); }

/* 1 / sqrt(v) for v > 0, within 5e-6: the library's sqrtf and a division cost over 100 cycles on the ESP32-S3. */
static inline float cm_rsqrt(float v)
{
    union { float f; uint32_t i; } u = {v};
    float h = 0.5f * v, y;
    u.i = 0x5F375A86u - (u.i >> 1);
    y = u.f;
    y *= 1.5f - h * y * y;
    y *= 1.5f - h * y * y;
    return y;
}

void cm_tables(comet_t *c, void *cache, size_t bytes);
bool cm_star_shown(const comet_t *c, int i, bool text);
float cm_eye_x(const comet_scene_t *s);
float cm_eye_y(const comet_scene_t *s);
float cm_eye_h(const comet_scene_t *s, int eye);
