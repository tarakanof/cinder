#include <stdio.h>
#include <string.h>

#include "comet_text.h"

#define N COMET_SIZE
#define WHITE 0xFFFDF4
#define GOLD 0xFFE490
#define CORAL 0xFF886A

typedef struct { uint16_t *fb; uint32_t rgb; int x0, y0, x1, y1; double r; } ink_t;

static uint16_t s_fb[N * N];
static int failures;

static void put(int x, int y, int a, void *arg)
{
    ink_t *k = arg;
    if (x < 0 || y < 0 || x >= N || y >= N) { failures++; return; }
    if (x < k->x0) k->x0 = x;
    if (y < k->y0) k->y0 = y;
    if (x > k->x1) k->x1 = x;
    if (y > k->y1) k->y1 = y;
    uint16_t *d = &k->fb[y * N + x];
    int r = ((*d >> 11) * 255 / 31 * (255 - a) + (int)(k->rgb >> 16 & 255) * a) / 255;
    int g = ((*d >> 5 & 63) * 255 / 63 * (255 - a) + (int)(k->rgb >> 8 & 255) * a) / 255;
    int b = ((*d & 31) * 255 / 31 * (255 - a) + (int)(k->rgb & 255) * a) / 255;
    *d = (uint16_t)((r >> 3) << 11 | (g >> 2) << 5 | b >> 3);
}

static void line(const char *s, const lv_font_t *f, int y, uint32_t rgb, comet_rect_t in)
{
    ink_t k = {s_fb, rgb, N, N, 0, 0, 0};
    int w = text_line(s, f, y, put, &k);
    bool fits = w > 0 && k.x0 >= in.x && k.y0 >= in.y && k.x1 < in.x + in.w && k.y1 < in.y + in.h;
    printf("text \"%s\": %d..%d x %d..%d%s\n", s, k.x0, k.x1, k.y0, k.y1, fits ? "" : " OUTSIDE ITS BOX");
    failures += !fits;
}

static void shot(const char *dir, const char *name, comet_pose_t p, double at, const char *a, const char *b, bool alert)
{
    static comet_t c;
    comet_dirty_t d;
    comet_init(&c, NULL, 0, 0);
    comet_update(&c, &p, 0, &d);
    comet_update(&c, &p, at, &d);
    comet_draw(&c, &(comet_dst_t){s_fb, N, {0, 0, N, N}}, NULL);
    if (a) line(a, &lv_font_montserrat_48, COMET_SIZE / 2 + (alert ? 30 : 36), WHITE, COMET_TEXT_TOP);
    if (b) line(b, alert ? &lv_font_montserrat_48 : &lv_font_montserrat_30, COMET_SIZE / 2 + (alert ? 84 : 92), alert ? WHITE : p.mood == BOT_ERROR ? CORAL : GOLD,
                alert ? (comet_rect_t){113, 285, 240, 64} : COMET_TEXT_BOTTOM);
    char path[512];
    snprintf(path, sizeof path, "%s/%s.565", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(s_fb, 2, N * N, f) != N * N) failures++;
    if (f) fclose(f);
}

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    lv_init();
    const char *dir = argv[1], *host = "M4 • cinder";
    shot(dir, "idle", (comet_pose_t){.mood = BOT_IDLE}, 0.9, NULL, NULL, false);
    shot(dir, "working", (comet_pose_t){.mood = BOT_WORKING, .text = true}, 0.9, "Working", host, false);
    shot(dir, "waiting", (comet_pose_t){.mood = BOT_WAITING, .text = true}, 0.9, "Waiting", host, false);
    shot(dir, "done", (comet_pose_t){.mood = BOT_DONE, .text = true}, 0.9, "Done", host, false);
    shot(dir, "error", (comet_pose_t){.mood = BOT_ERROR, .text = true}, 0.9, "Error", host, false);
    shot(dir, "sleepy", (comet_pose_t){.mood = BOT_SLEEPY}, 0.9, NULL, NULL, false);
    shot(dir, "alert", (comet_pose_t){.mood = BOT_WAITING, .alert = true}, 0.9, "Check the", "printer", true);
    shot(dir, "working-bottom", (comet_pose_t){.mood = BOT_WORKING, .text = true}, 2.0, "Working", host, false);
    shot(dir, "working-push", (comet_pose_t){.mood = BOT_WORKING, .text = true, .push = 1}, 3.0, "Working", host, false);
    static const char *BARE[] = {"idle", "working", "waiting", "done", "error", "sleepy", "alert"};
    static const bot_mood_t MOOD[] = {BOT_IDLE, BOT_WORKING, BOT_WAITING, BOT_DONE, BOT_ERROR, BOT_SLEEPY, BOT_IDLE};
    for (int i = 0; i < 7; i++) {
        char name[32];
        snprintf(name, sizeof name, "bare-%s", BARE[i]);
        shot(dir, name, (comet_pose_t){.mood = MOOD[i], .text = i > 0 && i != 5, .alert = i == 6}, 0.9, NULL, NULL, false);
    }
    return failures != 0;
}
