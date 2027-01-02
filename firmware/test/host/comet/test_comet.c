#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "comet_paint.c"

#define N COMET_SIZE
#define GUARD 0xA5C3

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static const char *MOOD[] = {"idle", "sleepy", "working", "waiting", "error", "done"};
static uint16_t s_full[N * N], s_fb[N * N], s_was[N * N], s_sky[N * N];
static uint32_t s_rng = 1;
static void *s_cache;
static size_t s_cache_bytes;

static uint32_t rnd(uint32_t n)
{
    s_rng = s_rng * 1664525u + 1013904223u;
    return (s_rng >> 8) % n;
}

static comet_pose_t pose(bot_mood_t m) { return (comet_pose_t){.mood = m, .text = m != BOT_IDLE && m != BOT_SLEEPY}; }

static void full(const comet_t *c, uint16_t *fb)
{
    comet_draw(c, &(comet_dst_t){fb, N, {0, 0, N, N, false}}, NULL);
}

static void sky_only(const comet_t *c)
{
    view_t v = {.px = s_sky, .stride = N, .x1 = N, .y1 = N};
    draw_sky(c, &v);
    for (int i = 0; i < COMET_STARS; i++)
        if (cm_star_shown(c, i, c->scene.text)) draw_dot(&v, c->star_x[i], c->star_y[i], CM_TWINKLE_R, INK(0xCABFFF), c->star[i]);
}

static int dirty_px(const comet_dirty_t *d)
{
    int n = 0;
    for (int i = 0; i < d->n; i++) n += d->r[i].w * d->r[i].h;
    return n;
}

static void flush(const comet_t *c, const comet_dirty_t *d)
{
    static uint16_t strip[(N + 9) * N + 2];
    for (int i = 0; i < d->n; i++) {
        comet_rect_t r = d->r[i];
        CHECK(!((r.x | r.y | r.w | r.h) & 1) && r.x >= 0 && r.y >= 0 && r.w > 0 && r.h > 0 && r.x + r.w <= N && r.y + r.h <= N,
              "rect %d,%d %dx%d", r.x, r.y, r.w, r.h);
        int st = r.w + 9;
        for (int k = 0; k < st * r.h; k++) strip[k] = GUARD;
        for (int y = 0; y < r.h && r.orbit; y++) memcpy(&strip[y * st], &s_fb[(r.y + y) * N + r.x], (size_t)r.w * 2);
        comet_draw(c, &(comet_dst_t){strip, st, r}, &r);
        for (int y = 0; y < r.h; y++) {
            for (int k = r.w; k < st; k++)
                if (strip[y * st + k] != GUARD) { CHECK(0, "stride padding written"); return; }
            memcpy(&s_fb[(r.y + y) * N + r.x], &strip[y * st], (size_t)r.w * 2);
        }
    }
}

static int differ(const uint16_t *a, const uint16_t *b)
{
    int n = 0;
    for (int i = 0; i < N * N; i++) n += a[i] != b[i];
    return n;
}

/* An orbit's area repaints the comet, now and a step before, and leaves the sky around it. */
static void test_orbit_spans(void)
{
    static const int MS[] = {16, 21, 28, 33, 60};
    for (int k = 0; k < 5; k++) {
        static comet_t c;
        comet_dirty_t d;
        comet_init(&c, k & 1 ? NULL : s_cache, k & 1 ? 0 : s_cache_bytes, 0);
        comet_pose_t p = pose(BOT_WORKING);
        p.fine = true;
        long box = 0, drawn = 0, most = 0, areas = 0, bad = 0;
        int steps = 8000 / MS[k];
        comet_update(&c, &p, 0, &d);
        full(&c, s_fb);
        for (int f = 1; f <= steps; f++) {
            p.mood = f % 97 > 90 ? BOT_IDLE : BOT_WORKING;
            p.text = f / 50 & 1;
            comet_update(&c, &p, f * MS[k] * 1e-3, &d);
            long now = 0;
            for (int i = 0; i < d.n; i++) {
                if (!d.r[i].orbit) continue;
                for (int j = 0; j < N * N; j++) s_was[j] = GUARD;
                comet_draw(&c, &(comet_dst_t){s_was, N, {0, 0, N, N, false}}, &d.r[i]);
                for (int j = 0; j < N * N; j++) now += s_was[j] != GUARD;
                box += d.r[i].w * d.r[i].h;
                areas++;
            }
            drawn += now;
            if (now > most) most = now;
            flush(&c, &d);
            full(&c, s_full);
            bad += differ(s_fb, s_full) > 0;
        }
        printf("orbit spans, steps of %d ms: %.0f areas, %ld px in them, %ld painted, %ld at most\n", MS[k], (double)areas / steps, box / steps, drawn / steps, most);
        p.fine = false;
        p.mood = BOT_WORKING;
        for (int f = 1; f < 9; f++) {
            comet_update(&c, &p, (steps + f) * MS[k] * 1e-3, &d);
            for (int i = 0; i < d.n; i++) CHECK(!d.r[i].orbit, "%d ms: LVGL's buffers do not hold the last step", MS[k]);
        }
        CHECK(!bad, "%d ms: %ld steps differ from a full redraw", MS[k], bad);
        CHECK(areas > 8 * steps, "%d ms: %ld orbit areas in %d steps", MS[k], areas, steps);
        CHECK(most <= 15000 && drawn * 20 <= box * 14, "%d ms: %ld px painted at most, %ld of %ld", MS[k], most, drawn, box);
    }
}

