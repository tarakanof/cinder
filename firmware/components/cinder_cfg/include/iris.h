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
#define IRIS_RECTS 20

typedef struct {
    int x1, y1, x2, y2;
} iris_rect_t;

/* Outer radius of the reveal, px, since_s seconds after it starts: 0 the old page alone, IRIS_END the new one alone. */
int iris_radius(double since_s);
/* The arriving bot's lid closure, 0.78 falling to 0. */
double iris_lid(double since_s);
/* Rectangles on even panel bounds covering every pixel that changes when the radius goes from `from` to `to`
   (from <= 0: the whole disc). At most IRIS_RECTS. */
int iris_rects(int from, int to, iris_rect_t out[IRIS_RECTS]);
/* px holds the new page's rectangle r, packed RGB565; src is the old page's full IRIS_W x IRIS_H frame. Leaves the mix at
   radius d in px. */
void iris_blend(uint16_t *px, const uint16_t *src, const iris_rect_t *r, int d);

#ifdef __cplusplus
}
#endif
