/*
 * iot_timer.h — cloud-configurable device timers / alarms.
 *
 * Clean-room port of the reference scheduler/{timer_scheduler,device_timer}.c.
 * The reference kept a generic sorted one-shot scheduler (linked list + worker
 * poll) whose only client, device_timer, ever created ONESHOT-timestamp tasks.
 * That generality is unused, so this collapses to a fixed 25-slot persistent
 * table driven by a single worker task that wakes at the next due timestamp
 * (or on a set/delete), scans for due alarms, and fires them. Behaviour is
 * equivalent; no linked list, no per-timer allocation, no fixed poll.
 *
 * When a timer fires it notifies the MCU host over the AT UART (TIMER_SWITCH,
 * fire-and-forget) and reports the new timer state to the xiot cloud
 * (property change). The 25 slots are xiot timer-service properties: piids
 * XIOT_PIID_TIMER_1..24 map to slots 0..23 and the countdown timer (piid 100)
 * to slot 24 — matching the reference wire contract.
 *
 * The table is persisted to NVS (KV_TIMER_CONFIG) so alarms survive reboots;
 * a factory reset clears the key (app_system). Private to svc_iot_cloud.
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
 * @brief  Start the timer worker and restore persisted alarms from NVS
 *
 * @note   Call once from svc_iot_cloud init. Restored alarms whose timestamp is
 *         already in the past fire shortly after the wall clock becomes valid.
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_STATE If already started
 *       - ESP_ERR_NO_MEM        If the mutex or worker task could not be created
 */
esp_err_t iot_timer_init(void);

/**
 * @brief  Set / update / clear one timer slot (cloud downlink)
 *
 * @param[in]  piid          XIOT_PIID_TIMER_1..24, or XIOT_PIID_COUNTDOWN_TIMER
 * @param[in]  timestamp     Fire time (epoch seconds)
 * @param[in]  countdown_sec Countdown length (countdown timer only)
 * @param[in]  on_off        Switch state carried to the host on fire
 * @param[in]  valid         true to arm, false to clear the slot
 *
 * @return 0 on success, -1 on an invalid piid
 */
int device_set_timer(uint32_t piid, uint32_t timestamp, uint32_t countdown_sec, bool on_off, bool valid);

/**
 * @brief  Fill a read-property result with one timer slot as a COMBINATION value
 *
 * @note   On success @p out->val owns a combination allocation; release it with
 *         iot_timer_combination_release() once serialised. On an invalid piid or
 *         OOM the result status is set to failure.
 *
 * @param[in]   piid  Timer piid being read
 * @param[out]  out   Read-property result to fill
 */
void iot_timer_prop_read_fill(uint32_t piid, xiot_prop_result_t *out);

/**
 * @brief  Apply a cloud write to a timer slot (COMBINATION value)
 *
 * @note   Parses the combination, updates the slot, and echoes the new state
 *         back to the cloud as a property change (1:1 with the reference).
 *
 * @param[in]   piid    Timer piid being written
 * @param[in]   val     Combination value from the query (not consumed)
 * @param[out]  result  Result to mark failed on a type mismatch
 */
void iot_timer_prop_write(uint32_t piid, const xiot_prop_val_t *val, xiot_prop_result_t *result);

/**
 * @brief  Report every timer slot to the cloud (property notify)
 *
 * @param[in]  client  xcp_client handle
 */
void iot_timer_notify(void *client);

/**
 * @brief  Release a COMBINATION value produced by this module
 *
 * @note   Safe on NULL / non-combination values.
 *
 * @param[in,out]  val  Value whose combination allocation is freed
 */
void iot_timer_combination_release(xiot_prop_val_t *val);

#ifdef __cplusplus
}
#endif