static void test_sequences(void)
{
    static const int FPS[] = {60, 50, 45, 40};
    for (int k = 0; k < 4; k++) {
        static comet_t c;
        s_rng = 77;
        comet_init(&c, k & 1 ? NULL : s_cache, k & 1 ? 0 : s_cache_bytes, 100);
        comet_pose_t p = pose(BOT_WORKING);
        double t = 100, push_at = -9, blink_at = -9, lids_at = -9;
        int bad = 0, worst = 0;
        for (int f = 0; f < 1500; f++) {
            t += 1.0 / FPS[k];
            if (rnd(200) == 0) t += rnd(5000) / 100.0;
            if (rnd(45) == 0) {
                bool alert = rnd(6) == 0;
                p = pose((bot_mood_t)rnd(6));
                p.alert = alert;
                if (rnd(5) == 0) p.text = !p.text;
                if (rnd(5) == 0) p.eyes = (comet_eyes_t)rnd(4);
            }
            if (rnd(40) == 0) p.gaze_on = !p.gaze_on;
            p.arriving = p.gaze_on && t - lids_at < 0.35;
            if (rnd(9) == 0) { p.gaze_x = (float)rnd(201) / 100 - 1; p.gaze_y = (float)rnd(201) / 100 - 1; }
            if (rnd(60) == 0) push_at = t;
            if (rnd(50) == 0) blink_at = t;
            if (rnd(150) == 0) lids_at = t;
            if (rnd(300) == 0) comet_invalidate(&c);
            p.push = comet_push(t - push_at);
            p.fine = f / 90 & 1;
            double b = (t - blink_at) / 0.25;
            p.shut_l = p.shut_r = b < 1 ? (float)sin(3.14159265 * b) : 0;
            if (b < 1 && f % 3 == 0) p.shut_r *= 0.5f;
            p.lids = t - lids_at < 0.42 ? (float)(1 - (t - lids_at) / 0.42) : 0;
            comet_dirty_t d;
            comet_update(&c, &p, t, &d);
            flush(&c, &d);
            full(&c, s_full);
            int n = differ(s_fb, s_full);
            if (n) bad++;
            if (n > worst) worst = n;
        }
        CHECK(!bad, "%d fps: %d frames stale, worst %d px", FPS[k], bad, worst);
        printf("comet sequence %d fps: 1500 frames, %d stale\n", FPS[k], bad);
    }
}

static void test_orbit(void)
{
    static comet_t c;
    comet_dirty_t d;
    comet_pose_t p = pose(BOT_WORKING);
    float deg = -1;
    comet_init(&c, NULL, 0, 5);
    comet_update(&c, &p, 5, &d);
    CHECK(!comet_head_deg(&c, &deg), "a comet at age 0");
    comet_update(&c, &p, 5 + 1e-3 + 0.05, &d);
    CHECK(comet_head_deg(&c, &deg) && fabsf(deg - 5.1f) < 0.1f, "starts at %.2f", deg);
    comet_update(&c, &p, 5.9, &d);
    CHECK(comet_head_deg(&c, &deg) && fabsf(deg - 90) < 0.1f, "quarter lap at %.2f", deg);
    full(&c, s_full);
    uint16_t h = s_full[CM_C * N + CM_C + 210];
    CHECK((h >> 11) > 28 && (h & 31) > 24, "no head at 3 o'clock: %04x", h);
    CHECK(c.scene.gx > 60 && c.scene.gy < 0, "the eyes trail the head: %d %d", c.scene.gx, c.scene.gy);
    comet_update(&c, &p, 5 + 3.6 - 0.001, &d);
    comet_head_deg(&c, &deg);
    CHECK(deg > 359.8f, "before the wrap %.2f", deg);
    comet_update(&c, &p, 5 + 3.6 + 0.01, &d);
    comet_head_deg(&c, &deg);
    CHECK(deg < 1.1f, "after the wrap %.2f", deg);
    comet_update(&c, &p, 5 + 3.6 * 1000 + 0.9, &d);
    comet_head_deg(&c, &deg);
    CHECK(fabsf(deg - 90) < 0.1f, "a long jump keeps the phase: %.2f", deg);
    comet_pose_t w = pose(BOT_WAITING);
    comet_update(&c, &w, 4000, &d);
    CHECK(!comet_head_deg(&c, &deg), "waiting has a comet");
    comet_update(&c, &p, 4010, &d);
    comet_update(&c, &p, 4010.9, &d);
    comet_head_deg(&c, &deg);
    CHECK(fabsf(deg - 90) < 0.1f, "work again starts at 12 o'clock: %.2f", deg);
}

