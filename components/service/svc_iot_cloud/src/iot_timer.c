#include "iot_timer.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "joyinside_log.h"

#include "app_mem.h"
#include "app_task.h"
#include "app_task_prio.h"
#include "drv_at_uart.h"
#include "svc_dev_info.h"

#include "iot_cloud.h"
#include "object_model.h"

static const char *TAG = "iot_timer";

/* AT control-plane host notify sent when a timer fires (protocol.c 1:1). */
#define IOT_TIMER_SWITCH_CMD        0x0109

#define IOT_TIMER_MAX               (XIOT_PIID_TIMER_MAX - XIOT_PIID_TIMER_1 + 1)   /* 25: slots 0..23 + countdown slot 24 */
#define IOT_TIMER_COUNTDOWN_SLOT    (IOT_TIMER_MAX - 1)
#define IOT_DID_MAX                 64

/* Bounded wall-clock re-check while at least one alarm is armed. The wall clock
   can be adjusted underneath us (BLE settimeofday / AT TIME_SYNC / a restored
   alarm whose epoch only becomes reachable once the clock is set) and nothing
   posts an event for that, so the worker re-reads time() at least this often
   instead of sleeping monotonically all the way to a possibly-stale deadline.
   With no alarm armed it blocks indefinitely (zero idle wakeups). */
#define IOT_TIMER_RECHECK_MS        2000

typedef struct {
    uint32_t timestamp_sec;
    uint32_t countdown_sec;
    uint32_t timer_id;          /* slot index, kept for KV-layout parity / logging */
    uint32_t piid;
    bool     on_off;
    bool     valid;
    bool     is_countdown;
} iot_timer_prop_t;

static iot_timer_prop_t  s_timers[IOT_TIMER_MAX];
/* Due-list scratch for the worker. Only timer_worker touches this (single
   task), so no lock needed; moved off the stack to cut ~700B from the worker's
   peak depth during a full-table fire. */
static iot_timer_prop_t  s_due[IOT_TIMER_MAX];
static SemaphoreHandle_t s_lock;
static TaskHandle_t      s_worker;
static bool              s_started;

static int slot_for_piid(uint32_t piid)
{
    if (piid == XIOT_PIID_COUNTDOWN_TIMER) {
        return IOT_TIMER_COUNTDOWN_SLOT;
    }
    if (piid >= XIOT_PIID_TIMER_1 && piid < XIOT_PIID_TIMER_MAX) {
        return (int)(piid - XIOT_PIID_TIMER_1);
    }
    return -1;
}

/* Persist the whole table. Caller holds s_lock so the blob is consistent. */
static void persist_locked(void)
{
    if (dev_info_set(KV_TIMER_CONFIG, s_timers, sizeof(s_timers)) != ESP_OK) {
        joyinside_log_err(TAG, "Failed to persist timer table");
    }
}

static void load_from_kv(void)
{
    if (dev_info_get(KV_TIMER_CONFIG, (char *)s_timers, sizeof(s_timers)) != ESP_OK) {
        memset(s_timers, 0, sizeof(s_timers));
        joyinside_log_info(TAG, "No stored timers");
    }
}

/* --- Combination value build / release --------------------------------------- */

