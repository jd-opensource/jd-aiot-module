/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "joyinside_err.h"

#include "joyinside_mutex.h"
#include "joyinside_log.h"

struct joyinside_mutex {
    SemaphoreHandle_t handle;
};
//typedef struct joyinside_mutex joyinside_mutex_t;

joyinside_mutex_t *joyinside_mutex_create()
{
    joyinside_mutex_t *mutex = (joyinside_mutex_t *)malloc(sizeof(joyinside_mutex_t));
    if (!mutex) {
        joyinside_log_err("OOM at alloc mutex");
        return NULL;
    }
    mutex->handle = xSemaphoreCreateMutex();
    if (!mutex->handle) {
        joyinside_log_err("xSemaphoreCreateMutex create fail.");
        free(mutex);
        return NULL;
    } 
    return mutex;
}

void joyinside_mutex_destory(joyinside_mutex_t *mutex)
{
    if (!mutex) {
        return;
    }
    vSemaphoreDelete(mutex->handle);
    free(mutex);
    return;
}

int joyinside_mutex_lock(joyinside_mutex_t *mutex)
{
    int ret = xSemaphoreTake(mutex->handle, portMAX_DELAY);
    if (ret == pdTRUE) {
        return JOYINSIDE_OK;
    }
    return JOYINSIDE_ERR_FAIL;
}

int joyinside_mutex_unlock(joyinside_mutex_t *mutex)
{
    int ret = xSemaphoreGive(mutex->handle);
    if (ret == pdTRUE) {
        return JOYINSIDE_OK;
    }
    return JOYINSIDE_ERR_FAIL;
}

int joyinside_mutex_trylock(joyinside_mutex_t *mutex)
{
    int ret = xSemaphoreTake(mutex->handle, pdMS_TO_TICKS(100));
    if (ret == pdTRUE) {
        return JOYINSIDE_OK;
    }
    return JOYINSIDE_ERR_FAIL;
}