static void test_rates(void)
{
    static const int FPS[] = {60, 50, 45, 40};
    static comet_t c[4];
    static uint16_t first[N * N];
    for (int k = 0; k < 4; k++) {
        comet_dirty_t d;
        comet_pose_t p = pose(BOT_WAITING);
        comet_init(&c[k], NULL, 0, 0);
        for (int f = 1; f <= 2 * FPS[k]; f++) comet_update(&c[k], &p, (double)f / FPS[k], &d);
        p = pose(BOT_WORKING);
        for (int f = 0; f <= 5 * FPS[k]; f++) comet_update(&c[k], &p, 2 + (double)f / FPS[k], &d);
        full(&c[k], k ? s_full : first);
        CHECK(!k || abs(c[k].scene.q - c[0].scene.q) <= 1, "%d fps phase", FPS[k]);
        c[k].scene.q = c[0].scene.q;
        full(&c[k], k ? s_full : first);
        CHECK(!k || !differ(first, s_full), "%d fps shows another face than 60 after the same time", FPS[k]);
    }
}

static void test_leaving(void)
{
    static comet_t c;
    for (int m = 0; m < 7; m++) {
        if (m == BOT_WORKING) continue;
        for (int step = 0; step < 24; step++) {
            comet_dirty_t d;
            comet_pose_t p = pose(BOT_WORKING);
            comet_init(&c, NULL, 0, 0);
            comet_update(&c, &p, 0, &d);
            comet_update(&c, &p, 0.3 + step * 0.15, &d);
            full(&c, s_fb);
            if (m == 6) p.alert = true;
            else p = pose((bot_mood_t)m);
            comet_update(&c, &p, 0.32 + step * 0.15, &d);
            flush(&c, &d);
            sky_only(&c);
            int left = 0;
            for (int y = 0; y < N; y++)
                for (int x = 0; x < N; x++)
                    if (hypot(x + 0.5 - CM_C, y + 0.5 - CM_C) > 150 && s_fb[y * N + x] != s_sky[y * N + x]) left++;
            CHECK(!left, "to %s at step %d leaves %d px", m == 6 ? "alert" : MOOD[m], step, left);
        }
    }
}

static int touched(comet_rect_t r)
{
    int n = 0;
    for (int y = r.y; y < r.y + r.h; y++)
        for (int x = r.x; x < r.x + r.w; x++) n += s_full[y * N + x] != s_sky[y * N + x];
    return n;
}

static void test_text_clear(void)
{
    static comet_t c;
    comet_dirty_t d;
    int bad = 0;
    for (int m = 0; m < 7; m++) {
        for (int i = 0; i < 90; i++) {
            comet_pose_t p = {.mood = (bot_mood_t)(m == 6 ? BOT_WORKING : m), .text = true, .alert = m == 6, .gaze_on = i & 1};
            p.gaze_x = (float)(i / 2 % 3 - 1);
            p.gaze_y = (float)(i / 6 % 3 - 1);
            p.push = i % 5 == 4 ? 1 : 0;
            p.eyes = (comet_eyes_t)(i % 7 < 4 ? i % 7 : 0);
            comet_init(&c, NULL, 0, 0);
            comet_update(&c, &p, 0, &d);
            comet_update(&c, &p, 0.25 + i * 0.04, &d);
            full(&c, s_full);
            sky_only(&c);
            bad += touched(COMET_TEXT_TOP) + touched(COMET_TEXT_BOTTOM);
            for (int s = 0; s < COMET_STARS; s++)
                if (cm_star_shown(&c, s, true)) bad += c.star_y[s] + CM_C + 3 > COMET_TEXT_TOP.y;
        }
    }
    CHECK(!bad, "%d px drawn in the text boxes", bad);
}

