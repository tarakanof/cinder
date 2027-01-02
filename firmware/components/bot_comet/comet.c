#include "comet.h"

#include <math.h>
#include <string.h>

#include "comet_priv.h"

#define FADE_S 0.24
#define FOLLOW_S 0.16
#define EYE_LAG 0.12f
#define EYE_REACH 0.77f
#define EYE_STEPS 120
#define PUSH_ON 0.22f
#define STAR_SLOTS 15
#define ROWS 24
#define BANDS ((COMET_SIZE + ROWS - 1) / ROWS)
#define AREA_COST 16384
#define FINE_MAX 20
#define HIDES_MAX 14
#define AREA_MAX (472 * 60)
#define TRAIL_STEPS 50
#define EYES_X 104
#define EYES_GAP 24

_Static_assert(FINE_MAX + 4 + 1 + HIDES_MAX + 1 <= COMET_MAX_RECTS, "the orbit, both poses' eyes, the smile, the stars that text hides and one that twinkles");
_Static_assert(COMET_ORBIT_IN <= CM_ORBIT_R - CM_HALO_R - 1, "the comet's redrawn boxes stay outside COMET_ORBIT_IN");

static float unit(float v) { return v > 0 ? (v < 1 ? v : 1) : 0; }
static float signed_unit(float v) { return v > -1 ? (v < 1 ? v : 1) : (v <= -1 ? -1 : 0); }
static float smooth(float v) { v = unit(v); return v * v * (3 - 2 * v); }

float comet_push(double since_s)
{
    if (!(since_s > 0 && since_s < COMET_PUSH_S)) return 0;
    return sinf((float)(since_s / COMET_PUSH_S) * CM_TAU / 2);
}

bool comet_init(comet_t *c, void *cache, size_t cache_bytes, double now)
{
    if (!c) return false;
    memset(c, 0, sizeof *c);
    c->t = isfinite(now) ? now : 0;
    cm_tables(c, cache, cache_bytes);
    for (int i = 0; i < COMET_STARS; i++) {
        float u = (float)i * 2.399f, r = 145 + 33 * sinf(88.0f * (float)i);
        c->star_x[i] = r * cosf(u);
        c->star_y[i] = r * sinf(u);
        c->star[i] = (uint8_t)lroundf(256 * (0.55f + 0.35f * sinf((float)i)));
    }
    c->fresh = c->ready = true;
    return true;
}

void comet_invalidate(comet_t *c)
{
    if (c) c->fresh = true;
}

bool cm_star_shown(const comet_t *c, int i, bool text)
{
    const float x = c->star_x[i], y = c->star_y[i];
    return !text || (y < 0 && y * y > 0.0144f * (x * x + y * y));
}

float cm_eye_x(const comet_scene_t *s) { return s->gx * 22.0f / CM_LEVELS; }
float cm_eye_y(const comet_scene_t *s) { return (s->text ? -60 : 0) + s->gy * (s->text ? 8.0f : 24.0f) / CM_LEVELS; }
float cm_eye_h(const comet_scene_t *s, int eye) { return (s->text ? 43 : 62) * (1 - (float)s->shut[eye] / CM_SHUT) + 4; }

bool comet_head_deg(const comet_t *c, float *deg)
{
    if (!c || !c->ready || !c->scene.comet) return false;
    if (deg) *deg = c->scene.q * 360.0f / 65536;
    return true;
}

static float drift(double t, double rate) { return (float)sin(fmod(t * rate, 6.283185307179586)); }

static void step_gaze(comet_t *c, const comet_pose_t *p, bool orbit, float dt, comet_scene_t *s)
{
    if (orbit) {
        float a = (float)(s->q * EYE_STEPS / 65536) * CM_TAU / EYE_STEPS - EYE_LAG;
        c->orbit_x = EYE_REACH * sinf(a);
        c->orbit_y = -EYE_REACH * cosf(a);
    }
    if (p->alert || p->mood == BOT_SLEEPY) {
        c->base_x = c->base_y = 0;
    } else if (p->gaze_on) {
        c->base_x = signed_unit(p->gaze_x);
        c->base_y = signed_unit(p->gaze_y);
    } else if (p->mood == BOT_WAITING) {
        c->base_x = 0.28f;
        c->base_y = -0.48f;
    } else if (!orbit) {
        c->base_x = 0.36f * drift(c->t, 1.35);
        c->base_y = 0.18f * drift(c->t + 1.3962634, 1.125);
    }
    bool follow = orbit && !p->gaze_on && p->eyes == COMET_EYES_AUTO;
    c->follow = unit(c->follow + (follow ? dt : -dt) / (float)FOLLOW_S);
    if (p->alert || (p->arriving && p->gaze_on)) c->follow = 0;
    float k = smooth(c->follow);
    s->gx = (int8_t)lroundf(CM_LEVELS * (c->base_x + (c->orbit_x - c->base_x) * k));
    s->gy = (int8_t)lroundf(CM_LEVELS * (c->base_y + (c->orbit_y - c->base_y) * k));
}