static esp_err_t build_timer_combination(const iot_timer_prop_t *tp, xiot_prop_val_t *out_val)
{
    int n = tp->is_countdown ? COUNTDOWN_COMBINATION_NUM : TIMER_COMBINATION_NUM;

    xiot_props_t *props = app_mem_calloc_psram(1, sizeof(xiot_props_t));
    if (!props) {
        joyinside_log_err(TAG, "OOM building timer combination");
        return ESP_ERR_NO_MEM;
    }
    props->infos = app_mem_calloc_psram(n, sizeof(xiot_prop_info_t));
    props->vals  = app_mem_calloc_psram(n, sizeof(xiot_prop_val_t));
    if (!props->infos || !props->vals) {
        joyinside_log_err(TAG, "OOM building timer combination");
        app_mem_free(props->infos);
        app_mem_free(props->vals);
        app_mem_free(props);
        return ESP_ERR_NO_MEM;
    }
    props->prop_cnt = n;

    props->infos[TIMER_COMBINATION_TIME].piid = XIOT_PIID_TIME;
    props->vals[TIMER_COMBINATION_TIME].type  = XIOT_PROPERTY_TYPE_UINT32;
    props->vals[TIMER_COMBINATION_TIME].u     = tp->timestamp_sec;

    props->infos[TIMER_COMBINATION_SWITCH].piid = XIOT_PIID_SWITCH;
    props->vals[TIMER_COMBINATION_SWITCH].type  = XIOT_PROPERTY_TYPE_BOOL;
    props->vals[TIMER_COMBINATION_SWITCH].u     = tp->on_off ? 1 : 0;

    props->infos[TIMER_COMBINATION_VAL].piid = XIOT_PIID_VAL;
    props->vals[TIMER_COMBINATION_VAL].type  = XIOT_PROPERTY_TYPE_BOOL;
    props->vals[TIMER_COMBINATION_VAL].u     = tp->valid ? 1 : 0;

    if (tp->is_countdown) {
        props->infos[TIMER_COMBINATION_COUNTDOWN].piid = XIOT_PIID_COUNTDOWN;
        props->vals[TIMER_COMBINATION_COUNTDOWN].type  = XIOT_PROPERTY_TYPE_UINT32;
        props->vals[TIMER_COMBINATION_COUNTDOWN].u     = tp->countdown_sec;
    }

    out_val->type = XIOT_PROPERTY_TYPE_COMBINATION;
    out_val->p    = props;
    return ESP_OK;
}

void iot_timer_combination_release(xiot_prop_val_t *val)
{
    if (!val || val->type != XIOT_PROPERTY_TYPE_COMBINATION || !val->p) {
        return;
    }
    app_mem_free(val->p->infos);
    app_mem_free(val->p->vals);
    app_mem_free(val->p);
    val->p = NULL;
}

/* --- Fire path (worker task, no lock held) ----------------------------------- */

static void timer_report_change(const iot_timer_prop_t *snap)
{
    void *client = iot_cloud_get_client();
    if (!client || !iot_cloud_is_connected()) {
        return;
    }

    char did[IOT_DID_MAX] = {0};
    if (dev_info_get(KV_DEV_DID, did, sizeof(did)) != ESP_OK) {
        return;
    }

    xiot_prop_val_t val = {0};
    if (build_timer_combination(snap, &val) != ESP_OK) {
        return;
    }

    xiot_prop_info_t info = {0};
    info.did  = did;
    info.siid = XIOT_SRV_TIMER;
    info.piid = snap->piid;

    char ids[21] = {0};
    xcp_client_get_packet_id(client, ids);
    cJSON *report = xiot_property_change_message_create(ids, &info, &val, 1);
    if (report) {
        xcp_client_send(client, report);
        cJSON_Delete(report);
    }
    iot_timer_combination_release(&val);
}

static void timer_fire(const iot_timer_prop_t *snap)
{
    joyinside_log_info(TAG, "Timer fired: piid=%u on_off=%d", (unsigned)snap->piid, (int)snap->on_off);

    /* Notify the MCU host (fire-and-forget: no ack needed, and this is suppressed
       during an XMODEM transfer, which is the correct time to drop it). */
    uint8_t payload = snap->on_off ? 1 : 0;
    drv_at_uart_raw_send(IOT_TIMER_SWITCH_CMD, &payload, 1);

    /* Report the (now-cleared) alarm state to the cloud. */
    timer_report_change(snap);
}

static void timer_worker(void *arg)
{
    (void)arg;
    joyinside_log_info(TAG, "Timer worker started");

    while (1) {
        time_t now = 0;
        time(&now);

        iot_timer_prop_t *due = s_due;
        int due_cnt = 0;
        uint32_t next = UINT32_MAX;

        xSemaphoreTake(s_lock, portMAX_DELAY);
        for (int i = 0; i < IOT_TIMER_MAX; i++) {
            if (!s_timers[i].valid) {
                continue;
            }
            if (s_timers[i].timestamp_sec <= (uint32_t)now) {
                s_timers[i].valid = false;      /* consume before firing so it fires once */
                due[due_cnt++] = s_timers[i];
            } else if (s_timers[i].timestamp_sec < next) {
                next = s_timers[i].timestamp_sec;
            }
        }
        if (due_cnt > 0) {
            persist_locked();
        }
        xSemaphoreGive(s_lock);

        for (int i = 0; i < due_cnt; i++) {
            timer_fire(&due[i]);
        }

        TickType_t wait;
        if (next == UINT32_MAX) {
            wait = portMAX_DELAY;
        } else {
            /* Sleep exactly to the deadline when it is within one re-check window,
               otherwise cap at the window so a wall-clock adjustment is noticed. */
            uint32_t delta_sec = (next > (uint32_t)now) ? (next - (uint32_t)now) : 0U;
            uint32_t delta_ms = (delta_sec >= IOT_TIMER_RECHECK_MS / 1000U)
                                    ? IOT_TIMER_RECHECK_MS
                                    : delta_sec * 1000U;
            wait = pdMS_TO_TICKS(delta_ms);
        }
        ulTaskNotifyTake(pdTRUE, wait);
    }
}