/* The pose for text comes and goes behind shut lids: with fine areas only what changes is listed, not its 370 x 318 box. */
static void test_pose_areas(void)
{
    static comet_t c;
    comet_dirty_t d;
    int most = 0, most_n = 0, wide = 0, stale = 0, flips = 0, hides = 0;
    for (int k = 0; k < 6 * 6 * 2 * 9 * 3; k++) {
        const int from = k % 6, to = k / 6 % 6, look = k / 72 % 9;
        comet_pose_t p = pose((bot_mood_t)from);
        p.fine = p.gaze_on = true;
        p.text = k / 36 & 1;
        p.gaze_x = (float)(look % 3 - 1);
        p.gaze_y = (float)(look / 3 - 1);
        comet_init(&c, s_cache, s_cache_bytes, 0);
        comet_update(&c, &p, 0, &d);
        p.lids = 0.75f;
        comet_update(&c, &p, 0.3 + 0.4 * (k / 648), &d);
        full(&c, s_fb);
        p.mood = (bot_mood_t)to;
        p.text = !p.text;
        p.lids = 0.92f;
        comet_update(&c, &p, 0.32 + 0.4 * (k / 648), &d);
        flips++;
        int px = dirty_px(&d);
        if (from != BOT_WORKING && px > most) most = px;
        if (px > wide) wide = px;
        if (d.n > most_n) most_n = d.n;
        flush(&c, &d);
        full(&c, s_full);
        stale += differ(s_fb, s_full) > 0;
    }
    for (int i = 0; i < COMET_STARS; i++) hides += !cm_star_shown(&c, i, true);
    printf("comet pose for text: %d changes, at most %d areas and %d px, %d with the comet leaving\n", flips, most_n, most, wide);
    CHECK(!stale, "%d of %d pose changes leave old pixels", stale, flips);
    CHECK(hides == 14, "text hides %d stars", hides);
    CHECK(most_n <= COMET_MAX_RECTS && most <= 17000 && wide <= 38000, "a pose change lists %d areas, %d px, %d with the comet", most_n, most, wide);
}

static void test_arrival_gaze(void)
{
    static comet_t c;
    comet_dirty_t d;
    comet_pose_t p = pose(BOT_WORKING);
    comet_init(&c, NULL, 0, 0);
    comet_update(&c, &p, 0, &d);
    comet_update(&c, &p, 2.7, &d);
    p.arriving = true;
    comet_update(&c, &p, 2.71, &d);
    CHECK(c.scene.gx < -60, "arriving without a gaze changes nothing: %d", c.scene.gx);
    p.gaze_on = true;
    p.gaze_x = 0.5f;
    p.gaze_y = -1;
    for (int f = 1; f <= 20; f++) {
        comet_update(&c, &p, 2.71 + f / 60.0, &d);
        CHECK(c.scene.gx == 44 && c.scene.gy == -88, "arrival frame %d holds the gaze: %d %d", f, c.scene.gx, c.scene.gy);
    }
    p.arriving = p.gaze_on = false;
    comet_update(&c, &p, 3.3, &d);
    CHECK(c.scene.gx < 0, "and follows the comet again after it: %d", c.scene.gx);
}

static void test_gaze(void)
{
    static comet_t c;
    comet_dirty_t d;
    comet_pose_t p = pose(BOT_WORKING);
    comet_init(&c, NULL, 0, 0);
    comet_update(&c, &p, 0, &d);
    comet_update(&c, &p, 1.8, &d);
    CHECK(c.scene.gy > 60, "at 6 o'clock the eyes look down: %d", c.scene.gy);
    p.gaze_on = true;
    p.gaze_x = -0.5f;
    p.gaze_y = -1;
    comet_update(&c, &p, 1.88, &d);
    CHECK(c.scene.gy < 60 && c.scene.gy > -88, "the gaze glides over: %d", c.scene.gy);
    comet_update(&c, &p, 2.0, &d);
    CHECK(c.scene.gx == -44 && c.scene.gy == -88, "an explicit gaze wins: %d %d", c.scene.gx, c.scene.gy);
    p.gaze_on = false;
    comet_update(&c, &p, 2.7, &d);
    CHECK(c.scene.gx < -60, "at 9 o'clock it follows again: %d", c.scene.gx);
    p.eyes = COMET_EYES_OPEN;
    int hold = 0;
    for (int f = 0; f < 60; f++) {
        comet_update(&c, &p, 3.0 + f * 0.1, &d);
        hold += c.scene.gx != -44 || c.scene.gy != -88;
    }
    CHECK(!hold, "a scripted costume keeps its gaze, %d frames moved", hold);
    p.eyes = COMET_EYES_AUTO;
    p.shut_l = 1;
    comet_update(&c, &p, 10, &d);
    CHECK(c.scene.shape[0] == CM_SHUT_LINE && c.scene.shape[1] == CM_OPEN, "a wink shuts one eye");
    p.lids = 1;
    comet_update(&c, &p, 10.1, &d);
    CHECK(c.scene.shape[1] == CM_SHUT_LINE, "arrival lids shut both");
    p.lids = 0;
    p.shut_l = 0;
    p.push = comet_push(0.37);
    comet_update(&c, &p, 10.2, &d);
    CHECK(c.scene.shape[0] == CM_HAPPY && comet_head_deg(&c, NULL), "a push smiles and the comet flies on");
    p.push = 0;
    p.alert = true;
    comet_update(&c, &p, 10.3, &d);
    comet_update(&c, &p, 11, &d);
    CHECK(!c.scene.comet && !c.scene.gx && !c.scene.gy && c.scene.shape[0] == CM_OPEN, "an alert looks at the viewer");
    CHECK(comet_push(-1) == 0 && comet_push(0) == 0 && comet_push(COMET_PUSH_S) == 0 && comet_push(NAN) == 0 && comet_push(0.37) > 0.99f, "push bounds");
}

