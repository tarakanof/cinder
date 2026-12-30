#pragma once

#include "bot_sol.h"

#define SOL_C (BOT_SOL_SIZE / 2)
#define SOL_Q 64
#define SOL_TURN (BOT_SOL_KNOTS * SOL_Q)
#define SOL_R_CORE 176.0f
#define SOL_R_CORE_MIN 164.0f
#define SOL_R_INNER 162.0f
#define SOL_R_DISC 235.0f
#define SOL_R_OUTER 236.0f
#define SOL_SHAPE_Q 4.0f

_Static_assert(BOT_SOL_AURA_IN <= SOL_R_CORE_MIN - 1.5f, "the aura's redrawn boxes stay outside BOT_SOL_AURA_IN");

enum { SOL_NONE, SOL_OVAL, SOL_STROKE };

/* v within +-1024: the library's floorf and ceilf cost a call each. */
static inline int sol_floor(float v) { return (int)(v + 1024) - 1024; }
static inline int sol_ceil(float v) { return 1024 - (int)(1024 - v); }

/* 1 / sqrt(v) for v > 0, within 5e-6: the library's sqrtf and a division cost over 100 cycles on the ESP32-S3. */
static inline float sol_rsqrt(float v)
{
    union { float f; uint32_t i; } u = { v };
    float h = 0.5f * v, y;
    u.i = 0x5F375A86u - (u.i >> 1);
    y = u.f;
    y *= 1.5f - h * y * y;
    y *= 1.5f - h * y * y;
    return y;
}

/* The most pixels one look at the corona colours: they cross at most SOL_REACH knots, 4.2 px each at SOL_R_INNER. */
#define SOL_SKIP 8
#define SOL_REACH 2

bot_sol_polar_t sol_polar(int ix, int iy);
void sol_shape_bounds(const bot_sol_shape_t *p, float *x1, float *y1, float *x2, float *y2);