/* --- Public: set / read / write / notify ------------------------------------- */

esp_err_t iot_timer_init(void)
{
    if (s_started) {
        return ESP_ERR_INVALID_STATE;
    }

    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) {
        joyinside_log_err(TAG, "Failed to create timer mutex");
        return ESP_ERR_NO_MEM;
    }

    load_from_kv();

    const app_task_spec_t spec = {
        .name        = "iot_timer",
        .fn          = timer_worker,
        .stack_bytes = APP_TASK_STACK_TIMER_SCHED,
        .priority    = APP_TASK_PRIO_TIMER_SCHED,
        .core_id     = APP_TASK_CORE_ANY,
        .caps        = 0,
    };
    if (app_task_create(&spec, NULL, &s_worker) != ESP_OK) {
        joyinside_log_err(TAG, "Failed to create timer worker");
        vSemaphoreDelete(s_lock);
        s_lock = NULL;
        return ESP_ERR_NO_MEM;
    }

    s_started = true;
    joyinside_log_info(TAG, "Device timer ready (%d slots)", IOT_TIMER_MAX);
    return ESP_OK;
}

int device_set_timer(uint32_t piid, uint32_t timestamp, uint32_t countdown_sec, bool on_off, bool valid)
{
    if (!s_lock) {
        joyinside_log_err(TAG, "Set timer: subsystem not started");
        return -1;
    }
    int slot = slot_for_piid(piid);
    if (slot < 0) {
        joyinside_log_warn(TAG, "Set timer rejected: invalid piid %u", (unsigned)piid);
        return -1;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_timers[slot].is_countdown  = (piid == XIOT_PIID_COUNTDOWN_TIMER);
    s_timers[slot].timestamp_sec = timestamp;
    s_timers[slot].countdown_sec = countdown_sec;
    s_timers[slot].on_off        = on_off;
    s_timers[slot].valid         = valid;
    s_timers[slot].piid          = piid;
    s_timers[slot].timer_id      = (uint32_t)slot;
    persist_locked();
    xSemaphoreGive(s_lock);

    joyinside_log_info(TAG, "Set timer slot=%d piid=%u ts=%u valid=%d", slot, (unsigned)piid, (unsigned)timestamp, (int)valid);

    /* Wake the worker to recompute its next deadline against the new table. */
    if (s_worker) {
        xTaskNotifyGive(s_worker);
    }
    return 0;
}

void iot_timer_prop_read_fill(uint32_t piid, xiot_prop_result_t *out)
{
    if (!out) {
        return;
    }
    if (!s_lock) {
        out->status = -1;
        out->description = "timer unavailable";
        out->val.type = XIOT_PROPERTY_TYPE_UNKOWN;
        return;
    }
    int slot = slot_for_piid(piid);
    if (slot < 0) {
        out->status = -1;
        out->description = "timer get failed";
        out->val.type = XIOT_PROPERTY_TYPE_UNKOWN;
        return;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    iot_timer_prop_t snap = s_timers[slot];
    xSemaphoreGive(s_lock);

    if (build_timer_combination(&snap, &out->val) != ESP_OK) {
        out->status = -1;
        out->description = "timer get failed";
        out->val.type = XIOT_PROPERTY_TYPE_UNKOWN;
    }
}

void iot_timer_prop_write(uint32_t piid, const xiot_prop_val_t *val, xiot_prop_result_t *result)
{
    if (!val || !result) {
        return;
    }
    if (val->type != XIOT_PROPERTY_TYPE_COMBINATION || !val->p) {
        result->status = -1;
        result->description = "property type error";
        return;
    }

    uint32_t timestamp = 0;
    uint32_t countdown = 0;
    bool on_off = false;
    bool valid = false;

    xiot_props_t *props = val->p;
    /* TIME/COUNTDOWN are read here as INT32 while build_timer_combination reports
       them as UINT32. This asymmetry is the on-wire contract (the cloud sends
       timer TIME/COUNTDOWN as INT32; the type tag is decided on the MCU/spec
       side), kept 1:1 with the reference cloud.c. Do NOT "align" write to UINT32
       — that would drop legal writes and leave timestamp 0, firing armed timers
       immediately. */
    for (int i = 0; i < props->prop_cnt; i++) {
        xiot_prop_info_t *pinfo = props->infos + i;
        xiot_prop_val_t *pval = props->vals + i;
        switch (pinfo->piid) {
        case XIOT_PIID_TIME:
            if (pval->type == XIOT_PROPERTY_TYPE_INT32) {
                timestamp = (uint32_t)pval->i;
            }
            break;
        case XIOT_PIID_SWITCH:
            if (pval->type == XIOT_PROPERTY_TYPE_BOOL) {
                on_off = pval->u ? true : false;
            }
            break;
        case XIOT_PIID_VAL:
            if (pval->type == XIOT_PROPERTY_TYPE_BOOL) {
                valid = pval->u ? true : false;
            }
            break;
        case XIOT_PIID_COUNTDOWN:
            if (pval->type == XIOT_PROPERTY_TYPE_INT32) {
                countdown = (uint32_t)pval->i;
            }
            break;
        default:
            break;
        }
    }

    joyinside_log_info(TAG, "Write timer piid=%u ts=%u on_off=%d valid=%d cd=%u",
             (unsigned)piid, (unsigned)timestamp, (int)on_off, (int)valid, (unsigned)countdown);
    if (device_set_timer(piid, timestamp, countdown, on_off, valid) != 0) {
        result->status = -1;
        result->description = "timer piid not support";
        return;
    }

    /* Echo the new state back to the cloud as a property change (1:1 reference).
       The received combination is reused, so nothing is freed here. */
    void *client = iot_cloud_get_client();
    if (!client || !iot_cloud_is_connected()) {
        return;
    }
    char did[IOT_DID_MAX] = {0};
    if (dev_info_get(KV_DEV_DID, did, sizeof(did)) != ESP_OK) {
        return;
    }
    xiot_prop_info_t info = {0};
    info.did  = did;
    info.siid = XIOT_SRV_TIMER;
    info.piid = piid;
    char ids[21] = {0};
    xcp_client_get_packet_id(client, ids);
    cJSON *report = xiot_property_change_message_create(ids, &info, (xiot_prop_val_t *)val, 1);
    if (report) {
        xcp_client_send(client, report);
        cJSON_Delete(report);
    }
}

void iot_timer_notify(void *client)
{
    if (!client || !s_lock) {
        return;
    }

    iot_timer_prop_t snap[IOT_TIMER_MAX];
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memcpy(snap, s_timers, sizeof(snap));
    xSemaphoreGive(s_lock);

    xiot_prop_info_t *infos = app_mem_calloc_psram(IOT_TIMER_MAX, sizeof(xiot_prop_info_t));
    xiot_prop_val_t *vals = app_mem_calloc_psram(IOT_TIMER_MAX, sizeof(xiot_prop_val_t));
    if (!infos || !vals) {
        joyinside_log_err(TAG, "OOM in timer notify");
        app_mem_free(infos);
        app_mem_free(vals);
        return;
    }

    char did[IOT_DID_MAX] = {0};
    dev_info_get(KV_DEV_DID, did, sizeof(did));

    for (int i = 0; i < IOT_TIMER_MAX; i++) {
        uint32_t piid = XIOT_PIID_TIMER_1 + i;
        infos[i].did  = did;
        infos[i].siid = XIOT_SRV_TIMER;
        infos[i].piid = (piid == XIOT_PIID_TIMER_MAX) ? XIOT_PIID_COUNTDOWN_TIMER : piid;
        build_timer_combination(&snap[i], &vals[i]);
    }

    char ids[21] = {0};
    xcp_client_get_packet_id(client, ids);
    cJSON *notify = xiot_property_notify_message_create(ids, infos, vals, IOT_TIMER_MAX);
    if (notify) {
        xcp_client_send(client, notify);
        cJSON_Delete(notify);
    }

    for (int i = 0; i < IOT_TIMER_MAX; i++) {
        iot_timer_combination_release(&vals[i]);
    }
    app_mem_free(infos);
    app_mem_free(vals);
}
