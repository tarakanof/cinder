#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "sol_sample.h"

#define N BOT_SOL_SIZE
#define CHECK(c, ...)                                                                                                  \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            printf("FAIL %s:%d %s: ", __FILE__, __LINE__, #c);                                                         \
            printf(__VA_ARGS__);                                                                                       \
            printf("\n");                                                                                              \
            exit(1);                                                                                                   \
        }                                                                                                              \
    } while (0)

static const char *MOOD[] = { "idle", "sleepy", "working", "waiting", "error", "done" };
static uint16_t s_live[N * N], s_full[N * N], s_other[N * N];
static void *s_cache;
static size_t s_cache_bytes;

static double rnd(void)
{
    static uint32_t x = 2463534242u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return x / 4294967296.0;
}

static const bot_sol_target_t LIVE = { s_live, N, 0, 0, N, N }, FULL = { s_full, N, 0, 0, N, N },
                              OTHER = { s_other, N, 0, 0, N, N };

static int apply(const bot_sol_t *s, const bot_sol_dirty_t *d)
{
    int px = 0;
    for (int i = 0; i < d->n; i++) {
        const bot_sol_box_t *b = &d->box[i];
        CHECK(!((b->x | b->y | b->w | b->h) & 1), "odd box %d,%d %dx%d", b->x, b->y, b->w, b->h);
        CHECK(b->x >= 0 && b->y >= 0 && b->w > 0 && b->h > 0 && b->x + b->w <= N && b->y + b->h <= N, "box off panel");
        bot_sol_draw(s, &LIVE, b);
        px += b->w * b->h;
    }
    return px;
}

static void same(const bot_sol_t *s, const char *what, double t)
{
    bot_sol_draw(s, &FULL, NULL);
    for (int i = 0; i < N * N; i++)
        CHECK(s_live[i] == s_full[i], "%s at %.3f s: pixel %d,%d is %04x, full redraw %04x", what, t, i % N, i / N, s_live[i],
              s_full[i]);
}

static bool whole(const bot_sol_dirty_t *d)
{
    return d->n == 1 && d->box[0].w == N && d->box[0].h == N;
}

static void test_cache(void)
{
    static bot_sol_t a, b, c;
    bot_sol_init(&a, s_cache, s_cache_bytes);
    bot_sol_init(&b, NULL, s_cache_bytes);
    bot_sol_init(&c, s_cache, s_cache_bytes - 1);
    CHECK(a.polar && !b.polar && !c.polar, "cache use");
    memset(s_full, 0x5A, sizeof s_full);
    bot_sol_draw(&a, &FULL, NULL);
    CHECK(s_full[0] == 0x5A5A, "draw before the first step wrote pixels");
    for (int m = 0; m < 6; m++) {
        bot_sol_input_t in = sol_scene((bot_mood_t)m, BOT_SOL_FACE, 3.21 + m);
        in.level = 0.7f;
        bot_sol_step(&a, &in);
        bot_sol_step(&b, &in);
        bot_sol_step(&c, &in);
        bot_sol_draw(&a, &FULL, NULL);
        bot_sol_draw(&b, &OTHER, NULL);
        CHECK(!memcmp(s_full, s_other, sizeof s_full), "%s differs without the cache", MOOD[m]);
        bot_sol_draw(&c, &OTHER, NULL);
        CHECK(!memcmp(s_full, s_other, sizeof s_full), "%s differs with a short cache", MOOD[m]);
    }
}

static void test_skip(void)
{
    static bot_sol_t s, slow;
    bot_sol_init(&s, s_cache, s_cache_bytes);
    for (int n = 0; n < 900; n++) {
        bot_sol_input_t in = sol_scene((bot_mood_t)(n / 60 % 6), n / 90 % 2 ? BOT_SOL_STATUS : BOT_SOL_FACE, 7 + n / 60.0);
        in.level = n > 400 ? sol_sample(SAMPLE_PEAKS, in.t) : 0;
        in.push = bot_sol_push(fmod(n / 60.0, 2.3) - 0.9);
        in.turn = n > 200 && n < 500 ? (float)(3 * sin(in.t * 2)) : 0;
        bot_sol_step(&s, &in);
        if (n % 4) continue;
        slow = s;
        memset(slow.calm, 0, sizeof slow.calm);
        bot_sol_draw(&s, &FULL, NULL);
        bot_sol_draw(&slow, &OTHER, NULL);
        CHECK(!memcmp(s_full, s_other, sizeof s_full), "step %d: a skipped pixel has another colour", n);
    }
}

