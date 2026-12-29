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
#define CM_STAR_N 5
#define CM_HALO_R 40.0f
#define CM_TWINKLE_R 2.0f

enum { CM_OPEN, CM_SHUT_LINE, CM_HAPPY, CM_ANGRY };

void cm_tables(comet_t *c);
bool cm_star_shown(const comet_t *c, int i, bool text);
float cm_eye_x(const comet_scene_t *s);
float cm_eye_y(const comet_scene_t *s);
float cm_eye_h(const comet_scene_t *s, int eye);
