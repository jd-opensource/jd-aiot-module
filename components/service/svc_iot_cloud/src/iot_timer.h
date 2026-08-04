/*
 * iot_timer.h — cloud-configurable device timers / alarms.
 * Fixed 25-slot persistent table driven by one worker task; firing notifies the
 * MCU host over AT UART and reports state to the cloud. Table persists to NVS.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "xcp_client.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Start the timer worker and restore persisted alarms from NVS.
 * @note  Call once from svc_iot_cloud init.
 * @return ESP_OK, ESP_ERR_INVALID_STATE if already started, ESP_ERR_NO_MEM on OOM.
 */
esp_err_t iot_timer_init(void);

/**
 * @brief Set / update / clear one timer slot (cloud downlink).
 * @param[in] piid          XIOT_PIID_TIMER_1..24, or XIOT_PIID_COUNTDOWN_TIMER
 * @param[in] timestamp     Fire time (epoch seconds)
 * @param[in] countdown_sec Countdown length (countdown timer only)
 * @param[in] on_off        Switch state carried to the host on fire
 * @param[in] valid         true to arm, false to clear the slot
 * @return 0 on success, -1 on an invalid piid
 */
int device_set_timer(uint32_t piid, uint32_t timestamp, uint32_t countdown_sec, bool on_off, bool valid);

/**
 * @brief Fill a read-property result with one timer slot as a COMBINATION value.
 * @note  On success out->val owns an allocation; release with
 *        iot_timer_combination_release(). Failure sets the result status.
 * @param[in]  piid  Timer piid being read
 * @param[out] out   Read-property result to fill
 */
void iot_timer_prop_read_fill(uint32_t piid, xiot_prop_result_t *out);

/**
 * @brief Apply a cloud write to a timer slot (COMBINATION value).
 * @note  Parses the combination, updates the slot, echoes the new state back.
 * @param[in]  piid    Timer piid being written
 * @param[in]  val     Combination value from the query (not consumed)
 * @param[out] result  Result to mark failed on a type mismatch
 */
void iot_timer_prop_write(uint32_t piid, const xiot_prop_val_t *val, xiot_prop_result_t *result);

/**
 * @brief Report every timer slot to the cloud (property notify).
 * @param[in] client xcp_client handle
 */
void iot_timer_notify(void *client);

/**
 * @brief Release a COMBINATION value produced by this module.
 * @note  Safe on NULL / non-combination values.
 * @param[in,out] val Value whose combination allocation is freed
 */
void iot_timer_combination_release(xiot_prop_val_t *val);

#ifdef __cplusplus
}
#endif
