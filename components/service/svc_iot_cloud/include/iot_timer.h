/* 云端可配置的设备定时器和闹钟。 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "xcp_client.h"

#ifdef __cplusplus
extern "C"
{
#endif

esp_err_t iot_timer_init(void);

int device_set_timer(uint32_t piid, uint32_t timestamp, uint32_t countdown_sec, bool on_off, bool valid);

void iot_timer_prop_read_fill(uint32_t piid, xiot_prop_result_t *out);

void iot_timer_prop_write(uint32_t piid, const xiot_prop_val_t *val, xiot_prop_result_t *result);

void iot_timer_notify(void *client);

void iot_timer_combination_release(xiot_prop_val_t *val);

#ifdef __cplusplus
}
#endif