static void test_clip(void)
{
    static bot_sol_t s;
    static uint16_t buf[600 * 600];
    bot_sol_init(&s, s_cache, s_cache_bytes);
    for (int n = 0; n < 1500; n++) {
        bot_sol_input_t in = sol_scene((bot_mood_t)(n % 6), n % 7 == 3 ? BOT_SOL_STATUS : BOT_SOL_FACE, n * 0.37);
        in.level = n % 5 / 4.0f;
        in.push = n % 11 == 0 ? 0.8f : 0;
        bot_sol_step(&s, &in);
        bot_sol_draw(&s, &FULL, NULL);
        int w = 1 + (int)(rnd() * 200), h = 1 + (int)(rnd() * 200), stride = w + (int)(rnd() * 90);
        bot_sol_target_t dst = { buf + 7, stride, (int)(rnd() * 640) - 120, (int)(rnd() * 640) - 120, w, h };
        bot_sol_box_t clip = { (int)(rnd() * 560) - 60, (int)(rnd() * 560) - 60, (int)(rnd() * 300), (int)(rnd() * 300) };
        if (n % 9 == 0) clip.w = -clip.w;
        memset(buf, 0xA5, sizeof buf);
        bot_sol_draw(&s, &dst, n % 3 ? &clip : NULL);
        for (int i = 0; i < 7 + stride * h + 300; i++) {
            int k = i - 7, x = k >= 0 ? k % stride : -1, y = k >= 0 ? k / stride : -1, sx = dst.x + x, sy = dst.y + y;
            bool inside = k >= 0 && x < w && y < h && sx >= 0 && sy >= 0 && sx < N && sy < N;
            if (n % 3) inside = inside && sx >= clip.x && sy >= clip.y && sx < clip.x + clip.w && sy < clip.y + clip.h;
            uint16_t want = inside ? s_full[sy * N + sx] : 0xA5A5;
            CHECK(buf[i] == want, "case %d pixel %d,%d is %04x, want %04x", n, sx, sy, buf[i], want);
        }
    }
}

static void test_moods(double fps)
{
    static bot_sol_t s;
    static const bot_mood_t ORDER[] = { BOT_IDLE, BOT_WORKING, BOT_WAITING, BOT_DONE, BOT_ERROR, BOT_SLEEPY, BOT_WORKING,
                                        BOT_ERROR, BOT_IDLE };
    bot_sol_init(&s, s_cache, s_cache_bytes);
    int fulls = 0, frames = (int)(fps * 1.6 * 9);
    bot_mood_t last = BOT_IDLE;
    bool was_alert = false;
    for (int n = 0; n < frames; n++) {
        double t = 50 + n / fps;
        int leg = (int)(n / fps / 1.6);
        bool alert = leg % 3 == 2 && fmod(n / fps, 1.6) > 1.1;
        bot_sol_input_t in = sol_scene(ORDER[leg], alert ? BOT_SOL_ALERT : leg & 1 ? BOT_SOL_STATUS : BOT_SOL_FACE, t);
        in.level = leg > 3 ? sol_sample(leg & 1 ? SAMPLE_SPEECH : SAMPLE_PEAKS, t) : 0;
        in.push = bot_sol_push(fmod(n / fps, 2.3) - 0.9);
        in.turn = leg == 2 || leg == 6 ? (float)(3 * sin(t * 2)) : 0;
        in.arrival = n < fps / 4 ? 1 - (float)(n / (fps / 4)) : 0;
        bot_sol_dirty_t d = bot_sol_step(&s, &in);
        apply(&s, &d);
        bool night = in.mood == BOT_SLEEPY && !alert, was = last == BOT_SLEEPY && !was_alert;
        if (whole(&d)) {
            fulls++;
            CHECK(!n || night != was, "full redraw at %.3f s with no palette change", t);
        } else {
            CHECK(d.n <= BOT_SOL_AREAS_LIVELY, "%d areas", d.n);
        }
        last = in.mood;
        was_alert = alert;
        same(&s, "sequence", t);
    }
    CHECK(fulls >= 3 && fulls <= 5, "%d full redraws", fulls);
}

