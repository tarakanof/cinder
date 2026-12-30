#include "bot_sol_priv.h"

#include <limits.h>
#include <math.h>
#include <string.h>

#define TAU 6.283185307179586
#define SECTOR_KNOTS (BOT_SOL_KNOTS / BOT_SOL_SECTORS)
#define QUARTER (BOT_SOL_KNOTS / 4)
#define POSE_S 0.3f
#define FACE_PART 0.6f
#define STALE_Q (SOL_Q / 4)

typedef struct {
    float energy, flare, crown, restless;
} mood_t;

static float unit(float v)
{
    return v > 0 ? (v < 1 ? v : 1) : 0;
}

static float axis(float v)
{
    return v > -1 ? (v < 1 ? v : 1) : (v <= -1 ? -1 : 0);
}

static float smooth(float v)
{
    v = unit(v);
    return v * v * (3 - 2 * v);
}

static float ease(float v, float to, float dt, float tau)
{
    v = to + (v - to) * expf(-dt / tau);
    return fabsf(v - to) < 0.003f ? to : v;
}

static float move(float v, float to, float step)
{
    return v < to ? fminf(to, v + step) : fmaxf(to, v - step);
}

static mood_t mood_of(bot_mood_t m, bool alert)
{
    if (alert) return (mood_t){ .energy = 0.12f };
    switch (m) {
    case BOT_WORKING: return (mood_t){ .energy = 0.8f };
    case BOT_WAITING: return (mood_t){ .energy = 0.32f, .flare = 1 };
    case BOT_DONE: return (mood_t){ .energy = 0.86f, .crown = 1 };
    case BOT_ERROR: return (mood_t){ .energy = 0.74f, .restless = 1 };
    case BOT_SLEEPY: return (mood_t){ .energy = 0.08f };
    default: return (mood_t){ .energy = 0.48f };
    }
}

static uint32_t mix(uint32_t a, uint32_t b, float k)
{
    uint32_t out = 0;
    for (int sh = 0; sh <= 16; sh += 8) {
        float x = (a >> sh) & 0xFF, y = (b >> sh) & 0xFF;
        out |= (uint32_t)(x + (y - x) * k + 0.5f) << sh;
    }
    return out;
}

static void paint_core(bot_sol_t *s)
{
    for (int y = 0; y < BOT_SOL_SIZE; y++) {
        float k = unit((y + 0.5f - SOL_C + 183) / 366);
        s->core[y] = s->night ? mix(0xFCAF6B, 0xC95345, k)
                     : k < 0.5f ? mix(0xFFF5A9, 0xFFCC50, 2 * k) : mix(0xFFCC50, 0xFF8636, 2 * k - 1);
    }
}

size_t bot_sol_cache_bytes(void)
{
    size_t n = 0;
    for (int iy = 0; iy < SOL_C; iy++) {
        float dy = iy + 0.5f;
        for (int ix = 0; ix < SOL_C; ix++) {
            float r2 = (ix + 0.5f) * (ix + 0.5f) + dy * dy;
            n += r2 >= SOL_R_INNER * SOL_R_INNER && r2 < SOL_R_OUTER * SOL_R_OUTER;
        }
    }
    return n * sizeof(bot_sol_polar_t);
}

void bot_sol_init(bot_sol_t *s, void *cache, size_t cache_bytes)
{
    memset(s, 0, sizeof *s);
    for (int k = 0; k < BOT_SOL_KNOTS + QUARTER; k++) s->sine[k] = sinf((float)(k % BOT_SOL_KNOTS * TAU / BOT_SOL_KNOTS));
    for (int iy = 0; iy < SOL_C; iy++) {
        float dy = iy + 0.5f;
        int x1 = 0, x2;
        while (x1 < SOL_C && (x1 + 0.5f) * (x1 + 0.5f) + dy * dy < SOL_R_INNER * SOL_R_INNER) x1++;
        for (x2 = x1; x2 < SOL_C && (x2 + 0.5f) * (x2 + 0.5f) + dy * dy < SOL_R_OUTER * SOL_R_OUTER;) x2++;
        s->polar_x[iy] = (uint8_t)x1;
        s->polar_off[iy + 1] = (uint16_t)(s->polar_off[iy] + x2 - x1);
    }
    if (cache && cache_bytes >= s->polar_off[SOL_C] * sizeof(bot_sol_polar_t)) {
        bot_sol_polar_t *p = cache;
        for (int iy = 0; iy < SOL_C; iy++) {
            int n = s->polar_off[iy + 1] - s->polar_off[iy];
            for (int i = 0; i < n; i++) *p++ = sol_polar(s->polar_x[iy] + i, iy);
        }
        s->polar = cache;
    }
}

