
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "esp_err.h"

#include "joyinside_mutex.h"
#include "joyinside_log.h"

static const char *TAG = "mutex";

struct joyinside_mutex {
    SemaphoreHandle_t handle;
};
//typedef struct joyinside_mutex joyinside_mutex_t;

joyinside_mutex_t *joyinside_mutex_create()
{
    joyinside_mutex_t *mutex = (joyinside_mutex_t *)malloc(sizeof(joyinside_mutex_t));
    if (!mutex) {
        joyinside_log_err(TAG, "OOM at alloc mutex");
        return NULL;
    }
    mutex->handle = xSemaphoreCreateMutex();
    if (!mutex->handle) {
        joyinside_log_err(TAG, "xSemaphoreCreateMutex create fail.");
        free(mutex);
        return NULL;
    }
    return mutex;
}

void joyinside_mutex_destroy(joyinside_mutex_t *mutex)
{
    if (!mutex) {
        return;
    }
    vSemaphoreDelete(mutex->handle);
    free(mutex);
    return;
}

esp_err_t joyinside_mutex_lock(joyinside_mutex_t *mutex)
{
    if (!mutex) {
        return ESP_ERR_INVALID_ARG;
    }
    int ret = xSemaphoreTake(mutex->handle, portMAX_DELAY);
    if (ret == pdTRUE) {
        return ESP_OK;
    }
    return ESP_FAIL;
}

esp_err_t joyinside_mutex_unlock(joyinside_mutex_t *mutex)
{
    if (!mutex) {
        return ESP_ERR_INVALID_ARG;
    }
    int ret = xSemaphoreGive(mutex->handle);
    if (ret == pdTRUE) {
        return ESP_OK;
    }
    return ESP_FAIL;
}

esp_err_t joyinside_mutex_trylock(joyinside_mutex_t *mutex)
{
    if (!mutex) {
        return ESP_ERR_INVALID_ARG;
    }
    int ret = xSemaphoreTake(mutex->handle, pdMS_TO_TICKS(100));
    if (ret == pdTRUE) {
        return ESP_OK;
    }
    return ESP_FAIL;
}
