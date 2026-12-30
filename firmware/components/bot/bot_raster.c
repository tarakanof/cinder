#include "bot_raster.h"

#include <math.h>
#include <stdbool.h>
#include <string.h>

static inline float least(float a, float b) { return a < b ? a : b; }
static inline float most(float a, float b) { return a > b ? a : b; }

static inline float seg_dist2(float px, float py, float ax, float ay, float bx, float by)
{
    float vx = bx - ax, vy = by - ay, wx = px - ax, wy = py - ay;
    float l2 = vx * vx + vy * vy;
    float t = l2 > 0 ? (wx * vx + wy * vy) / l2 : 0;
    t = t < 0 ? 0 : (t > 1 ? 1 : t);
    float dx = wx - t * vx, dy = wy - t * vy;
    return dx * dx + dy * dy;
}

static uint16_t rgb565_scaled(uint32_t rgb, float k)
{
    uint32_t r = (uint32_t)(((rgb >> 16) & 0xFF) * k);
    uint32_t g = (uint32_t)(((rgb >> 8) & 0xFF) * k);
    uint32_t b = (uint32_t)((rgb & 0xFF) * k);
    return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

static bool capsule_span(float ax, float ay, float bx, float by, float cy, float r, float *lo, float *hi)
{
    float l = INFINITY, h = -INFINITY;
    float dy = cy - ay;
    if (dy * dy <= r * r) { float s = sqrtf(r * r - dy * dy); l = least(l, ax - s); h = most(h, ax + s); }
    dy = cy - by;
    if (dy * dy <= r * r) { float s = sqrtf(r * r - dy * dy); l = least(l, bx - s); h = most(h, bx + s); }
    float vx = bx - ax, vy = by - ay, l2 = vx * vx + vy * vy;
    if (l2 > 1e-6f) {
        float len = sqrtf(l2), ey = cy - ay;
        float s0 = -INFINITY, s1 = INFINITY;
        if (fabsf(vx) > 1e-6f) {
            float a = -ey * vy / vx, b = (l2 - ey * vy) / vx;
            s0 = most(s0, least(a, b)); s1 = least(s1, most(a, b));
        } else if (!(-ey * vy <= 0 && 0 <= l2 - ey * vy)) {
            s1 = -INFINITY;
        }
        if (fabsf(vy) > 1e-6f) {
            float a = (ey * vx - r * len) / vy, b = (ey * vx + r * len) / vy;
            s0 = most(s0, least(a, b)); s1 = least(s1, most(a, b));
        } else if (!(fabsf(ey * vx) <= r * len)) {
            s1 = -INFINITY;
        }
        if (s0 <= s1) { l = least(l, ax + s0); h = most(h, ax + s1); }
    }
    *lo = l;
    *hi = h;
    return l <= h;
}

static void capsule_alpha(uint8_t *alpha, int w, int h, int ox, int oy, float ax, float ay, float bx, float by, float hw)
{
    float outer = hw + 0.5f, inner = hw - 0.5f;
    memset(alpha, 0, (size_t)w * h);
    for (int y = 0; y < h; y++) {
        float cy = oy + y + 0.5f, lo, hi;
        if (!capsule_span(ax, ay, bx, by, cy, outer, &lo, &hi)) continue;
        int start = (int)ceilf(lo - ox - 0.5f), end = (int)floorf(hi - ox - 0.5f);
        if (start < 0) start = 0;
        if (end >= w) end = w - 1;
        if (start > end) continue;
        uint8_t *row = alpha + y * w;
        int left = end + 1, right = end;
        if (inner > 0 && capsule_span(ax, ay, bx, by, cy, inner, &lo, &hi)) {
            left = (int)ceilf(lo - ox - 0.5f);
            right = (int)floorf(hi - ox - 0.5f);
            if (left < start) left = start;
            if (right > end) right = end;
            if (left <= right) memset(row + left, 255, (size_t)(right - left + 1));
        }
        for (int x = start; x <= end; x++) {
            if (x == left && left <= right) {
                x = right;
                continue;
            }
            float d2 = seg_dist2(ox + x + 0.5f, cy, ax, ay, bx, by);
            if (d2 >= outer * outer) continue;
            float cov = hw - sqrtf(d2) + 0.5f;
            row[x] = cov <= 0 ? 0 : (cov >= 1 ? 255 : (uint8_t)(cov * 255));
        }
    }
}

static int column_from(float lo, int ox)
{
    int x = (int)ceilf(lo - ox - 0.5f);
    return x < 0 ? 0 : x;
}

static int column_to(float hi, int ox, int w)
{
    int x = (int)floorf(hi - ox - 0.5f);
    return x > w - 1 ? w - 1 : x;
}

void bot_raster_stroke(bot_raster_scratch_t *scratch, uint16_t *buf, uint8_t *alpha, int w, int h, int ox,
                       int oy, const float *xs, const float *ys, int nseg, const int *segs, float hw, uint32_t rgb,
                       float gain)
{
    if (!buf && alpha && nseg == 1) {
        int i = segs[0];
        capsule_alpha(alpha, w, h, ox, oy, xs[i], ys[i], xs[i + 1], ys[i + 1], hw);
        return;
    }
    int16_t *row_segs = scratch->row_segs;
    uint8_t *state = scratch->state;
    const float r_out = hw + 0.5f, r_in = hw - 0.5f, out2 = r_out * r_out;
    const uint16_t solid = rgb565_scaled(rgb, gain);
    for (int y = 0; y < h; y++) {
        float cy = oy + y + 0.5f;
        int n = 0, from = w, to = -1;
        uint16_t *row = buf ? buf + y * w : NULL;
        uint8_t *arow = alpha ? alpha + y * w : NULL;
        memset(state, 0, (size_t)w);
        for (int k = 0; k < nseg; k++) {
            int i = segs[k];
            if (cy < least(ys[i], ys[i + 1]) - r_out || cy > most(ys[i], ys[i + 1]) + r_out) continue;
            float lo, hi;
            if (!capsule_span(xs[i], ys[i], xs[i + 1], ys[i + 1], cy, r_out, &lo, &hi)) continue;
            int x0 = column_from(lo, ox), x1 = column_to(hi, ox, w);
            if (x0 > x1) continue;
            if (x0 < from) from = x0;
            if (x1 > to) to = x1;
            row_segs[n] = (int16_t)i;
            scratch->left[n] = (int16_t)x0;
            scratch->right[n++] = (int16_t)x1;
            for (int x = x0; x <= x1; x++) state[x] |= 1;
            if (r_in > 0 && capsule_span(xs[i], ys[i], xs[i + 1], ys[i + 1], cy, r_in, &lo, &hi)) {
                x0 = column_from(lo, ox);
                x1 = column_to(hi, ox, w);
                if (x0 <= x1) memset(state + x0, 3, (size_t)(x1 - x0 + 1));
            }
        }
        if (arow) memset(arow, 0, (size_t)w);
        if (row && arow) for (int x = 0; x < w; x++) row[x] = solid;
        else if (row) memset(row, 0, (size_t)w * sizeof *row);
        for (int x = from; x <= to; x++) {
            if (!state[x]) continue;
            float cov = 1;
            if (state[x] == 1) {
                float cx = ox + x + 0.5f, d2 = out2;
                for (int k = 0; k < n; k++) {
                    if (x < scratch->left[k] || x > scratch->right[k]) continue;
                    int i = row_segs[k];
                    float s = seg_dist2(cx, cy, xs[i], ys[i], xs[i + 1], ys[i + 1]);
                    if (s < d2) d2 = s;
                }
                if (d2 >= out2) continue;
                cov = hw - sqrtf(d2) + 0.5f;
                if (cov <= 0) continue;
                if (cov > 1) cov = 1;
            }
            if (arow) arow[x] = (uint8_t)(cov * 255);
            else row[x] = cov >= 1 ? solid : rgb565_scaled(rgb, cov * gain);
        }
    }
}

void bot_raster_stroke_below(bot_raster_scratch_t *scratch, uint16_t *buf, uint8_t *alpha, float clip_y, int w, int h,
                             int ox, int oy, const float *xs, const float *ys, int nseg, const int *segs, float hw,
                             uint32_t rgb, float gain)
{
    float c = clip_y - (float)oy;
    int r0 = !(c > 0) ? 0 : (c >= (float)h ? h : (int)floorf(c));
    memset(alpha, 0, (size_t)r0 * (size_t)w);
    if (r0 >= h) return;
    uint8_t *row = alpha + r0 * w;
    bot_raster_stroke(scratch, buf ? buf + r0 * w : NULL, row, w, h - r0, ox, oy + r0, xs, ys, nseg, segs, hw, rgb, gain);
    float keep = (float)(r0 + 1) - c;
    if (keep >= 1) return;
    for (int x = 0; x < w; x++) row[x] = (uint8_t)((float)row[x] * keep + 0.5f);
}

void bot_raster_lid_box(float clip_y, int *oy, int *h)
{
    if (!(clip_y > (float)*oy)) return;
    int top = ((int)floorf(clip_y)) & ~1, last = *oy + *h - 2;
    if (top > last) top = last;
    *h -= top - *oy;
    *oy = top;
}

void bot_raster_stroke_ref(uint16_t *buf, uint8_t *alpha, int w, int h, int ox, int oy, const float *xs,
                           const float *ys, int nseg, const int *segs, float hw, uint32_t rgb, float gain)
{
    const float out2 = (hw + 0.5f) * (hw + 0.5f);
    const uint16_t solid = rgb565_scaled(rgb, gain);
    for (int y = 0; y < h; y++) {
        float cy = oy + y + 0.5f;
        for (int x = 0; x < w; x++) {
            float cx = ox + x + 0.5f, d2 = out2;
            for (int k = 0; k < nseg; k++) {
                int i = segs[k];
                float s = seg_dist2(cx, cy, xs[i], ys[i], xs[i + 1], ys[i + 1]);
                if (s < d2) d2 = s;
            }
            float cov = d2 >= out2 ? 0 : hw - sqrtf(d2) + 0.5f;
            if (cov > 1) cov = 1;
            if (alpha) {
                buf[y * w + x] = solid;
                alpha[y * w + x] = cov <= 0 ? 0 : (uint8_t)(cov * 255);
            } else {
                buf[y * w + x] = cov <= 0 ? 0 : (cov >= 1 ? solid : rgb565_scaled(rgb, cov * gain));
            }
        }
    }
}