static void test_alert_at_once(void)
{
    static comet_t c;
    comet_dirty_t d;
    comet_pose_t p = pose(BOT_WORKING);
    comet_init(&c, NULL, 0, 0);
    comet_update(&c, &p, 0, &d);
    comet_update(&c, &p, 0.9, &d);
    p.alert = true;
    comet_update(&c, &p, 0.916, &d);
    CHECK(!c.scene.comet && !c.scene.gx && !c.scene.gy, "the first alert frame looks aside: %d %d", c.scene.gx, c.scene.gy);
}

static void test_expressions(void)
{
    static uint16_t shot[7][N * N];
    static comet_t c;
    for (int m = 0; m < 7; m++) {
        comet_dirty_t d;
        comet_pose_t p = {.mood = (bot_mood_t)(m == 6 ? BOT_DONE : m), .text = true, .alert = m == 6, .gaze_on = true};
        comet_init(&c, NULL, 0, 0);
        comet_update(&c, &p, 0, &d);
        comet_update(&c, &p, 1, &d);
        full(&c, shot[m]);
    }
    for (int a = 0; a < 6; a++)
        for (int b = a + 1; b < 6; b++) {
            if (a == BOT_IDLE && b == BOT_WAITING) continue;
            CHECK(differ(shot[a], shot[b]) > 1500, "%s and %s look alike with the same gaze", MOOD[a], MOOD[b]);
        }
}

static void test_clips(void)
{
    static comet_t c;
    static uint16_t buf[600 * 600];
    comet_dirty_t d;
    comet_pose_t p = pose(BOT_WORKING);
    comet_init(&c, NULL, 0, 0);
    comet_update(&c, &p, 0, &d);
    comet_update(&c, &p, 1.3, &d);
    full(&c, s_full);
    for (int k = 0; k < 400; k++) {
        comet_rect_t at = {(int)rnd(560) - 80, (int)rnd(560) - 80, 1 + (int)rnd(300), 1 + (int)rnd(200), false};
        comet_rect_t clip = {(int)rnd(560) - 80, (int)rnd(560) - 80, (int)rnd(300), (int)rnd(300), false};
        int st = at.w + (int)rnd(40), bad = 0;
        for (int i = 0; i < st * (at.h + 1); i++) buf[i] = GUARD;
        comet_draw(&c, &(comet_dst_t){buf, st, at}, k % 3 ? &clip : NULL);
        for (int i = 0; i < st * (at.h + 1); i++) {
            int bx = i % st, by = i / st, x = at.x + bx, y = at.y + by;
            bool in = bx < at.w && by < at.h && x >= 0 && y >= 0 && x < N && y < N;
            if (k % 3) in = in && x >= clip.x && y >= clip.y && x < clip.x + clip.w && y < clip.y + clip.h;
            bad += buf[i] != (in ? s_full[y * N + x] : GUARD);
        }
        CHECK(!bad, "clip %d: %d px", k, bad);
    }
    uint16_t one = GUARD;
    comet_draw(&c, &(comet_dst_t){&one, 1, {0, 0, 2, 1, false}}, NULL);
    comet_draw(&c, &(comet_dst_t){&one, 1, {N, 0, 1, 1, false}}, NULL);
    comet_draw(&c, &(comet_dst_t){&one, 1, {0, 0, 1, 0, false}}, NULL);
    comet_draw(&c, &(comet_dst_t){&one, 1, {0, 0, 1, 1, false}}, &(comet_rect_t){0, 0, 0, 1, false});
    comet_draw(&c, &(comet_dst_t){&one, 1, {0, 0, 1, 1, false}}, &(comet_rect_t){INT16_MIN, 0, INT16_MAX, 1, false});
    comet_draw(&c, &(comet_dst_t){&one, 1, {0, 0, 1, 1, false}}, &(comet_rect_t){INT16_MAX, 0, INT16_MAX, 1, false});
    CHECK(one == GUARD, "an empty or bad destination is written");
}

