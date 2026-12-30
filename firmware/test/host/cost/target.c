#include <errno.h>
#include <math.h>

#include "bot_sol.h"
#include "comet.h"

#define BUF_PX (472 * 60)

static comet_t s_comet;
static comet_dirty_t s_comet_dirty;
static bot_sol_t s_sol;
static bot_sol_dirty_t s_sol_dirty;
static uint16_t s_buf[BUF_PX];
static uint8_t s_cache[460000] __attribute__((aligned(4)));
static int s_errno;

int *__errno(void) { return &s_errno; }

uint16_t *target_px(void) { return s_buf; }

void comet_start(void)
{
#ifdef COMET_NO_CACHE
    comet_init(&s_comet, 0);
#else
    comet_init(&s_comet, s_cache, sizeof s_cache, 0);
#endif
}

int comet_step(int us, int mood, int text)
{
    comet_pose_t p = {.mood = (bot_mood_t)mood, .text = text};
    comet_update(&s_comet, &p, us * 1e-6, &s_comet_dirty);
    return s_comet_dirty.n;
}

/* Rows of the n-th buffer of an area h high and w wide, as LVGL cuts it; 0 and less after the last. */
static int part(int h, int w, int n)
{
    int rows = BUF_PX / w & ~1, left = h - n * rows;
    return left < rows ? left : rows;
}

int comet_paint(int i, int n)
{
    comet_rect_t r = s_comet_dirty.r[i];
    int h = part(r.h, r.w, n);
    if (h <= 0) return 0;
    comet_rect_t a = {r.x, r.y + n * (BUF_PX / r.w & ~1), r.w, h};
    comet_draw(&s_comet, &(comet_dst_t){s_buf, a.w, a}, &a);
    return a.w * a.h;
}

void sol_start(void) { bot_sol_init(&s_sol, s_cache, sizeof s_cache); }

int sol_step(int us, int mood, int text)
{
    float t = us * 1e-6f;
    bot_sol_input_t in = {.t = us * 1e-6, .mood = (bot_mood_t)mood, .pose = text ? BOT_SOL_STATUS : BOT_SOL_FACE,
                          .gaze_x = 0.4f * sinf(t * 1.1f), .gaze_y = 0.3f * sinf(t * 0.7f)};
    s_sol_dirty = bot_sol_step(&s_sol, &in);
    return s_sol_dirty.n;
}

int sol_paint(int i, int n)
{
    bot_sol_box_t r = s_sol_dirty.box[i];
    int h = part(r.h, r.w, n);
    if (h <= 0) return 0;
    bot_sol_box_t a = {r.x, r.y + n * (BUF_PX / r.w & ~1), r.w, h};
    bot_sol_draw(&s_sol, &(bot_sol_target_t){s_buf, a.w, a.x, a.y, a.w, a.h}, &a);
    return a.w * a.h;
}

int main(void)
{
    comet_start();
    sol_start();
    return comet_step(0, 0, 0) + comet_paint(0, 0) + sol_step(0, 0, 0) + sol_paint(0, 0) + target_px()[0];
}