static float phase(double t, double speed, float shift)
{
    return (float)fmod(t * speed, TAU) + shift;
}

/* c * sin(m * knot) + d * cos(m * knot), knot by knot. */
typedef struct {
    float c, d;
    int m, i;
} wave_t;

static inline float next(const float *sine, wave_t *w)
{
    float v = sine[w->i] * w->c + sine[w->i + QUARTER] * w->d;
    w->i += w->m;
    if (w->i >= BOT_SOL_KNOTS) w->i -= BOT_SOL_KNOTS;
    return v;
}

static inline int16_t radius_q(float r)
{
    return (int16_t)(r * SOL_Q + 0.5f);
}

static void want_contours(bot_sol_t *s, float push)
{
    double t = s->t;
    float e = s->energy, v = s->level, a = s->angle;
    float throb = 11 * s->flare * (1 + sinf(phase(t, 3, 0)));
    float bloom = phase(t, -2, -12 * a), spike = phase(t, 3, -13 * a), lobe = phase(t, 2, -3 * a);
    wave_t lobes = { .m = 3, .c = 5 * cosf(lobe), .d = 5 * sinf(lobe) }, flares = { .m = 1, .c = -sinf(1.3f - a), .d = cosf(1.3f - a) },
           blooms = { .m = 12, .c = -sinf(bloom), .d = cosf(bloom) }, spikes = { .m = 13, .c = cosf(spike), .d = sinf(spike) };
    float shared[BOT_SOL_KNOTS];
    const float quarter = (float)(TAU / 4), *sine = s->sine;
    const int16_t core = radius_q(SOL_R_CORE - (SOL_R_CORE - SOL_R_CORE_MIN) * v);
    for (int k = 0; k < BOT_SOL_KNOTS; k++) {
        float r = 10 * push - 6 * v + next(sine, &lobes);
        if (s->flare > 0) {
            float x = next(sine, &flares);
            if (x > 0) {
                float x2 = x * x, x4 = x2 * x2;
                r += throb * x4 * x4 * x4 * x2;
            }
        }
        if (s->crown > 0) r += s->crown * (6 + 6 * next(sine, &blooms));
        if (s->restless > 0) r += s->restless * 12 * fabsf(next(sine, &spikes));
        shared[k] = r;
        s->want[k][3] = core;
    }
    for (int j = 0; j < 3; j++) {
        const float amp[6] = { 9 * e, 6 * e, 4 * e, 10 * v, 8 * v, 6 * v };
        const float ph[6] = {
            phase(t, 1.6, j - 11 * a),       phase(t, -1.4, quarter - 7 * a), phase(t, 1.2, j - 19 * a),
            phase(t, -7, j * 0.9f - 13 * a), phase(t, 5, quarter - 22 * a),   phase(t, 14, -9 * a),
        };
        static const int M[6] = { 11, 7, 19, 13, 22, 9 };
        wave_t term[6];
        int n = v > 0 ? 6 : 3;
        for (int i = 0; i < n; i++) term[i] = (wave_t){ .m = M[i], .c = amp[i] * cosf(ph[i]), .d = amp[i] * sinf(ph[i]) };
        for (int k = 0; k < BOT_SOL_KNOTS; k++) {
            float r = 219 - 14 * j + shared[k] + next(sine, &term[0]) + next(sine, &term[1]) + next(sine, &term[2]);
            for (int i = 3; i < n; i++) r += next(sine, &term[i]);
            s->want[k][j] = radius_q(r < 234 ? r : 234);
        }
    }
}

