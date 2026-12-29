#include "wx_paint.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint16_t bg[WX_FACE * WX_FACE], lut[WX_RING_LUT];
static wx_ring_t ring;
static uint8_t hero[WX_HERO_BOX * WX_HERO_BOX * 3];

static void emit(const void *buf, size_t bytes)
{
    if (fwrite(buf, 1, bytes, stdout) != bytes) exit(1);
}

int main(void)
{
    for (int i = 0; i < WX_RING_LUT; i++) lut[i] = (uint16_t)(i * 479);
    wx_paint_ring_lut(&ring, lut);
    emit(ring.run, ring.nrun * sizeof *ring.run);
    emit(ring.px, ring.npx * sizeof *ring.px);
    size_t bytes = (size_t)wx_scene_px() * 3;
    uint8_t *scene = malloc(bytes);
    if (!scene) return 1;
    wx_bake_buf_t b = {.bg = bg, .lut = lut, .ring = &ring, .hero = hero, .scene = scene};
    wx_bake_out_t out;
    for (int night = 0; night <= 1; night++) {
        for (int band = 0; band <= 4; band++) {
            wx_temp_t t = {.have = true, .lo = -6, .hi = 19, .cloud_band = band, .night = night, .stars = night && band <= 1,
                           .hero = !night && band <= 1 ? WX_HERO_SUN : WX_HERO_NONE};
            memset(scene, 0xa5, bytes);
            wx_bake(&t, WX_BAKE_FULL, &b, &out);
            emit(bg, sizeof bg);
            if (t.hero == WX_HERO_SUN) emit(hero, sizeof hero);
            emit(scene, bytes);
        }
    }
    wx_temp_t rain = {.rain = {.on = true, .has_pop = true, .intensity = 2}};
    memset(scene, 0xa5, bytes);
    wx_bake(&rain, WX_BAKE_FULL, &b, &out);
    emit(bg, sizeof bg);
    emit(scene, bytes);
    free(scene);
    return fflush(stdout) != 0;
}
