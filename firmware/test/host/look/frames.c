#include <stdio.h>
#include <string.h>

#include "bot_sol.h"
#include "comet.h"

#define N 466

static uint16_t s_px[N * N];

int main(int argc, char **argv)
{
    static const float LID[] = {0, 0.2f, 0.5f, 0.8f}, GAZE[][2] = {{0, 0}, {-0.7f, 0.4f}, {0.8f, -0.6f}};
    static comet_t c;
    static bot_sol_t s;
    FILE *f = argc == 3 ? fopen(argv[2], "wb") : NULL;
    if (!f) return 2;
    for (int i = 0; i < 84; i++) {
        const int m = i / 12, l = i / 3 % 4, g = i % 3;
        const bot_mood_t mood = m == 6 ? BOT_WORKING : (bot_mood_t)m;
        const bool text = mood != BOT_IDLE && mood != BOT_SLEEPY;
        memset(s_px, 0, sizeof s_px);
        if (!strcmp(argv[1], "sol")) {
            bot_sol_init(&s, NULL, 0);
            for (int k = 0; k <= 78; k++) {
                bot_sol_input_t in = {.t = 5 + i + k / 60.0, .mood = mood, .pose = m == 6 ? BOT_SOL_ALERT : text ? BOT_SOL_STATUS : BOT_SOL_FACE,
                                      .gaze_x = GAZE[g][0], .gaze_y = GAZE[g][1], .lid_l = LID[l], .lid_r = LID[l]};
                bot_sol_step(&s, &in);
            }
            bot_sol_draw(&s, &(bot_sol_target_t){s_px, N, 0, 0, N, N}, NULL);
        } else {
            comet_dirty_t d;
            comet_pose_t p = {.mood = mood, .text = text, .alert = m == 6, .gaze_on = g > 0, .gaze_x = GAZE[g][0], .gaze_y = GAZE[g][1], .shut_l = LID[l], .shut_r = LID[l]};
#ifdef COMET_NO_CACHE
            comet_init(&c, 5 + i);
#else
            comet_init(&c, NULL, 0, 5 + i);
#endif
            for (int k = 0; k <= 78; k++) comet_update(&c, &p, 5 + i + k / 60.0, &d);
            comet_draw(&c, &(comet_dst_t){s_px, N, {0, 0, N, N}}, NULL);
        }
        fwrite(s_px, sizeof s_px, 1, f);
    }
    return fclose(f) != 0;
}