typedef struct {
    float x, y, sx, sy;
} frame_t;

static int16_t snap(float v)
{
    return (int16_t)lroundf(v * SOL_SHAPE_Q);
}

static bot_sol_shape_t tint(bot_sol_shape_t p, uint32_t rgb, float alpha)
{
    p.r = (uint8_t)(rgb >> 16);
    p.g = (uint8_t)(rgb >> 8);
    p.b = (uint8_t)rgb;
    p.alpha = (uint8_t)lroundf(255 * alpha);
    if (!p.alpha) memset(&p, 0, sizeof p);
    return p;
}

static bot_sol_shape_t oval(const frame_t *f, float x, float y, float rx, float ry, uint32_t rgb, float alpha)
{
    bot_sol_shape_t p = { .kind = SOL_OVAL,
                          .x0 = snap(f->x + x * f->sx),
                          .y0 = snap(f->y + y * f->sy),
                          .rx = snap(rx * f->sx),
                          .ry = snap(ry * f->sy) };
    return tint(p, rgb, alpha);
}

static bot_sol_shape_t stroke(const frame_t *at_f, const float at[6], float mirror, float width, float shut, uint32_t rgb,
                              float alpha)
{
    frame_t squeezed = *at_f, *f = &squeezed;
    f->sy *= 1 - shut;
    width += (10 - width) * shut;
    bot_sol_shape_t p = { .kind = SOL_STROKE,
                          .x0 = snap(f->x + mirror * at[0] * f->sx),
                          .y0 = snap(f->y + at[1] * f->sy),
                          .x1 = snap(f->x + mirror * at[2] * f->sx),
                          .y1 = snap(f->y + at[3] * f->sy),
                          .x2 = snap(f->x + mirror * at[4] * f->sx),
                          .y2 = snap(f->y + at[5] * f->sy),
                          .rx = snap(width * (at_f->sx + at_f->sy) / 4) };
    return tint(p, rgb, alpha);
}

static void want_face(const bot_sol_t *s, const bot_sol_input_t *in, float push, bot_sol_shape_t out[BOT_SOL_SHAPES])
{
    static const float HAPPY[6] = { 35, 5, 65, -43, 95, 5 }, CROSS_A[6] = { 45, -15, 64, -1, 83, 13 },
                       CROSS_B[6] = { 83, -15, 64, -1, 45, 13 }, SMILE[6] = { -22, 26, 0, 52, 22, 26 },
                       FROWN[6] = { -20, 40, 0, 20, 20, 40 };
    const uint32_t ink = 0x451B12;
    float c = smooth(s->compact / FACE_PART);
    float look = (1 - s->sleep) * (1 - s->alert);
    float gx = axis(in->gaze_x) * look, gy = axis(in->gaze_y) * look;
    float dy = -10 - 58 * c + gy * (23 - 16 * c);
    frame_t f = { SOL_C + roundf(2 * 26 * gx) / 2, SOL_C + roundf(2 * dy) / 2, 1 + push * 0.06f, 1 - push * 0.08f };
    bool alert = in->pose == BOT_SOL_ALERT;
    bot_mood_t mood = alert ? BOT_IDLE : in->mood;
    bool asleep = mood == BOT_SLEEPY;
    memset(out, 0, BOT_SOL_SHAPES * sizeof *out);
    for (int i = 0; i < 2; i++) {
        float m = i ? 1 : -1;
        float shut = fmaxf(fmaxf(unit(i ? in->lid_r : in->lid_l), unit(in->arrival)), s->sleep);
        out[i] = oval(&f, m * 108, 49 - 14 * c, 20, 10, 0xFC7352, 1);
        if (!asleep && (mood == BOT_DONE || push > 0.18f)) {
            out[2 + i] = stroke(&f, HAPPY, m, 17, shut, ink, 1);
        } else if (mood == BOT_ERROR) {
            out[2 + i] = stroke(&f, CROSS_A, m, 14, shut, ink, 1);
            out[4 + i] = stroke(&f, CROSS_B, m, 14, shut, ink, 1);
        } else {
            float h = 5 + (1 - shut) * (40 - 13 * c) * (mood == BOT_WAITING ? 1.27f : 1);
            out[2 + i] = oval(&f, m * 65, 0, 22, h, ink, 1);
            if (h > 24) out[4 + i] = oval(&f, m * 59, -12, 6, 8, 0xFFF5CB, 1);
        }
    }
    float show = 1 - c;
    if (s->level > 0.06f) out[6] = oval(&f, 0, 33, 14 + 6 * s->level, 5 + 16 * s->level, ink, show);
    else if (mood == BOT_WAITING) out[6] = oval(&f, 0, 32, 10, 14, ink, show);
    else out[6] = stroke(&f, mood == BOT_ERROR ? FROWN : SMILE, 1, 10, 0, ink, show);
}

