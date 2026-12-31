#include "two_core.h"

#include <stdatomic.h>
#include <stddef.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static struct {
    SemaphoreHandle_t go, done;
    two_core_fn_t fn;
    const void *job;
    int rows, step;
    atomic_int next;
    bool ready;
} T;

bool two_core_step(void)
{
    int from = atomic_fetch_add(&T.next, T.step);
    if (from >= T.rows) return false;
    T.fn(T.job, from, from + T.step < T.rows ? from + T.step : T.rows);
    return true;
}

static void take_rows(void)
{
    while (two_core_step()) {}
}

static void helper_task(void *arg)
{
    (void)arg;
    for (;;) {
        xSemaphoreTake(T.go, portMAX_DELAY);
        take_rows();
        xSemaphoreGive(T.done);
    }
}

bool two_core_init(void)
{
    T.go = xSemaphoreCreateBinary();
    T.done = xSemaphoreCreateBinary();
    T.ready = T.go && T.done && xTaskCreatePinnedToCoreWithCaps(helper_task, "two_core", 4096, NULL, 6, NULL, 1, MALLOC_CAP_SPIRAM) == pdPASS;
    if (!T.ready) ESP_LOGW("cinder", "no memory for the second core's drawing task: one core draws alone");
    return T.ready;
}

void two_core_start(two_core_fn_t fn, const void *job, int rows, int step)
{
    T.fn = fn;
    T.job = job;
    T.rows = rows;
    T.step = step;
    atomic_store(&T.next, 0);
    if (T.ready) xSemaphoreGive(T.go);
}

void two_core_finish(void)
{
    take_rows();
    if (T.ready) xSemaphoreTake(T.done, portMAX_DELAY);
}
