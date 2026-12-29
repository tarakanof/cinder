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

enum { SOL_NONE, SOL_OVAL, SOL_STROKE };

bot_sol_polar_t sol_polar(int ix, int iy);
void sol_shape_bounds(const bot_sol_shape_t *p, float *x1, float *y1, float *x2, float *y2);
