#pragma once

#include "bot_sol.h"

typedef enum { SAMPLE_SILENCE, SAMPLE_SPEECH, SAMPLE_PEAKS } sample_t;

float sol_sample(sample_t kind, double t);
/* The prototype's idle drift, reading steps, waiting glance and blinks at t, for a mood shown since long ago. */
bot_sol_input_t sol_scene(bot_mood_t mood, bot_sol_pose_t pose, double t);