static void test_refusals(void)
{
    static comet_t c;
    comet_dirty_t d = {.n = 3};
    comet_pose_t p = pose(BOT_WORKING);
    uint16_t px = GUARD;
    CHECK(!comet_init(NULL, NULL, 0, 0), "init without memory");
    comet_update(NULL, &p, 0, &d);
    CHECK(d.n == 0, "update without memory");
    comet_draw(NULL, &(comet_dst_t){&px, 1, {0, 0, 1, 1, false}}, NULL);
    comet_invalidate(NULL);
    CHECK(!comet_head_deg(NULL, NULL), "head without memory");
    memset(&c, 0, sizeof c);
    comet_update(&c, &p, 0, &d);
    comet_draw(&c, &(comet_dst_t){&px, 1, {0, 0, 1, 1, false}}, NULL);
    CHECK(d.n == 0 && px == GUARD, "an uninitialised face draws");
    comet_init(&c, NULL, 0, NAN);
    comet_update(&c, &p, 7, &d);
    CHECK(d.n == 1 && d.r[0].w == N && d.r[0].h == N, "the first update is the whole face");
    comet_update(&c, NULL, 8, &d);
    CHECK(d.n == 0, "no pose");
    comet_update(&c, &p, 8, NULL);
    comet_draw(&c, NULL, NULL);
    comet_draw(&c, &(comet_dst_t){NULL, 9, {0, 0, 9, 9, false}}, NULL);
    comet_update(&c, &p, 8, &d);
    comet_scene_t s = c.scene;
    comet_update(&c, &p, 2, &d);
    CHECK(d.n == 0 && !memcmp(&s, &c.scene, sizeof s), "time runs back");
    comet_update(&c, &p, NAN, &d);
    CHECK(d.n == 0, "no time");
    p.gaze_on = true;
    p.gaze_x = NAN;
    p.gaze_y = 1e9f;
    p.shut_l = NAN;
    p.shut_r = -4;
    p.lids = -INFINITY;
    p.push = NAN;
    comet_update(&c, &p, 9, &d);
    CHECK(c.scene.gx == 0 && c.scene.gy == 88 && c.scene.shut[0] == 0 && c.scene.shut[1] == 0, "wild inputs: %d %d", c.scene.gx, c.scene.gy);
}

static void test_shortcuts(void)
{
    double root = 0;
    for (float v = 1e-6f; v < 1e6f; v *= 1.013f) root = fmax(root, fabs(cm_rsqrt(v) * sqrt(v) - 1));
    CHECK(root < 5e-6, "root off by %g", root);
    for (int i = -4000; i <= 4000; i++) {
        float v = (float)i / 16;
        CHECK(cm_floor(v) == (int)floorf(v) && cm_ceil(v) == (int)ceilf(v), "rounding %f", v);
    }
    int ink = 0, disc = 0, oval = 0, star = 0;
    for (int i = 0; i < 200000; i++) {
        uint16_t was = (uint16_t)rnd(65536), a = was, b = was;
        ink_t k = {(uint16_t)rnd(7937), (uint16_t)rnd(16129), (uint16_t)rnd(7937)};
        int alpha = 1 + (int)rnd(255), x = (int)rnd(4), y = (int)rnd(4);
        comet_stamp_t st = stamp(k.r, k.g, k.b, alpha, 0);
        uint32_t th[4];
        dither_row(th, y);
        blend(&a, k, alpha, x, y);
        lay(&b, st.rb, st.g, 256u - st.a, th[x]);
        ink += a != b;
        uint16_t px[4];
        solid_row(px, k, y);
        a = was;
        blend(&a, k, 256, x, y);
        ink += a != px[x];
        float dx = (float)rnd(8000) / 100 - 40, dy = (float)rnd(14000) / 100 - 70, h = 4 + (float)rnd(620) / 10;
        disc += abs(disc_cover(dx * dx + dy * dy, 20) - cover(20 - hypotf(dx, dy))) > 1;
        float ia = 1 / (36.0f * 36), ib = 1 / (h * h), f = 1 - dx * dx * ia - dy * dy * ib;
        int want = cover(f / (2 * sqrtf(dx * ia * dx * ia + dy * ib * dy * ib) + 1e-9f));
        oval += abs(oval_cover(dx, dy, ia, ib) - want) > 1;
        float u = fabsf(dx / 32), v = fabsf(dy / 56), size = 4 + (float)rnd(180) / 10;
        if (u + v > 1.2f) continue;
        float w1 = (1 - u - v) * 1.25f, w2 = u - 0.1f * w1, w0 = v - 0.1f * w1, g = w1 * w1 - 4 * w0 * w2;
        float gx = -2.5f * w1 - 4 * (0.125f * w2 + 1.125f * w0), gy = -2.5f * w1 - 4 * (1.125f * w2 + 0.125f * w0), d = g * size / (sqrtf(gx * gx + gy * gy) + 1e-6f);
        want = cover(d) + cover(d + 2 * size * fminf(u, v)) - 256;
        star += abs(star_cover(dx / 32, dy / 56, size) - (want > 0 ? want : 0)) > 2;
    }
    CHECK(!ink, "%d packed blends differ from blend()", ink);
    CHECK(!disc && !oval && !star, "coverage off: %d discs, %d ovals, %d stars", disc, oval, star);
}