static int eye_shape(const comet_pose_t *p)
{
    if (p->eyes == COMET_EYES_OPEN) return CM_OPEN;
    if (p->eyes == COMET_EYES_HAPPY) return CM_HAPPY;
    if (p->eyes == COMET_EYES_ANGRY) return CM_ANGRY;
    if (p->push > PUSH_ON) return CM_HAPPY;
    if (p->alert) return CM_OPEN;
    if (p->mood == BOT_DONE) return CM_HAPPY;
    if (p->mood == BOT_ERROR) return CM_ANGRY;
    return p->mood == BOT_SLEEPY ? CM_SHUT_LINE : CM_OPEN;
}

static void step_eyes(const comet_pose_t *p, comet_scene_t *s)
{
    int shape = eye_shape(p);
    float lids = unit(p->lids);
    for (int e = 0; e < 2; e++) {
        float shut = fmaxf(unit(e ? p->shut_r : p->shut_l), lids);
        if (shape == CM_SHUT_LINE) shut = 1;
        s->shut[e] = (uint8_t)lroundf(shut * CM_SHUT);
        s->shape[e] = (uint8_t)(shape == CM_OPEN && s->shut[e] > 0.92f * CM_SHUT ? CM_SHUT_LINE : shape);
    }
}

static void put(comet_dirty_t *d, float x0, float y0, float x1, float y1)
{
    int ax = cm_floor(x0 + CM_C) & ~1, ay = cm_floor(y0 + CM_C) & ~1;
    int bx = (cm_ceil(x1 + CM_C) + 1) & ~1, by = (cm_ceil(y1 + CM_C) + 1) & ~1;
    if (ax < 0) ax = 0;
    if (ay < 0) ay = 0;
    if (bx > COMET_SIZE) bx = COMET_SIZE;
    if (by > COMET_SIZE) by = COMET_SIZE;
    if (ax >= bx || ay >= by) return;
    if (d->n == COMET_MAX_RECTS) {
        d->n = 1;
        d->r[0] = (comet_rect_t){0, 0, COMET_SIZE, COMET_SIZE, false};
        return;
    }
    d->r[d->n++] = (comet_rect_t){(int16_t)ax, (int16_t)ay, (int16_t)(bx - ax), (int16_t)(by - ay), false};
}

typedef struct { float x0, y0, x1, y1; } span_t;

static float area(const span_t *s) { return (s->x1 - s->x0) * (s->y1 - s->y0); }

static float lower(float a, float b) { return a < b ? a : b; }
static float upper(float a, float b) { return a > b ? a : b; }

typedef struct { float lo, hi; span_t band[BANDS]; } cover_t;

static void cover_disc(cover_t *c, float x, float y, float r)
{
    int b = cm_floor((y - r + CM_C) * (1.0f / ROWS)), last = cm_floor((y + r + CM_C) * (1.0f / ROWS));
    if (b < 0) b = 0;
    if (last >= BANDS) last = BANDS - 1;
    for (; b <= last; b++) {
        float top = (float)(b * ROWS - CM_C), end = top + ROWS, dy = y < top ? top - y : y > end ? y - end : 0, in = r * r - dy * dy;
        if (in <= 0) continue;
        float hx = in * cm_rsqrt(in), x0 = upper(x - hx, c->lo), x1 = lower(x + hx, c->hi);
        if (x0 >= x1) continue;
        span_t *s = &c->band[b];
        s->x0 = lower(s->x0, x0);
        s->x1 = upper(s->x1, x1);
        s->y0 = lower(s->y0, upper(top, y - r));
        s->y1 = upper(s->y1, lower(end, y + r));
    }
}

static void cover_comet(cover_t *c, const comet_scene_t *s)
{
    if (!s->comet) return;
    const float tc = cosf(CM_SPAN / TRAIL_STEPS), ts = sinf(CM_SPAN / TRAIL_STEPS), sc = cosf(CM_STAR_STEP), ss = sinf(CM_STAR_STEP);
    float q = s->q * CM_TAU / 65536, hx = sinf(q), hy = -cosf(q), x = hx, y = hy;
    cover_disc(c, CM_ORBIT_R * hx, CM_ORBIT_R * hy, CM_HALO_R + 1);
    for (int i = 0; i <= TRAIL_STEPS; i++) {
        cover_disc(c, CM_ORBIT_R * x, CM_ORBIT_R * y, 9);
        float nx = x * tc + y * ts;
        y = y * tc - x * ts;
        x = nx;
    }
    x = hx;
    y = hy;
    for (int k = 1; k <= CM_STAR_N; k++) {
        float nx = x * sc + y * ss;
        y = y * sc - x * ss;
        x = nx;
        cover_disc(c, CM_STAR_R * x, CM_STAR_R * y, (float)(9 - k));
    }
}

