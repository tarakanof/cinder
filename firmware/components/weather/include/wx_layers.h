#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The weather page put together row by row over black, pixel for pixel what LVGL draws from the same objects (docs/features.md, The arrival of the weather page). Screen coordinates. */

typedef enum {
    WX_LAYER_COPY,  /* px */
    WX_LAYER_IMAGE, /* px through the A8 plane a */
    WX_LAYER_MASK,  /* color through a */
    WX_LAYER_GLYPH, /* color through a, 4 bits a pixel, rows not padded */
} wx_layer_kind_t;

typedef struct {
    int16_t x1, y1, x2, y2; /* where it shows, inclusive, within the image */
    int16_t x, y, w;        /* the image's first pixel and its width */
    uint8_t kind, opa;      /* opa above 2, as LVGL skips the rest */
    uint16_t color;
    const uint16_t *px;
    const uint8_t *a;
} wx_layer_t;

/* Rows y1..y2 of columns x1..x2 to out, packed; the first layer lies lowest. Any core, any task, at most WX_LAYERS layers. */
#define WX_LAYERS 160
void wx_layers_paint(const wx_layer_t *l, int n, uint16_t *out, int x1, int y1, int x2, int y2);

#ifdef __cplusplus
}
#endif
