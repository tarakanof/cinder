#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "iris.h"

/* Classic's layers put together row by row, pixel for pixel what LVGL draws from the same objects (docs/features.md, Classic's outline). Screen coordinates. */

#define BP_ROWS 8
#define BP_STEPS (IRIS_H / BP_ROWS + 2)
#define BP_BOXES 32

/* Where an outline image has colour, for each BP_ROWS rows from the image's first: left of the frame's middle, then right of it; x1 > x2: nowhere. */
typedef struct {
    int16_t x1[2], x2[2];
} bp_edge_t;

typedef struct {
    int y, n;
    bp_edge_t edge[BP_STEPS];
} bp_ring_t;

typedef struct {
    int n;
    iris_rect_t r[BP_BOXES];
} bp_boxes_t;

/* Where a row of a label has colour; x1 > x2: nowhere. */
typedef struct {
    int16_t x1, x2;
} bp_ink_t;

typedef struct {
    int x, y, w, h;
    const uint8_t *a;
    uint16_t color;
} bp_mask_t;

/* One letter of a 4-bit font, straight from flash: rows follow each other without padding, the first pixel in the high half. */
typedef struct {
    const uint8_t *a;
    int16_t x, y;
    uint8_t w, h;
} bp_glyph_t;

typedef struct {
    int x, y, d;
    uint16_t color;
    const void *mask; /* an LVGL radius mask of the d x d circle */
} bp_disc_t;

typedef struct {
    iris_rect_t page;           /* the page's own area: LVGL shows nothing of its objects outside */
    struct { int x, y, w, h; const uint16_t *px; } rim;
    const bp_ring_t *ring;      /* rim's own, at its place on the screen */
    bp_mask_t hint, glint, eye[2]; /* a NULL: none */
    bp_disc_t disc[2];          /* d 0: none */
    struct { int x, y, w, h; const uint16_t *px; const uint8_t *a; const bp_ink_t *ink; } label; /* px NULL: none; ink: one for each of the h rows */
} bp_layers_t;

void bp_ring_scan(bp_ring_t *ring, const uint16_t *px, int x, int y, int w, int h);
/* out[x]: screen pixel x, y. */
void bp_mask_row(const bp_mask_t *m, uint16_t *out, int y, int x1, int x2);
/* The part of g inside clip, over out (stride pixels a row, out[0] is pixel 0, 0), as LVGL draws it at opa. */
void bp_glyph(const bp_glyph_t *g, uint16_t color, uint8_t opa, uint16_t *out, int stride, const iris_rect_t *clip);
void bp_row(const bp_layers_t *l, uint16_t *out, int y, int x1, int x2);
/* Fills ink for the h rows of a w wide ARGB8888 image and returns the box of all colour; x1 > x2: there is none. */
iris_rect_t bp_ink_scan(bp_ink_t *ink, const uint32_t *src, int w, int h);
/* Turns box r of an ARGB8888 image with stride pixels a row and its ink into an RGB565 image, its alpha and its ink, all r's size. Where alpha is 0, px keeps what it had. */
void bp_ink_copy(uint16_t *px, uint8_t *a, bp_ink_t *to, const uint32_t *src, int stride, const bp_ink_t *ink, const iris_rect_t *r);
/* Adds r, joined with a box already there when one transfer costs less than two. */
void bp_box(bp_boxes_t *b, iris_rect_t r);
/* Even-aligned boxes, top to bottom, over all colour of was and is, at the least cost to send. */
void bp_ring_boxes(const bp_ring_t *was, const bp_ring_t *is, bp_boxes_t *out);
/* The spans of row y with colour in was or is, none twice. Returns how many, at most 4. */
int bp_ring_spans(const bp_ring_t *was, const bp_ring_t *is, int y, int x1[4], int x2[4]);
