#include <stdio.h>
#include <string.h>

#include "span_stats.h"

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

int main(void)
{
    static span_stats_t s;
    span_stats_init(&s, 500);
    CHECK(s.since_us == 500 && s.span[SPAN_FADE].n == 0 && span_avg_us(&s.span[SPAN_FADE]) == 0, "fresh table is empty");
    span_stats_add(&s, SPAN_FADE, 1000);
    span_stats_add(&s, SPAN_FADE, 4000);
    span_stats_add(&s, SPAN_FADE, 2500);
    span_stats_add(&s, SPAN_RING, 90);
    CHECK(s.span[SPAN_FADE].n == 3 && s.span[SPAN_FADE].total_us == 7500 && s.span[SPAN_FADE].max_us == 4000, "fade n %u total %lld max %lld",
          s.span[SPAN_FADE].n, (long long)s.span[SPAN_FADE].total_us, (long long)s.span[SPAN_FADE].max_us);
    CHECK(span_avg_us(&s.span[SPAN_FADE]) == 2500, "avg %lld", (long long)span_avg_us(&s.span[SPAN_FADE]));
    CHECK(s.span[SPAN_RING].n == 1 && s.span[SPAN_UPDATE].n == 0, "spans are independent");
    span_stats_add(&s, SPAN_FADE, -5);
    CHECK(s.span[SPAN_FADE].n == 4 && s.span[SPAN_FADE].total_us == 7500, "negative clamps to 0");
    span_stats_add(&s, -1, 10);
    span_stats_add(&s, SPAN_COUNT, 10);
    CHECK(s.span[SPAN_FADE].n == 4, "out of range ids are ignored");
    span_stats_add(&s, SPAN_M8, 1);
    span_stats_add(&s, SPAN_M8, 2);
    CHECK(span_avg_us(&s.span[SPAN_M8]) == 2, "avg rounds to nearest: %lld", (long long)span_avg_us(&s.span[SPAN_M8]));
    span_stats_init(&s, 9000);
    CHECK(s.since_us == 9000 && s.span[SPAN_FADE].n == 0 && s.span[SPAN_FADE].max_us == 0 && s.span[SPAN_RING].total_us == 0, "reset clears all");
    CHECK(strcmp(span_name(SPAN_COVER_DECODE), "cover_decode") == 0 && strcmp(span_name(SPAN_UPDATE), "update") == 0 && strcmp(span_name(SPAN_RIM), "rim") == 0 && span_name(SPAN_COUNT)[0] == 0, "names");
    for (int i = 0; i < SPAN_COUNT; i++) {
        CHECK(span_name(i) && span_name(i)[0], "missing span %d", i);
        for (int j = 0; j < i; j++) CHECK(strcmp(span_name(i), span_name(j)), "duplicate span %d and %d", i, j);
    }
    CHECK(!strcmp(span_name(SPAN_NEXT_IDLE), "next_idle") && !strcmp(span_name(SPAN_NEXT_PREP), "next_prep") &&
          !strcmp(span_name(SPAN_NEXT_WAIT), "next_wait") && !strcmp(span_name(SPAN_AFTER_GAP), "after_gap"),
          "post-wipe timing names");
    CHECK(!strcmp(span_name(SPAN_WX_LATE), "wx_late") && !strcmp(span_name(SPAN_ARRIVE_FRAME), "arrive_frame") &&
          !strcmp(span_name(SPAN_ARRIVE_PX), "arrive_px") && !strcmp(span_name(SPAN_KEEP_PAINT), "keep_paint") &&
          !strcmp(span_name(SPAN_REVEAL_LAG), "reveal_lag") && !strcmp(span_name(SPAN_STRIP_GAP), "gap_01"), "arrival timing names");
    CHECK(!strcmp(span_name(SPAN_STRIP_GAP + 1), "gap_02") && !strcmp(span_name(SPAN_STRIP_GAP + SPAN_GAPS - 1), "gap_30") && !strcmp(span_name(SPAN_STRIP_FRAME + SPAN_STRIPS - 1), "frame_24"),
          "strip numbers start at one");
    if (failures) return 1;
    printf("span_stats: ok\n");
    return 0;
}
