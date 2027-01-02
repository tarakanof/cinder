#pragma once

#include <stdbool.h>

/* Pixel work of one LVGL frame shared by both cores (docs/features.md, Transition stalls). LVGL task only, one job at a time. */

/* Rows from to end - 1 of the job. Runs on both cores at once, never twice for a row. */
typedef void (*two_core_fn_t)(const void *job, int from, int end);

/* Once. False without memory for the second core's task: every job then runs in two_core_finish. */
bool two_core_init(void);
/* The other core begins on rows 0 to rows - 1, `step` (even) at a time. job must stay as it is until two_core_finish. */
void two_core_start(two_core_fn_t fn, const void *job, int rows, int step);
/* Does one step here; false: every row is done or in work on the other core. two_core_finish still has to follow. */
bool two_core_step(void);
/* Takes part and returns when every row is done. */
void two_core_finish(void);