static void test_noise(void)
{
    static bot_sol_t s;
    bot_sol_init(&s, NULL, 0);
    bot_sol_input_t in = { 0 };
    for (int n = 0; n < 1500; n++) {
        double r = rnd();
        in.t += r < 0.02 ? 1 + 1e5 * rnd() : r < 0.04 ? -rnd() : r < 0.06 ? 0 : 0.05 * rnd();
        if (rnd() < 0.05) in.mood = (bot_mood_t)(rnd() * 6);
        if (rnd() < 0.05) in.pose = (bot_sol_pose_t)(rnd() * 3);
        in.gaze_x = (float)(rnd() * 4 - 2);
        in.gaze_y = rnd() < 0.1 ? NAN : (float)(rnd() * 4 - 2);
        in.lid_l = (float)(rnd() * 2 - 0.5);
        in.lid_r = rnd() < 0.1 ? INFINITY : (float)rnd();
        in.arrival = rnd() < 0.2 ? (float)rnd() : 0;
        in.push = rnd() < 0.2 ? (float)(rnd() * 3 - 1) : 0;
        in.turn = rnd() < 0.05 ? NAN : (float)(rnd() * 100 - 50);
        in.level = rnd() < 0.1 ? NAN : (float)(rnd() * 3 - 1);
        in.areas = rnd() < 0.3 ? (int)(rnd() * 14) - 2 : 0;
        bot_sol_dirty_t d = bot_sol_step(&s, &in);
        CHECK(d.n <= BOT_SOL_MAX_DIRTY && (in.areas <= 0 || d.n <= in.areas), "%d areas of %d", d.n, in.areas);
        apply(&s, &d);
        same(&s, "noise", in.t);
    }
    bot_sol_input_t bad = in;
    bad.t = NAN;
    bot_sol_dirty_t d = bot_sol_step(&s, &bad);
    apply(&s, &d);
    same(&s, "NaN time", in.t);
}

static void test_jump(void)
{
    static bot_sol_t s, fresh;
    static const double JUMP[] = { 0.3, 5, 3600, 86400.0 * 40 };
    for (int i = 0; i < 4; i++) {
        bot_sol_init(&s, s_cache, s_cache_bytes);
        bot_sol_input_t in = sol_scene(BOT_DONE, BOT_SOL_FACE, 7);
        in.level = 1;
        bot_sol_step(&s, &in);
        in = sol_scene(BOT_WAITING, BOT_SOL_STATUS, 7 + JUMP[i]);
        bot_sol_dirty_t d = bot_sol_step(&s, &in);
        CHECK(whole(&d), "jump of %g s redraws %d areas", JUMP[i], d.n);
        if (JUMP[i] < 5) continue;
        bot_sol_init(&fresh, NULL, 0);
        bot_sol_step(&fresh, &in);
        bot_sol_draw(&s, &FULL, NULL);
        bot_sol_draw(&fresh, &OTHER, NULL);
        CHECK(!memcmp(s_full, s_other, sizeof s_full), "a jump of %g s does not land on the settled face", JUMP[i]);
    }
    bot_sol_input_t in = sol_scene(BOT_WAITING, BOT_SOL_STATUS, 1);
    double before = s.t;
    bot_sol_step(&s, &in);
    CHECK(s.t == before, "time ran backwards");
}

static void test_level(void)
{
    static const double FPS[] = { 60, 50, 45, 40 };
    static bot_sol_t s;
    for (int f = 0; f < 4; f++) {
        bot_sol_init(&s, NULL, 0);
        bot_sol_input_t in = { .t = 0 };
        bot_sol_step(&s, &in);
        double dt = 1 / FPS[f];
        in.level = 50;
        int n = 0;
        float peak = 0, prev = 0;
        for (; n * dt < 0.2 - 1e-9; n++) {
            in.t += dt;
            bot_sol_step(&s, &in);
            CHECK(s.level >= prev && s.level <= 1, "attack at %g fps", FPS[f]);
            if (!n) CHECK(fabs(s.level - (1 - exp(-dt / 0.035))) < 0.002, "first attack step %f", s.level);
            prev = s.level;
        }
        peak = s.level;
        CHECK(peak > 0.99f, "peak %f at %g fps", peak, FPS[f]);
        in.level = NAN;
        for (n = 1; n * dt < 0.3 + 1e-9; n++) {
            in.t += dt;
            bot_sol_step(&s, &in);
            CHECK(fabs(s.level - peak * exp(-n * dt / 0.14)) < 0.01, "decay %f after %f s at %g fps", s.level, n * dt, FPS[f]);
        }
        for (; n * dt < 1.2; n++) {
            in.t += dt;
            bot_sol_step(&s, &in);
        }
        CHECK(s.level == 0, "the decay never ends");
    }
    for (int k = 0; k < 2; k++) {
        bot_sol_init(&s, NULL, 0);
        bot_sol_input_t in = { .t = 0, .level = 1 };
        for (int n = 0; n < 30; n++, in.t += 1 / 60.0) bot_sol_step(&s, &in);
        CHECK(s.level > 0.99f, "level %f", s.level);
        if (k) in.pose = BOT_SOL_ALERT;
        else in.mood = BOT_SLEEPY;
        for (int n = 0; n < 24; n++, in.t += 1 / 60.0) bot_sol_step(&s, &in);
        CHECK(s.level == 0, "sound still moves the %s", k ? "alert" : "sleeping face");
    }
}