static void put_bands(comet_dirty_t *d, const span_t band[BANDS])
{
    float best[BANDS + 1] = {0};
    uint8_t from[BANDS + 1] = {0};
    for (int end = 1; end <= BANDS; end++) {
        span_t run = band[end - 1];
        best[end] = best[end - 1];
        from[end] = (uint8_t)end;
        if (run.x0 > run.x1) continue;
        best[end] = 1e9f;
        for (int b = end - 1; b >= 0; b--) {
            const span_t *s = &band[b];
            if (s->x0 > s->x1) continue;
            run = (span_t){lower(run.x0, s->x0), s->y0, upper(run.x1, s->x1), run.y1};
            float px = area(&run), cost = best[b] + px + AREA_COST;
            if (px > AREA_MAX && b < end - 1) break;
            if (cost < best[end]) best[end] = cost, from[end] = (uint8_t)b;
        }
    }
    for (int end = BANDS; end > 0;) {
        int b = from[end];
        if (b == end) {
            end--;
            continue;
        }
        span_t run = band[b];
        for (int k = b + 1; k < end; k++) {
            const span_t *s = &band[k];
            if (s->x0 > s->x1) continue;
            run = (span_t){lower(run.x0, s->x0), run.y0, upper(run.x1, s->x1), s->y1};
        }
        put(d, run.x0, run.y0, run.x1, run.y1);
        end = b;
    }
}

static __attribute__((noinline)) bool put_side(comet_dirty_t *d, const comet_scene_t *was, const comet_scene_t *is, float lo, float hi, int most)
{
    cover_t c = {.lo = lo, .hi = hi};
    for (int b = 0; b < BANDS; b++) c.band[b] = (span_t){1e6f, 1e6f, -1e6f, -1e6f};
    cover_comet(&c, was);
    cover_comet(&c, is);
    if (!most) put_bands(d, c.band);
    for (int b = 0; b < BANDS && most; b++) {
        const span_t *s = &c.band[b];
        if (s->x0 > s->x1) continue;
        if (d->n >= most) return false;
        put(d, s->x0, s->y0, s->x1, s->y1);
    }
    return true;
}

static void put_comet(comet_dirty_t *d, const comet_scene_t *was, const comet_scene_t *is, bool fine)
{
    int n = d->n;
    if (fine && put_side(d, was, is, -1e6f, 0, FINE_MAX) && put_side(d, was, is, 0, 1e6f, FINE_MAX)) {
        for (; n < d->n; n++) d->r[n].orbit = true;
        return;
    }
    d->n = n;
    put_side(d, was, is, -1e6f, 1e6f, 0);
}

static span_t eyes_box(const comet_scene_t *s, float x0, float x1)
{
    float x = cm_eye_x(s), y = cm_eye_y(s), up = 0, down = 0;
    for (int e = 0; e < 2; e++) {
        bool open = s->shape[e] == CM_OPEN;
        float shut = s->shape[e] == CM_SHUT_LINE ? 1 : (float)s->shut[e] / CM_SHUT;
        up = fmaxf(up, open ? cm_eye_h(s, e) + 1.5f : 27 - 20 * shut);
        down = fmaxf(down, open ? cm_eye_h(s, e) + 1.5f : 17 - 4 * shut);
    }
    return (span_t){x + x0, y - up, x + x1, y + down};
}

static void put_eyes(comet_dirty_t *d, const comet_scene_t *was, const comet_scene_t *is, float x0, float x1)
{
    span_t a = eyes_box(was, x0, x1), b = eyes_box(is, x0, x1);
    put(d, fminf(a.x0, b.x0), fminf(a.y0, b.y0), fmaxf(a.x1, b.x1), fmaxf(a.y1, b.y1));
}

static void put_smile(comet_dirty_t *d, const comet_scene_t *was, const comet_scene_t *is)
{
    float x0 = fminf(cm_eye_x(was), cm_eye_x(is)), x1 = fmaxf(cm_eye_x(was), cm_eye_x(is));
    float y0 = fminf(cm_eye_y(was), cm_eye_y(is)), y1 = fmaxf(cm_eye_y(was), cm_eye_y(is));
    put(d, x0 - 64, y0 + 90, x1 + 64, y1 + 115);
}