typedef struct {
    float x1, y1, x2, y2;
} span_t;

static const span_t EMPTY = { 1e6f, 1e6f, -1e6f, -1e6f };

static void cover(span_t *b, float x1, float y1, float x2, float y2)
{
    b->x1 = fminf(b->x1, x1);
    b->y1 = fminf(b->y1, y1);
    b->x2 = fmaxf(b->x2, x2);
    b->y2 = fmaxf(b->y2, y2);
}

static void add_box(bot_sol_dirty_t *d, const span_t *b)
{
    int x1 = (int)floorf(fmaxf(0, b->x1)) & ~1, y1 = (int)floorf(fmaxf(0, b->y1)) & ~1;
    int x2 = ((int)ceilf(fminf(BOT_SOL_SIZE, b->x2)) + 1) & ~1, y2 = ((int)ceilf(fminf(BOT_SOL_SIZE, b->y2)) + 1) & ~1;
    if (x1 < x2 && y1 < y2) d->box[d->n++] = (bot_sol_box_t){ x1, y1, x2 - x1, y2 - y1 };
}

static bool swap_face(bot_sol_t *s, const bot_sol_shape_t next[BOT_SOL_SHAPES], span_t *b)
{
    bool changed = false;
    for (int i = 0; i < BOT_SOL_SHAPES; i++) {
        if (!memcmp(&s->shape[i], &next[i], sizeof *next)) continue;
        const bot_sol_shape_t *each[2] = { &s->shape[i], &next[i] };
        for (int j = 0; j < 2; j++) {
            if (each[j]->kind == SOL_NONE) continue;
            span_t p;
            sol_shape_bounds(each[j], &p.x1, &p.y1, &p.x2, &p.y2);
            cover(b, p.x1, p.y1, p.x2, p.y2);
        }
        s->shape[i] = next[i];
        changed = true;
    }
    return changed;
}

static int wrap(int k)
{
    return (k + BOT_SOL_KNOTS) % BOT_SOL_KNOTS;
}

static int sector_first(int sector)
{
    return sector * SECTOR_KNOTS - SECTOR_KNOTS / 2;
}

/* A step of 1 px changes the distance to a contour by at most hypot(1, its slope), the steepest within the knots SOL_SKIP can reach. */
static void calm_down(bot_sol_t *s, int first, int n)
{
    int16_t steep[BOT_SOL_KNOTS + 2 * SOL_REACH];
    for (int i = 0; i < n + 2 * SOL_REACH; i++) {
        const int16_t *a = s->held[wrap(first - SOL_REACH + i)];
        int most = 0;
        for (int j = 0; j < 4; j++) {
            int d = a[j + 4] - a[j];
            if (d < 0) d = -d;
            if (d > most) most = d;
        }
        steep[i] = (int16_t)most;
    }
    const float knot = (float)(SOL_R_INNER * TAU / BOT_SOL_KNOTS);
    for (int i = 0; i < n; i++) {
        int most = 0;
        for (int j = 0; j <= 2 * SOL_REACH; j++)
            if (steep[i + j] > most) most = steep[i + j];
        float slope = most * (1 / knot);
        s->calm[wrap(first + i)] = (uint16_t)(65535 * sol_rsqrt(SOL_Q * SOL_Q + slope * slope));
    }
}