static void test_silence(void)
{
    static const float QUIET[] = { 0, -1, NAN };
    static bot_sol_t s[3];
    for (int i = 0; i < 3; i++) bot_sol_init(&s[i], NULL, 0);
    for (int n = 0; n < 120; n++) {
        for (int i = 0; i < 3; i++) {
            bot_sol_input_t in = sol_scene(BOT_WORKING, BOT_SOL_FACE, n / 60.0);
            in.level = QUIET[i];
            bot_sol_step(&s[i], &in);
        }
        CHECK(!memcmp(s[0].held, s[1].held, sizeof s[0].held) && !memcmp(s[0].held, s[2].held, sizeof s[0].held) &&
                  !memcmp(s[0].shape, s[2].shape, sizeof s[0].shape),
              "a missing level is not silence");
    }
    bot_sol_input_t still = { .t = 9 }, loud = still;
    loud.level = 1;
    for (int n = 0; n < 60; n++) {
        still.t += 1 / 60.0;
        loud.t = still.t;
        bot_sol_step(&s[0], &still);
        bot_sol_step(&s[1], &loud);
    }
    CHECK(memcmp(s[0].want, s[1].want, sizeof s[0].want), "sound does not move the aura");
}

static void test_labels(void)
{
    static bot_sol_t s;
    for (int m = 0; m < 6; m++) {
        for (int pose = BOT_SOL_STATUS; pose <= BOT_SOL_ALERT; pose++) {
            bot_sol_init(&s, s_cache, s_cache_bytes);
            float seen = 0;
            for (int n = 0; n < 150; n++) {
                double t = 4 + n / 60.0;
                bool on = n >= 20 && n < 110;
                bot_sol_input_t in = sol_scene((bot_mood_t)m, on ? (bot_sol_pose_t)pose : BOT_SOL_FACE, t);
                in.gaze_x = n & 32 ? 1 : -1;
                in.gaze_y = n & 16 ? 1 : -1;
                in.level = 1;
                in.push = bot_sol_push(fmod(n / 60.0, 0.9));
                bot_sol_step(&s, &in);
                float a = bot_sol_label_alpha(&s);
                CHECK(a >= 0 && a <= 1, "label alpha %f", a);
                CHECK(n < 20 ? a == 0 : 1, "labels over the full face");
                if (n == 60) CHECK(a == 1, "labels never arrive");
                if (n == 149) CHECK(a == 0, "labels never leave");
                if (a == 0) continue;
                seen = fmaxf(seen, a);
                bot_sol_draw(&s, &FULL, NULL);
                for (int y = BOT_SOL_LABEL_Y1; y < BOT_SOL_LABEL_Y2; y++) {
                    int half = bot_sol_label_half_width(y);
                    for (int x = N / 2 - half; x < N / 2 + half; x++)
                        CHECK(s_full[y * N + x] == s_full[y * N + N / 2 - 1 + ((x + 1 - N / 2) & 3)], "%s pose %d frame %d: %d,%d is not clear", MOOD[m],
                              pose, n, x, y);
                }
            }
            CHECK(seen == 1, "labels hidden");
        }
    }
    CHECK(!bot_sol_label_half_width(BOT_SOL_LABEL_Y1 - 1) && !bot_sol_label_half_width(BOT_SOL_LABEL_Y2), "label rows");
}

static long ink(int x1, int x2)
{
    long n = 0;
    for (int y = 120; y < 320; y++)
        for (int x = x1; x < x2; x++) n += s_full[y * N + x] >> 11 < 12;
    return n;
}

