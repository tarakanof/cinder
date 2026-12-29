#include "sol_sample.h"

#include <math.h>

static double clamp(double v)
{
    return fmin(1, fmax(0, v));
}

static double smooth(double v)
{
    v = clamp(v);
    return v * v * (3 - 2 * v);
}

float sol_sample(sample_t kind, double t)
{
    static const double SYLLABLE[8][3] = { { .26, .24, .52 }, { .65, .3, 1 },    { 1.03, .19, .4 },  { 1.45, .3, .84 },
                                           { 2.44, .28, .95 }, { 2.8, .16, .46 }, { 3.14, .21, .72 }, { 3.48, .25, .54 } };
    if (kind == SAMPLE_SILENCE) return 0;
    if (kind == SAMPLE_PEAKS) return fmod(t, 0.5) < 0.05 ? 1 : 0;
    double u = fmod(t, 4.8), amp = 0;
    for (int i = 0; i < 8; i++) amp += SYLLABLE[i][2] * smooth(1 - fabs(u - SYLLABLE[i][0]) / SYLLABLE[i][1]);
    return (float)fmin(1, amp * (0.89 + 0.11 * sin(51 * t)));
}

bot_sol_input_t sol_scene(bot_mood_t mood, bot_sol_pose_t pose, double t)
{
    bot_sol_input_t in = { .t = t, .mood = mood, .pose = pose };
    double x = 0.36 * sin(1.35 * t), y = 0.18 * cos(1.125 * t), b = fmod(t * 1000, 4100);
    double lid = smooth((b - 2300) / 96) * (1 - smooth((b - 2430) / 184));
    if (mood == BOT_WORKING) {
        int j = (int)floor(t * 2) % 4;
        x = -0.69 + 0.46 * ((j + 3) % 4 + (j == 0 ? -3 : 1) * smooth(fmod(t * 2, 1) * 3));
        y = 0.15;
    } else if (mood == BOT_WAITING) {
        x = 0.28;
        y = -0.48;
    }
    in.gaze_x = (float)x;
    in.gaze_y = (float)y;
    in.lid_l = in.lid_r = (float)lid;
    return in;
}