static int sector_error(const bot_sol_t *s, int sector)
{
    int worst = 0;
    for (int i = 0; i < SECTOR_KNOTS; i++) {
        int k = wrap(sector_first(sector) + i);
        for (int j = 0; j < 4; j++) {
            int d = s->want[k][j] - s->held[k][j];
            if (d < 0) d = -d;
            if (d > worst) worst = d;
        }
    }
    return worst;
}

static void reach(const bot_sol_t *s, int sector, int lo[4], int hi[4])
{
    for (int i = -1; i <= SECTOR_KNOTS; i++) {
        const int16_t *r = s->held[wrap(sector_first(sector) + i)];
        for (int j = 0; j < 4; j++) {
            if (r[j] < lo[j]) lo[j] = r[j];
            if (r[j] > hi[j]) hi[j] = r[j];
        }
    }
}

static void swap_sector(bot_sol_t *s, int sector, span_t *b)
{
    int lo[4] = { INT_MAX, INT_MAX, INT_MAX, INT_MAX }, hi[4] = { 0 }, from = INT_MAX, to = 0;
    bool moved[4] = { false };
    reach(s, sector, lo, hi);
    for (int i = 0; i < SECTOR_KNOTS; i++) {
        int k = wrap(sector_first(sector) + i), edge = i < SECTOR_KNOTS / 2 ? i : SECTOR_KNOTS - 1 - i;
        for (int j = 0; j < 4; j++) {
            int d = s->want[k][j] - s->held[k][j];
            if (edge < 2) d = d * (edge + 2) / 4;
            s->held[k][j] = (int16_t)(s->held[k][j] + d);
            moved[j] |= d != 0;
        }
    }
    memcpy(s->held[BOT_SOL_KNOTS], s->held[0], sizeof s->held[0]);
    calm_down(s, sector_first(sector) - 1 - SOL_REACH, SECTOR_KNOTS + 1 + 2 * SOL_REACH);
    reach(s, sector, lo, hi);
    for (int j = 0; j < 4; j++) {
        if (!moved[j]) continue;
        if (lo[j] < from) from = lo[j];
        if (hi[j] > to) to = hi[j];
    }
    if (from < lo[3]) from = lo[3];
    if (to < from) return;
    float r1 = (float)from / SOL_Q, r2 = (float)to / SOL_Q;
    for (int i = -1; i <= SECTOR_KNOTS; i++) {
        int k = wrap(sector_first(sector) + i);
        float x = s->sine[wrap(k + BOT_SOL_KNOTS / 4)], y = s->sine[k];
        cover(b, SOL_C + r1 * x - 1.5f, SOL_C + r1 * y - 1.5f, SOL_C + r1 * x + 1.5f, SOL_C + r1 * y + 1.5f);
        cover(b, SOL_C + r2 * x - 1.5f, SOL_C + r2 * y - 1.5f, SOL_C + r2 * x + 1.5f, SOL_C + r2 * y + 1.5f);
    }
}

static void swap_aura(bot_sol_t *s, int areas, bot_sol_dirty_t *out)
{
    int score[BOT_SOL_SECTORS];
    for (int i = 0; i < BOT_SOL_SECTORS; i++) {
        int err = sector_error(s, i);
        if (s->age[i] < UINT8_MAX) s->age[i]++;
        if (err < STALE_Q) s->age[i] = 0;
        score[i] = err < STALE_Q ? 0 : err * s->age[i];
    }
    while (areas-- > 0) {
        int best = 0;
        for (int i = 1; i < BOT_SOL_SECTORS; i++)
            if (score[i] > score[best]) best = i;
        if (!score[best]) return;
        span_t b = EMPTY;
        swap_sector(s, best, &b);
        add_box(out, &b);
        score[best] = 0;
        s->age[best] = 0;
    }
}

