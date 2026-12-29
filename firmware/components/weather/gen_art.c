#include <stdio.h>
#include <stdlib.h>

#include "wx_paint.c"

static void gauge(void)
{
    static wx_ring_t ring;
    uint16_t lut[WX_RING_LUT];
    for (int i = 0; i < WX_RING_LUT; i++) lut[i] = i;
    ring_raster(&ring, lut);
    gauge_t g = {.lut = lut};
    wx_gauge_xy(0, &g.sx, &g.sy);
    wx_gauge_xy(1, &g.ex, &g.ey);
    puts("static const wx_run_t gauge_runs[] = {");
    for (int i = 0; i < ring.nrun; i++) {
        wx_run_t r = ring.run[i];
        printf("{%d,%d,%d},\n", r.y, r.x, r.n);
    }
    puts("};\nstatic const uint16_t gauge_indices[] = {");
    float edges[WX_RING_PX];
    int n = 0;
    for (int i = 0; i < ring.nrun; i++) {
        wx_run_t r = ring.run[i];
        for (int x = r.x; x < r.x + r.n; x++) {
            float fx = x + 0.5f, fy = r.y + 0.5f, dx = fx - WX_FACE_C, dy = fy - WX_FACE_C;
            uint16_t index;
            float a = gauge_px(&g, fx, fy, dx * dx + dy * dy, &index);
            if (a <= 0.002f) index = WX_RING_LUT;
            else if (a < 0.998f) {
                edges[n++] = a;
                index |= 0x8000;
            }
            printf("%u,", index);
        }
        puts("");
    }
    puts("};\nstatic const float gauge_edges[] = {");
    for (int i = 0; i < n; i++) printf("%af,\n", edges[i]);
    puts("};");
}

static int pack(const wx_img_t *im)
{
    int at = 0;
    for (int y = 0; y < im->h; y++) {
        for (int j = y * im->w; j < (y + 1) * im->w;) {
            int k = j + 1;
            while (k < (y + 1) * im->w && k - j < 255 && im->px[k] == im->px[j] && (!im->a || im->a[k] == im->a[j])) k++;
            printf("%d,%u,%u,", k - j, im->px[j] & 255, im->px[j] >> 8);
            if (im->a) printf("%u,", im->a[j]);
            at += im->a ? 4 : 3;
            j = k;
        }
        puts("");
    }
    return at;
}

static void backgrounds(void)
{
    static uint16_t pixels[WX_FACE * WX_FACE];
    static uint8_t alpha[WX_FACE * WX_FACE];
    wx_img_t im = {.px = pixels, .w = WX_FACE, .h = WX_FACE};
    for (int sun_on = 0; sun_on <= 1; sun_on++) {
        for (int stars = 0; stars <= 1; stars++) {
            printf("static const uint8_t temp_%d%d[] = {\n", sun_on, stars);
            wx_paint_clear(&im);
            if (sun_on) wx_paint_rays(&im);
            if (stars) wx_paint_stars(&im);
            wx_paint_thermo(&im);
            pack(&im);
            puts("};");
        }
    }
    puts("static const uint8_t *const temp_bg[2][2] = {{temp_00,temp_01},{temp_10,temp_11}};");
    puts("static const uint8_t rain_bg[] = {");
    wx_paint_clear(&im);
    wx_paint_umbrella(&im);
    pack(&im);
    puts("};\nstatic const uint8_t rain_covers[] = {");
    wx_rain_layout_t l;
    wx_rain_layout(&l);
    for (int i = 0; i < WX_SHEETS; i++) {
        wx_box_t b = l.cover_box[i];
        im = (wx_img_t){.px = pixels, .a = alpha, .w = b.x1 - b.x0, .h = b.y1 - b.y0, .x0 = b.x0, .y0 = b.y0};
        wx_paint_clear(&im);
        wx_paint_umbrella(&im);
        pack(&im);
    }
    puts("};\nstatic const uint8_t sun_data[] = {");
    im = (wx_img_t){.px = pixels, .a = alpha, .w = WX_HERO_BOX, .h = WX_HERO_BOX};
    wx_paint_hero(&im, WX_HERO_SUN, 0, 0);
    pack(&im);
    puts("};");
}

static void clouds(void)
{
    uint8_t *buf = malloc((size_t)wx_scene_px() * 3);
    if (!buf) exit(1);
    puts("static const uint8_t cloud_data[] = {");
    int offset[2][4], at = 0;
    for (int night = 0; night < 2; night++) {
        for (int band = 1; band <= 4; band++) {
            offset[night][band - 1] = at;
            wx_clouds_t all, one;
            wx_clouds_for(band, night, &all);
            for (int i = 0; i < all.n; i++) {
                wx_cloud_one(&all, i, &one);
                wx_box_t b = layer(buf, &one, NULL, NULL);
                wx_img_t im = {.px = (uint16_t *)buf, .a = buf + box_px(b) * 2, .w = b.x1 - b.x0, .h = b.y1 - b.y0};
                at += pack(&im);
            }
        }
    }
    puts("};\nstatic const int cloud_offset[2][4] = {");
    for (int i = 0; i < 2; i++) printf("{%d,%d,%d,%d},\n", offset[i][0], offset[i][1], offset[i][2], offset[i][3]);
    puts("};");
    free(buf);
}

int main(void)
{
    gauge();
    clouds();
    backgrounds();
    return ferror(stdout) || fflush(stdout) != 0;
}