static void put_star(comet_dirty_t *d, const comet_t *c, int i)
{
    const float r = CM_TWINKLE_R + 1;
    put(d, c->star_x[i] - r, c->star_y[i] - r, c->star_x[i] + r, c->star_y[i] + r);
}

static void put_pose(comet_dirty_t *d, const comet_t *c, const comet_scene_t *was, const comet_scene_t *is)
{
    const comet_scene_t *smiles = was->text ? is : was;
    for (int k = 0; k < 2; k++) {
        const comet_scene_t *s = k ? is : was;
        put_eyes(d, s, s, -EYES_X, -EYES_GAP);
        put_eyes(d, s, s, EYES_GAP, EYES_X);
    }
    put_smile(d, smiles, smiles);
    for (int i = 0; i < COMET_STARS; i++)
        if (!cm_star_shown(c, i, true)) put_star(d, c, i);
}

static void step_stars(comet_t *c, bool still, bool text, comet_dirty_t *out)
{
    int64_t slot = (int64_t)floor(c->t * STAR_SLOTS);
    if (slot == c->star_slot) return;
    c->star_slot = slot;
    if (still) return;
    int i = (int)(((slot * 11) % COMET_STARS + COMET_STARS) % COMET_STARS);
    uint8_t a = (uint8_t)lroundf(256 * (0.55f + 0.35f * drift((double)slot / STAR_SLOTS + i / 0.7, 0.7)));
    if (a == c->star[i]) return;
    c->star[i] = a;
    if (cm_star_shown(c, i, text)) put_star(out, c, i);
}

static bool eyes_same(const comet_scene_t *a, const comet_scene_t *b)
{
    return a->gx == b->gx && a->gy == b->gy && a->warm == b->warm && a->text == b->text &&
           !memcmp(a->shape, b->shape, sizeof a->shape) && !memcmp(a->shut, b->shut, sizeof a->shut);
}

void comet_update(comet_t *c, const comet_pose_t *p, double t, comet_dirty_t *out)
{
    if (out) out->n = 0;
    if (!c || !c->ready || !p || !out) return;
    if (!(isfinite(t) && t > c->t)) t = c->t;
    float dt = (float)(t - c->t);
    c->t = t;

    bool orbit = p->mood == BOT_WORKING && !p->alert;
    if (orbit && !c->orbiting) c->orbit_at = t;
    c->orbiting = orbit;

    comet_scene_t s = {.text = p->text || p->alert, .warm = p->mood == BOT_ERROR && !p->alert};
    if (orbit) {
        double age = (p->orbit_from > t ? p->orbit_from : t) - c->orbit_at;
        s.q = (uint16_t)((uint32_t)(fmod(age, COMET_LAP_S) / COMET_LAP_S * 65536) & 0xFFFF);
        s.comet = (uint8_t)lroundf(255 * smooth((float)(age / FADE_S)));
        if (!s.comet) s.q = 0;
    }
    step_gaze(c, p, orbit, dt, &s);
    step_eyes(p, &s);

    comet_scene_t was = c->scene;
    c->scene = s;
    c->was_comet = was.comet > 0;
    memcpy(c->was, c->head, sizeof c->was);
    for (int k = 0; s.comet && k <= CM_STAR_N; k++) {
        float a = s.q * CM_TAU / 65536 - CM_STAR_STEP * (float)k;
        c->head[k][0] = sinf(a);
        c->head[k][1] = -cosf(a);
    }
    step_stars(c, orbit || p->mood == BOT_SLEEPY, s.text, out);
    if (c->fresh) {
        c->fresh = false;
        out->n = 1;
        out->r[0] = (comet_rect_t){0, 0, COMET_SIZE, COMET_SIZE, false};
        return;
    }
    if (was.comet != s.comet || was.q != s.q) put_comet(out, &was, &s, p->fine);
    bool eyes = !eyes_same(&was, &s);
    if (was.text != s.text) {
        if (p->fine) put_pose(out, c, &was, &s);
        else put(out, -184, -132, 184, 184);
    } else if (eyes) {
        if (p->fine) {
            put_eyes(out, &was, &s, -EYES_X, -EYES_GAP);
            put_eyes(out, &was, &s, EYES_GAP, EYES_X);
        } else {
            put_eyes(out, &was, &s, -EYES_X, EYES_X);
        }
        if (!s.text && (was.gx != s.gx || was.gy != s.gy)) put_smile(out, &was, &s);
    }
}