/* The shortcuts in drawing stars and the ring rest on these two bounds. */
static void test_bounds(void)
{
    double steep = 0;
    for (double x = 0; x <= STAR_REACH + 1e-6; x += 0.01)
        for (double y = 0; x + y <= STAR_REACH + 1e-6; y += 0.01) {
            double w1 = (1 - x - y) * 1.25, w2 = x - 0.1 * w1, w0 = y - 0.1 * w1;
            steep = fmax(steep, hypot(-2.5 * w1 - 4 * (0.125 * w2 + 1.125 * w0), -2.5 * w1 - 4 * (1.125 * w2 + 0.125 * w0)));
        }
    CHECK(steep / 2 < STAR_FAR - 0.02, "a star's gradient reaches %.3f", steep);
    static comet_t c;
    int row = 0;
    comet_init(&c, NULL, 0, 0);
    for (int iy = 0; iy < CM_C; iy++) row = row > c.ring_at[iy + 1] - c.ring_at[iy] ? row : c.ring_at[iy + 1] - c.ring_at[iy];
    CHECK(row <= RING_ROW, "a ring row has %d px", row);
    printf("a star's gradient is %.2f at most, a ring row %d px\n", steep, row);
}

static void test_cache(void)
{
    static comet_t a, b, c;
    comet_dirty_t d;
    comet_init(&a, s_cache, s_cache_bytes, 0);
    comet_init(&b, NULL, s_cache_bytes, 0);
    comet_init(&c, s_cache, s_cache_bytes - 1, 0);
    CHECK(a.sky_px && a.ring && !b.sky_px && !b.ring && !c.sky_px && !c.ring, "cache use");
    CHECK((const uint8_t *)(a.ring + a.ring_at[CM_C]) == (const uint8_t *)s_cache + s_cache_bytes, "the cache size is not what the tables fill");
    for (int i = 0; i < 48; i++) {
        comet_pose_t p = pose((bot_mood_t)(i % 4 ? BOT_WORKING : i / 4 % 6));
        double t = i < 8 ? 0.03 * i : 0.171 * i;
        comet_update(&a, &p, t, &d);
        comet_update(&b, &p, t, &d);
        comet_update(&c, &p, t, &d);
        full(&a, s_full);
        full(&b, s_fb);
        CHECK(!differ(s_full, s_fb), "case %d differs without the cache", i);
        full(&c, s_fb);
        CHECK(!differ(s_full, s_fb), "case %d differs with a short cache", i);
    }
}

static void test_raster(void)
{
    static const curve_t C[] = {{34, 94, 7, -42, 7, 8}, {33, 90, 6, -4, -14, 7.5f}, {35, 95, 0, 12, 0, 5}, {34.5f, 94.5f, 3.5f, -15, 3.5f, 6.5f}};
    double worst = 0, turn = 0;
    for (int k = 0; k < 4; k++)
        for (float y = -30; y <= 20; y += 0.7f)
            for (float x = 20; x <= 110; x += 0.7f) {
                double best = 1e9;
                for (int i = 0; i <= 2000; i++) {
                    double t = i / 2000.0, dx = C[k].x0 + (C[k].x1 - C[k].x0) * t - x;
                    double dy = (1 - t) * (1 - t) * C[k].y0 + 2 * t * (1 - t) * C[k].ym + t * t * C[k].y1 - y;
                    best = fmin(best, dx * dx + dy * dy);
                }
                best = sqrt(best);
                if (best < C[k].hw + 1) worst = fmax(worst, fabs(best - curve_dist(&C[k], x, y)));
            }
    CHECK(worst < 0.05, "curve distance off by %.3f px", worst);
    for (int iy = 0; iy < CM_C; iy++)
        for (int ix = 0; ix < CM_C; ix++) {
            double r = hypot(ix + 0.5, iy + 0.5), a = atan2(ix + 0.5, iy + 0.5) * TURN / (2 * 3.141592653589793);
            if (r < RING_IN || r >= RING_OUT) continue;
            comet_polar_t p = ring_polar(ix, iy);
            turn = fmax(turn, fmax(fabs(a - p.angle), fabs(fabs(r - CM_ORBIT_R) * 256 - p.off)));
        }
    CHECK(turn < 0.7, "a ring pixel is off by %.3f units", turn);
    int bad = 0;
    for (int v = 0; v < 65536; v += 7) {
        for (int i = 0; i < 16; i++) {
            uint16_t a = (uint16_t)v, b = (uint16_t)v;
            blend(&a, INK(0xFFFFFF), 0, i & 3, i >> 2);
            blend(&b, INK(0xFFFFFF), 256, i & 3, i >> 2);
            bad += a != v || b != 0xFFFF;
        }
    }
    CHECK(!bad, "blend ends");
}

