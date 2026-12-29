#include <stdio.h>
#include "ring_glint.h"

int main(void)
{
    const ring_glint_t g = {.cx = 236, .cy = 233, .r = 195.72f, .hw = 6, .tail_deg = 40};
    static uint8_t alpha[240 * 240], packed[242 * 240];
    ring_glint_box_t boxes[180];
    puts("#pragma once\n#include \"ring_glint.h\"");
    puts("typedef struct { ring_glint_box_t box; const uint8_t *packed; } glint_step_t;");
    for (int i = 0; i < 180; i++) {
        float head = i * 2 - 90;
        ring_glint_box_t *b = &boxes[i];
        ring_glint_box(&g, head, b);
        if (b->w > 240 || b->h > 240 || b->w * b->h > 14 * 1024) return 1;
        ring_glint_raster(&g, head, b, alpha);
        int n = ring_glint_pack(b, alpha, packed);
        if (!n) return 1;
        printf("static const uint8_t glint_%d[] = {\n", i);
        for (int j = 0; j < n; j++) printf("%u,%s", packed[j], j % 32 == 31 ? "\n" : "");
        puts("};");
    }
    puts("static const glint_step_t GLINT_ART[] = {");
    for (int i = 0; i < 180; i++) {
        ring_glint_box_t b = boxes[i];
        printf("    {{%d,%d,%d,%d},glint_%d},\n", b.x, b.y, b.w, b.h, i);
    }
    puts("};");
    return fflush(stdout) != 0;
}
