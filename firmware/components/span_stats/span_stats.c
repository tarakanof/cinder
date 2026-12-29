#include "span_stats.h"

#include <string.h>

#define STRIPS(k) k "01", k "02", k "03", k "04", k "05", k "06", k "07", k "08", k "09", k "10", k "11", k "12"

static const char *const NAMES[SPAN_COUNT] = {"update", "fade", "label", "v15_render", "arc_text",
                                              "ring", "m8", "cover_fetch", "cover_decode", "rim", "large", "full", "switch", "wipe",
                                              "wx_bake", "wx_ready", "wipe_last", "reveal",
                                              "first_draw", "bot_setup", "bot_pose", "bot_tick",
                                              "wipe_one", "wipe_multi", "wipe_io", "wipe_cpu", "wipe_gap",
                                              "wipe_prep", "wipe_wait", "pre_nav", "nav", "wx_hide", "wx_detach", "wx_free", "fx", "poll", "dispatch", "moments", "pose_calc", "bot_bind",
                                              "mid_start", "mid_poll", "mid_input", "mid_moments", "mid_calc", "mid_bind", "mid_pose", "mid_tick", "mid_fx", "host_label",
                                              "last_prep", "last_wait", "last_io", "last_gap", "last_pose", "last_plain",
                                              "last_multi", "last_one", "next_draw", "next_gap",
                                              "next_idle", "next_prep", "next_wait", "next_pose", "next_plain", "next_empty", "after_gap",
                                              "iris_keep", "iris_mix", "iris_new", "iris_new_px", "wipe_px", "wipe_sends",
                                              "face_step", "face_draw", "face_px",
                                              STRIPS("gap_"), "gap_13", "gap_14", "gap_15", "gap_16", "gap_17", "gap_18", "gap_19", "gap_20", "gap_21",
                                              "gap_22", "gap_23", "gap_24", "gap_25", "gap_26", "gap_27", "gap_28", "gap_29", "gap_30",
                                              STRIPS("prep_"),
                                              STRIPS("draw_"), STRIPS("frame_")};

const char *span_name(int id)
{
    return id >= 0 && id < SPAN_COUNT ? NAMES[id] : "";
}

void span_stats_init(span_stats_t *s, int64_t now_us)
{
    memset(s, 0, sizeof *s);
    s->since_us = now_us;
}

void span_stats_add(span_stats_t *s, int id, int64_t us)
{
    if (id < 0 || id >= SPAN_COUNT) return;
    if (us < 0) us = 0;
    span_t *sp = &s->span[id];
    sp->n++;
    sp->total_us += us;
    if (us > sp->max_us) sp->max_us = us;
}

int64_t span_avg_us(const span_t *sp)
{
    return sp->n ? (sp->total_us + (int64_t)sp->n / 2) / sp->n : 0;
}
