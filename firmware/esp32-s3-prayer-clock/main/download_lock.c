#include "download_lock.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static SemaphoreHandle_t download_mutex;

void download_lock_init(void) {
    if (download_mutex == NULL) download_mutex = xSemaphoreCreateMutex();
}

bool download_lock_take(uint32_t wait_ms) {
    /* Without a lock (allocation failed) downloads proceed as before. */
    return download_mutex == NULL ||
        xSemaphoreTake(download_mutex, pdMS_TO_TICKS(wait_ms)) == pdTRUE;
}

void download_lock_give(void) {
    if (download_mutex != NULL) xSemaphoreGive(download_mutex);
}
