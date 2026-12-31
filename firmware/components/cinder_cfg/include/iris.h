#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define IRIS_W 472
#define IRIS_H 466
#define IRIS_CX (IRIS_W / 2)
#define IRIS_CY (IRIS_H / 2)
#define IRIS_S 0.42
#define IRIS_BAND 42
#define IRIS_END 275
/* Covers the 233 px round panel; the frame's corners never show. */
#define IRIS_R 236
#define IRIS_RECTS 60
#define IRIS_REST 24
/* The most pixels of a transfer, and how many more pixels cost the knob as much time as one more transfer (docs/features.md, Transition stalls). */
#define IRIS_SEND_MAX (IRIS_W * 60)
#define IRIS_SEND_PX 2900
#define IRIS_MAP_BYTES (IRIS_CX * (IRIS_CY + 1))

typedef struct {
    int x1, y1, x2, y2;
} iris_rect_t;

/* Outer radius of the reveal, px, since_s seconds after it starts: 0 the old page alone, IRIS_END the new one alone. */
int iris_radius(double since_s);
/* Seconds after its start at which the reveal is open to radius px: iris_radius is below it before. */
double iris_time(int radius);
/* The arriving bot's lid closure, 0.78 falling to 0. */
double iris_lid(double since_s);
/* Rectangles on even panel bounds covering every pixel that changes when the radius goes from `from` to `to` (from <= 0: the whole disc), none twice, chosen for the least time to send. At most IRIS_RECTS. */
int iris_rects(int from, int to, iris_rect_t out[IRIS_RECTS]);
/* What is left to send of area a beside the n rectangles of iris_rects. At most IRIS_REST. */
int iris_rest(const iris_rect_t *a, const iris_rect_t *sent, int n, iris_rect_t out[IRIS_REST]);
typedef struct {
    const uint16_t *fresh, *old; /* whole IRIS_W x IRIS_H frames */
    const uint8_t *map;
    int d;              /* iris_open sets these */
    uint8_t level[256];
} iris_pages_t;

/* Fills the IRIS_MAP_BYTES map iris_mix reads: each pixel's distance from the centre, for one quarter of the frame. */
void iris_map(uint8_t *map);
/* Sets the radius the next iris_mix calls draw. */
void iris_open(iris_pages_t *p, int d);
/* Rectangle r of the mix to out, stride pixels per row; out may lie in old. Pixel r->x1 of out, fresh and old is 4-byte aligned when r->x1 is even. */
void iris_mix(uint16_t *out, int stride, const iris_pages_t *p, const iris_rect_t *r);
/* The same with the two bytes of every pixel swapped, as the panel takes them; out may not lie in old. */
void iris_mix_wire(uint16_t *out, int stride, const iris_pages_t *p, const iris_rect_t *r);
/* n pixels from `from` to out with their bytes swapped; the two may be the same, and are 4-byte aligned alike. */
void iris_wire(uint16_t *out, const uint16_t *from, int n);

#ifdef __cplusplus
}
#endif
