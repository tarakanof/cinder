#include "wx_layers.h"

#include <stdbool.h>
#include <string.h>

#define OPAQUE 253

static inline uint16_t mix(uint32_t c, uint32_t under, uint32_t a)
{
    a = (a + 4) >> 3;
    uint32_t bg = (under | under << 16) & 0x7E0F81F, fg = (c | c << 16) & 0x7E0F81F;
    uint32_t r = ((((fg - bg) * a) >> 5) + bg) & 0x7E0F81F;
    return (uint16_t)(r >> 16 | r);
}

static inline uint32_t four(const uint8_t *a)
{
    uint32_t v;
    memcpy(&v, __builtin_assume_aligned(a, 4), sizeof v);
    return v;
}

static inline bool on_word(const uint8_t *a) { return !((uintptr_t)a & 3); }

static void copy_row(uint16_t *out, const uint16_t *px, int n, int opa)
{
    if (opa >= OPAQUE) {
        memcpy(out, px, (size_t)n * sizeof *out);
        return;
    }
    for (int x = 0; x < n; x++)
        if (px[x] != out[x]) out[x] = mix(px[x], out[x], (uint32_t)opa);
}

static void even_run(uint16_t *out, const uint16_t *px, int n, uint32_t m)
{
    uint32_t was = 0;
    uint16_t mixed = 0;
    for (int x = 0; x < n; x++) {
        uint32_t both = (uint32_t)px[x] << 16 | out[x];
        if (both != was) mixed = mix(px[x], out[x], m), was = both;
        out[x] = mixed;
    }
}

static void image_row(uint16_t *out, const uint16_t *px, const uint8_t *a, int n, int opa)
{
    for (int x = 0; x < n;) {
        if (x + 4 <= n && on_word(a + x)) {
            uint32_t v = four(a + x);
            if (!v || v == 0xFFFFFFFF) {
                int from = x;
                do x += 4;
                while (x + 4 <= n && four(a + x) == v);
                if (v && opa >= OPAQUE) memcpy(out + from, px + from, (size_t)(x - from) * sizeof *out);
                else if (v) even_run(out + from, px + from, x - from, 255u * (uint32_t)opa >> 8);
                continue;
            }
        }
        uint32_t m = opa >= OPAQUE ? a[x] : (uint32_t)a[x] * (uint32_t)opa >> 8;
        if (m) out[x] = m == 255 ? px[x] : mix(px[x], out[x], m);
        x++;
    }
}

static void mask_row(uint16_t *out, uint16_t color, const uint8_t *a, int n, int opa)
{
    for (int x = 0; x < n; x++) {
        while (x + 4 <= n && on_word(a + x) && !four(a + x)) x += 4;
        if (x >= n) return;
        uint32_t m = opa >= OPAQUE ? a[x] : (uint32_t)a[x] * (uint32_t)opa >> 8;
        if (m) out[x] = m == 255 ? color : mix(color, out[x], m);
    }
}

static void glyph_row(uint16_t *out, uint16_t color, const uint8_t *bits, int at, int n, int opa)
{
    for (int x = 0; x < n; x++, at++) {
        uint32_t m = (at & 1 ? bits[at >> 1] & 15 : bits[at >> 1] >> 4) * 17u;
        if (!m) continue;
        if (opa < OPAQUE) m = m * (uint32_t)opa >> 8;
        if (m) out[x] = m == 255 ? color : mix(color, out[x], m);
    }
}

void wx_layers_paint(const wx_layer_t *l, int n, uint16_t *out, int x1, int y1, int x2, int y2)
{
    uint8_t on[WX_LAYERS];
    int m = 0, w = x2 - x1 + 1;
    for (int i = 0; i < n; i++)
        if (l[i].x1 <= x2 && l[i].x2 >= x1 && l[i].y1 <= y2 && l[i].y2 >= y1) on[m++] = (uint8_t)i;
    for (int y = y1; y <= y2; y++, out += w) {
        const wx_layer_t *low = m ? &l[on[0]] : NULL;
        bool full = low && low->kind == WX_LAYER_COPY && low->opa >= OPAQUE && low->x1 <= x1 && low->x2 >= x2 && low->y1 <= y && low->y2 >= y;
        if (!full) memset(out, 0, (size_t)w * sizeof *out);
        for (int i = 0; i < m; i++) {
            const wx_layer_t *k = &l[on[i]];
            if (y < k->y1 || y > k->y2) continue;
            int from = k->x1 > x1 ? k->x1 : x1, len = (k->x2 < x2 ? k->x2 : x2) - from + 1, at = (y - k->y) * k->w + from - k->x;
            uint16_t *to = out + from - x1;
            switch (k->kind) {
            case WX_LAYER_COPY: copy_row(to, k->px + at, len, k->opa); break;
            case WX_LAYER_IMAGE: image_row(to, k->px + at, k->a + at, len, k->opa); break;
            case WX_LAYER_MASK: mask_row(to, k->color, k->a + at, len, k->opa); break;
            default: glyph_row(to, k->color, k->a, at, len, k->opa);
            }
        }
    }
}