static double cpu_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
}

static void measure(const char *name, comet_pose_t p, int fps)
{
    static comet_t c;
    comet_dirty_t d;
    comet_init(&c, s_cache, s_cache_bytes, 0);
    comet_update(&c, &p, 0, &d);
    for (int f = 1; f <= fps; f++) comet_update(&c, &p, (double)f / fps, &d);
    full(&c, s_fb);
    int frames = 4 * fps * 9 / 10, drawn = 0, rects = 0, max_rects = 0, max_px = 0, max_real = 0;
    long px = 0, real = 0;
    double us = 0, worst = 0;
    for (int f = 1; f <= frames; f++) {
        memcpy(s_was, s_fb, sizeof s_was);
        double at = cpu_us();
        comet_update(&c, &p, 1 + (double)f / fps, &d);
        for (int i = 0; i < d.n; i++) comet_draw(&c, &(comet_dst_t){s_fb, N, {0, 0, N, N, false}}, &d.r[i]);
        at = cpu_us() - at;
        us += at;
        worst = fmax(worst, at);
        int n = dirty_px(&d), r = differ(s_was, s_fb);
        drawn += d.n > 0;
        rects += d.n;
        px += n;
        real += r;
        if (d.n > max_rects) max_rects = d.n;
        if (n > max_px) max_px = n;
        if (r > max_real) max_real = r;
    }
    printf("| %s | %d | %d%% | %.1f / %d | %ld / %d | %ld / %d | %.0f / %.0f |\n", name, fps, 100 * drawn / frames, (double)rects / frames, max_rects,
           px / frames, max_px, real / frames, max_real, us / frames, worst);
    CHECK(max_px < 80000, "%s at %d fps repaints %d px in one frame", name, fps, max_px);
    CHECK(max_rects <= 4 && rects <= 3 * frames, "%s at %d fps sends %d rects, %.1f a frame", name, fps, max_rects, (double)rects / frames);
}

static void test_cost(void)
{
    static const int FPS[] = {60, 50, 45, 40};
    printf("sizeof(comet_t) %zu, comet_dirty_t %zu\n", sizeof(comet_t), sizeof(comet_dirty_t));
    printf("| case | fps | frames drawn | rects mean / max | dirty px mean / max | changed px mean / max | host us mean / max |\n|---|---|---|---|---|---|---|\n");
    for (int k = 0; k < 4; k++) measure("working, eyes follow", pose(BOT_WORKING), FPS[k]);
    comet_pose_t p = pose(BOT_WORKING);
    p.gaze_on = true;
    measure("working, gaze held", p, 60);
    measure("idle, own drift", pose(BOT_IDLE), 60);
    p = pose(BOT_IDLE);
    p.gaze_on = true;
    measure("idle, gaze held", p, 60);
    measure("waiting", pose(BOT_WAITING), 60);
    measure("done", pose(BOT_DONE), 60);
    measure("error", pose(BOT_ERROR), 60);
    measure("sleepy", pose(BOT_SLEEPY), 60);
    p = pose(BOT_WAITING);
    p.alert = true;
    measure("alert", p, 60);
    static comet_t c;
    double at = cpu_us();
    for (int i = 0; i < 50; i++) comet_init(&c, NULL, 0, i);
    printf("init %.0f us", (cpu_us() - at) / 50);
    comet_dirty_t d;
    p = pose(BOT_WORKING);
    comet_update(&c, &p, 60, &d);
    comet_update(&c, &p, 61, &d);
    at = cpu_us();
    for (int i = 0; i < 50; i++) full(&c, s_full);
    printf(", full draw %.0f us (host)\n", (cpu_us() - at) / 50);
}

int main(void)
{
    s_cache_bytes = comet_cache_bytes();
    s_cache = malloc(s_cache_bytes);
    if (!s_cache) return 1;
    printf("cache %zu bytes\n", s_cache_bytes);
    test_shortcuts();
    test_bounds();
    test_cache();
    test_raster();
    test_orbit();
    test_rates();
    test_leaving();
    test_text_clear();
    test_pose_areas();
    test_gaze();
    test_arrival_gaze();
    test_alert_at_once();
    test_expressions();
    test_clips();
    test_refusals();
    test_orbit_spans();
    test_sequences();
    test_cost();
    free(s_cache);
    printf(failures ? "comet: %d failures\n" : "comet: ok\n", failures);
    return failures != 0;
}