static void test_lids(void)
{
    static bot_sol_t s;
    static const bot_mood_t EACH[] = { BOT_IDLE, BOT_WAITING, BOT_ERROR, BOT_DONE };
    for (int m = 0; m < 4; m++) {
        long left[4], right[4];
        for (int i = 0; i < 4; i++) {
            bot_sol_input_t in = { .t = 1, .mood = EACH[m], .lid_l = i == 1, .lid_r = i == 2, .arrival = i == 3 };
            bot_sol_init(&s, NULL, 0);
            bot_sol_step(&s, &in);
            bot_sol_draw(&s, &FULL, NULL);
            left[i] = ink(120, 215);
            right[i] = ink(251, 346);
        }
        CHECK(left[1] < left[0] * 3 / 4 && right[1] == right[0], "%s left lid", MOOD[EACH[m]]);
        CHECK(right[2] < right[0] * 3 / 4 && left[2] == left[0], "%s right lid", MOOD[EACH[m]]);
        CHECK(left[3] == left[1] && right[3] == right[2], "%s arrival lids", MOOD[EACH[m]]);
    }
}

static double now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
}

static int by_int(const void *a, const void *b)
{
    return *(const int *)a - *(const int *)b;
}

static void report(const char *name, bot_mood_t mood, bot_sol_pose_t pose, sample_t sound, double fps, float limit)
{
    static bot_sol_t s;
    static int px[1200];
    double step_us = 0, draw_us = 0;
    long total = 0;
    int areas = 0, most = 0, n, count = (int)(fps * 10);
    int lag = 0;
    bot_sol_init(&s, s_cache, s_cache_bytes);
    for (n = -(int)fps; n < count; n++) {
        bot_sol_input_t in = sol_scene(mood, pose, 20 + n / fps);
        in.level = sol_sample(sound, in.t);
        double a = now_us();
        bot_sol_dirty_t d = bot_sol_step(&s, &in);
        double b = now_us();
        int area = apply(&s, &d);
        double c = now_us();
        if (n < 0) continue;
        step_us += b - a;
        draw_us += c - b;
        px[n] = area;
        total += area;
        areas += d.n;
        if (d.n > most) most = d.n;
        for (int k = 0; k < BOT_SOL_KNOTS; k++)
            for (int j = 0; j < 4; j++) lag = (int)fmax(lag, abs(s.want[k][j] - s.held[k][j]));
    }
    qsort(px, (size_t)count, sizeof *px, by_int);
    printf("| %s | %g | %.1f / %d | %ld | %d | %d | %.1f | %.0f + %.0f |\n", name, fps, (double)areas / count, most,
           total / count, px[count * 95 / 100], px[count - 1], lag / 64.0, step_us / count, draw_us / count);
    CHECK(px[count - 1] < N * N / 2, "%s redraws %d pixels in a step", name, px[count - 1]);
    CHECK(lag / 64.0 < limit, "%s: a contour is %.1f px late", name, lag / 64.0);
}

int main(void)
{
    static const double FPS[] = { 60, 50, 45, 40 };
    s_cache_bytes = bot_sol_cache_bytes();
    s_cache = malloc(s_cache_bytes);
    CHECK(s_cache, "no memory");
    test_cache();
    test_skip();
    test_clip();
    for (int i = 0; i < 4; i++) test_moods(FPS[i]);
    test_noise();
    test_jump();
    test_level();
    test_silence();
    test_labels();
    test_lids();
    printf("sol: cache, skipped pixels, clipping, sequences, jumps, level, labels and lids pass\n");
    printf("state %zu bytes, polar cache %zu bytes\n", sizeof(bot_sol_t), s_cache_bytes);
    printf("| Scene | fps | areas mean / max | px mean | px p95 | px max | latest contour px | host us step + draw |\n");
    printf("|---|---|---|---|---|---|---|---|\n");
    for (int i = 0; i < 4; i++) {
        report("idle", BOT_IDLE, BOT_SOL_FACE, SAMPLE_SILENCE, FPS[i], 8);
        report("working, status", BOT_WORKING, BOT_SOL_STATUS, SAMPLE_SILENCE, FPS[i], 12);
        report("idle, speech", BOT_IDLE, BOT_SOL_FACE, SAMPLE_SPEECH, FPS[i], 24);
    }
    report("waiting, status", BOT_WAITING, BOT_SOL_STATUS, SAMPLE_SILENCE, 60, 12);
    report("done, status", BOT_DONE, BOT_SOL_STATUS, SAMPLE_SILENCE, 60, 12);
    report("error, status", BOT_ERROR, BOT_SOL_STATUS, SAMPLE_SILENCE, 60, 12);
    report("sleepy", BOT_SLEEPY, BOT_SOL_FACE, SAMPLE_SILENCE, 60, 8);
    report("alert", BOT_IDLE, BOT_SOL_ALERT, SAMPLE_SILENCE, 60, 8);
    report("idle, peaks", BOT_IDLE, BOT_SOL_FACE, SAMPLE_PEAKS, 60, 24);
    free(s_cache);
    return 0;
}