bot_sol_dirty_t bot_sol_step(bot_sol_t *s, const bot_sol_input_t *in)
{
    bot_sol_dirty_t out = { 0 };
    bool first = !s->started, alert = in->pose == BOT_SOL_ALERT, night = in->mood == BOT_SLEEPY && !alert;
    double t = isfinite(in->t) ? in->t : s->t, gap = first || t < s->t ? 0 : t - s->t;
    float dt = (float)fmin(gap, 60), push = unit(in->push), turn = isfinite(in->turn) ? in->turn : s->angle;
    mood_t m = mood_of(in->mood, alert);
    if (first || t > s->t) s->t = t;
    if (first) {
        s->energy = m.energy;
        s->flare = m.flare;
        s->crown = m.crown;
        s->restless = m.restless;
        s->angle = remainderf(turn, (float)TAU);
        s->compact = in->pose != BOT_SOL_FACE;
        s->sleep = night;
        s->alert = alert;
    }
    s->energy = ease(s->energy, m.energy, dt, 0.2f);
    s->flare = ease(s->flare, m.flare, dt, 0.2f);
    s->crown = ease(s->crown, m.crown, dt, 0.2f);
    s->restless = ease(s->restless, m.restless, dt, 0.2f);
    s->sleep = ease(s->sleep, night, dt, 0.1f);
    s->alert = ease(s->alert, alert, dt, 0.1f);
    s->compact = move(s->compact, in->pose != BOT_SOL_FACE, dt / POSE_S);
    float level = alert || night ? 0 : unit(in->level);
    s->level = ease(s->level, level, dt, level > s->level ? 0.035f : alert || night ? 0.05f : 0.14f);
    float left = remainderf(turn - s->angle, (float)TAU);
    float turned = ease(0, left, dt, 0.09f);
    s->angle = remainderf(s->angle + turned, (float)TAU);

    bot_sol_shape_t face[BOT_SOL_SHAPES];
    want_face(s, in, push, face);
    bool recolour = first || night != s->night;
    if (recolour) {
        s->night = night;
        paint_core(s);
    }
    s->started = true;
    if (recolour || gap > BOT_SOL_JUMP_S) {
        want_contours(s, push);
        memcpy(s->held, s->want, sizeof s->want);
        memcpy(s->held[BOT_SOL_KNOTS], s->held[0], sizeof s->held[0]);
        calm_down(s, 0, BOT_SOL_KNOTS);
        memcpy(s->shape, face, sizeof face);
        memset(s->age, 0, sizeof s->age);
        out.box[out.n++] = (bot_sol_box_t){ 0, 0, BOT_SOL_SIZE, BOT_SOL_SIZE };
        return out;
    }
    bool lively = s->level > 0 || push > 0 || fabsf(left) > 0.01f;
    int areas = in->areas > 0 ? in->areas : lively ? BOT_SOL_AREAS_LIVELY : BOT_SOL_AREAS_CALM;
    if (areas > BOT_SOL_MAX_DIRTY) areas = BOT_SOL_MAX_DIRTY;
    span_t b = EMPTY;
    if (swap_face(s, face, &b)) {
        add_box(&out, &b);
        areas--;
    }
    if (areas <= 0 || in->hold_aura) return out;
    want_contours(s, push);
    swap_aura(s, areas, &out);
    return out;
}

float bot_sol_label_alpha(const bot_sol_t *s)
{
    return smooth((s->compact - FACE_PART) / (1 - FACE_PART));
}

int bot_sol_label_half_width(int y)
{
    if (y < BOT_SOL_LABEL_Y1 || y >= BOT_SOL_LABEL_Y2) return 0;
    float dy = y + 1 - SOL_C, r = SOL_R_CORE_MIN - 1;
    return (int)sqrtf(r * r - dy * dy);
}

float bot_sol_push(double age)
{
    return age > 0 && age < BOT_SOL_PUSH_S ? sinf((float)(age / BOT_SOL_PUSH_S * TAU / 2)) : 0;
}
