#include <string.h>
#include "dev_info.h"
#include "hal_kv_db.h"
#include "hal_log.h"
#include "object_model.h"
#include "ac_protocol.h"
#include "timer_scheduler.h"
#include "air_conditioner_timer.h"
#include "cloud.h"
#include "global.h"


#define TIMER_DEFAULT_NAME      "timer"

static timer_prop_t timer_props[TIMER_PROP_MAX_NUM] = {0};


int set_timer_props(void)
{
    return hal_kv_set(KV_TIMER_CONFIG, timer_props, sizeof(timer_prop_t) * TIMER_PROP_MAX_NUM);
}

static void air_conditioner_timer_cb(void *user_data)
{
    if (user_data == NULL) {
        hal_log_err("timer callbakc user_data is null");
    }
    timer_prop_t *timer_p = (timer_prop_t *)user_data;
    ac_set_value_t val = {0};
    val.type = XIOT_PROPERTY_TYPE_BOOL;
    val.val_bool = timer_p->on_off;
    ac_set_command_status(AC_CMD_POWER, val);
    ac_send_protocol();

    timer_p->valid = false;
    set_timer_props();

    xiot_props_t *props = (xiot_props_t *)calloc(1, sizeof(xiot_props_t));
    if (!props) {
        hal_log_err("malloc props failed\r\n");
        return;
    }
    if (timer_p->is_countdown) {
        props->prop_cnt = COUNTDOWN_COMBINATION_NUM;
        props->infos = (xiot_prop_info_t *)calloc(COUNTDOWN_COMBINATION_NUM, sizeof(xiot_prop_info_t));
        if (!props->infos) {
            hal_log_err("malloc props->infos fail \r\n");
            free(props);
            return;
        }
        props->vals = (xiot_prop_val_t *)calloc(COUNTDOWN_COMBINATION_NUM, sizeof(xiot_prop_val_t));
        if (!props->vals) {
            hal_log_err("malloc props->vals fail \r\n");
            free(props->infos);
            free(props);
            return;
        }

        props->infos[TIMER_COMBINATION_TIME].piid = AC_PIID_TIME;
        props->vals[TIMER_COMBINATION_TIME].type = XIOT_PROPERTY_TYPE_UINT32;
        props->vals[TIMER_COMBINATION_TIME].u = timer_p->timestamp_sec;

        props->infos[TIMER_COMBINATION_TIME].piid = AC_PIID_SWITCH;
        props->vals[TIMER_COMBINATION_TIME].type = XIOT_PROPERTY_TYPE_BOOL;
        props->vals[TIMER_COMBINATION_TIME].u = timer_p->on_off;

        props->infos[TIMER_COMBINATION_TIME].piid = AC_PIID_VAL;
        props->vals[TIMER_COMBINATION_TIME].type = XIOT_PROPERTY_TYPE_BOOL;
        props->vals[TIMER_COMBINATION_TIME].u = timer_p->valid;
        
        props->infos[TIMER_COMBINATION_TIME].piid = AC_PIID_COUNTDOWN;
        props->vals[TIMER_COMBINATION_TIME].type = XIOT_PROPERTY_TYPE_UINT32;
        props->vals[TIMER_COMBINATION_TIME].u = timer_p->countdown_sec;

        props->infos[TIMER_COMBINATION_COUNTDOWN].piid = AC_PIID_COUNTDOWN;
        props->vals[TIMER_COMBINATION_COUNTDOWN].type = XIOT_PROPERTY_TYPE_UINT32;
        props->vals[TIMER_COMBINATION_COUNTDOWN].u = timer_p->countdown_sec;
    } else {
        props->prop_cnt = TIMER_COMBINATION_NUM;
        props->infos = (xiot_prop_info_t *)calloc(TIMER_COMBINATION_NUM, sizeof(xiot_prop_info_t));
        if (!props->infos) {
            hal_log_err("malloc props->infos fail \r\n");
            free(props);
            return;
        }
        props->vals = (xiot_prop_val_t *)calloc(TIMER_COMBINATION_NUM, sizeof(xiot_prop_val_t));
        if (!props->vals) {
            hal_log_err("malloc props->vals fail \r\n");
            free(props->infos);
            free(props);
            return;
        }
        props->infos[TIMER_COMBINATION_TIME].piid = AC_PIID_TIME;
        props->vals[TIMER_COMBINATION_TIME].type = XIOT_PROPERTY_TYPE_UINT32;
        props->vals[TIMER_COMBINATION_TIME].u = timer_p->timestamp_sec;

        props->infos[TIMER_COMBINATION_SWITCH].piid = AC_PIID_SWITCH;
        props->vals[TIMER_COMBINATION_SWITCH].type = XIOT_PROPERTY_TYPE_BOOL;
        props->vals[TIMER_COMBINATION_SWITCH].u = timer_p->on_off;

        props->infos[TIMER_COMBINATION_VAL].piid = AC_PIID_VAL;
        props->vals[TIMER_COMBINATION_VAL].type = XIOT_PROPERTY_TYPE_BOOL;
        props->vals[TIMER_COMBINATION_VAL].u = timer_p->valid;
    }
    char ids[XIOT_CLOUD_MSG_ID_STRING_SIZE] = {0};
    xcp_client_get_packet_id(get_xcp_client_ctx(), ids);
    xiot_prop_info_t xiot_info  = {0};
    xiot_info.did = global_did_get();
    xiot_info.siid = AC_SRV_TIMER;
    xiot_info.piid = timer_p->piid;

    xiot_prop_val_t xiot_val = {0};
    xiot_val.type = XIOT_PROPERTY_TYPE_COMBINATION;
    xiot_val.p = props;

    cJSON *prop_change = xiot_property_change_message_create(ids, &xiot_info, &xiot_val, 1);
    xcp_client_send(get_xcp_client_ctx(), prop_change);

    free(xiot_val.p->infos);
    free(xiot_val.p->vals);
    free(xiot_val.p);

    cJSON_Delete(prop_change);
}

int get_timer_props(void)
{
    int len = sizeof(timer_prop_t) * TIMER_PROP_MAX_NUM;
    int ret = hal_kv_get(KV_TIMER_CONFIG, timer_props, (int *)&len);
    if (ret != ESP_OK) {
        memset(timer_props, 0, sizeof(timer_prop_t) * TIMER_PROP_MAX_NUM);
        return ret;
    }

    timer_task_t *task = NULL;
    for (int i = 0; i < TIMER_PROP_MAX_NUM; i++) {
        // delete_oneshot_task(timer_props[i].timer_id);
        if (timer_props[i].valid) {
            task = create_oneshot_task_timestamp(TIMER_DEFAULT_NAME, timer_props[i].timestamp_sec, air_conditioner_timer_cb, &timer_props[i]);
        }
        if (task) {
            timer_props[i].timer_id = task->id;
        } else {
            timer_props[i].timer_id = 0;
        }
    }

    return ret;
}

int timer_props_reset(void)
{
    int ret = hal_kv_del(KV_TIMER_CONFIG);
    if (ret != ESP_OK) {
        hal_log_warn("delete timer props failed");
    }
    memset(timer_props, 0, sizeof(timer_prop_t) * TIMER_PROP_MAX_NUM);
    return ret;
}

int air_conditioner_set_timer(uint32_t piid, uint32_t timestamp, uint32_t countdown_sec, bool on_off, bool valid)
{
    timer_task_t *task = NULL;
    if (piid == AC_PIID_COUNTDOWN_TIMER) {
        delete_oneshot_task(timer_props[TIMER_PROP_MAX_NUM - 1].timer_id);
        timer_props[TIMER_PROP_MAX_NUM - 1].is_countdown = true;
        timer_props[TIMER_PROP_MAX_NUM - 1].timestamp_sec = timestamp;
        timer_props[TIMER_PROP_MAX_NUM - 1].countdown_sec = countdown_sec;
        timer_props[TIMER_PROP_MAX_NUM - 1].on_off = on_off;
        timer_props[TIMER_PROP_MAX_NUM - 1].valid = valid;
        timer_props[TIMER_PROP_MAX_NUM - 1].piid = piid;
        if (valid) {
            // task = create_oneshot_task_delay(TIMER_DEFAULT_NAME, countdown_sec, air_conditioner_timer_cb, timer);
            task = create_oneshot_task_timestamp(TIMER_DEFAULT_NAME, timestamp, air_conditioner_timer_cb, &timer_props[TIMER_PROP_MAX_NUM - 1]);
            if (!task) return -1;
        }
        if (task) {
            timer_props[TIMER_PROP_MAX_NUM - 1].timer_id = task->id;
        } else {
            timer_props[TIMER_PROP_MAX_NUM - 1].timer_id = 0;
        }
    } else {
        int index = piid - AC_PIID_TIMER_1;
        delete_oneshot_task(timer_props[index].timer_id);
        timer_props[index].is_countdown = false;
        timer_props[index].timestamp_sec = timestamp;
        timer_props[index].countdown_sec = countdown_sec;
        timer_props[index].on_off = on_off;
        timer_props[index].valid = valid;
        timer_props[index].piid = piid;
        if (valid) {
            task = create_oneshot_task_timestamp(TIMER_DEFAULT_NAME, timestamp, air_conditioner_timer_cb, &timer_props[index]);
            if (!task) return -1; 
        } 
        if (task) {
            timer_props[index].timer_id = task->id;
        } else {
            timer_props[index].timer_id = 0;
        }
    }
    int ret = set_timer_props();
    if (ret == ESP_OK) {
        hal_log_debug("save timer props success");
    } else {
        hal_log_err("save timer props failed");
    }

    return 0;
}

timer_prop_t *air_conditioner_get_timer(uint32_t piid)
{
    if ((piid < AC_PIID_TIMER_MAX) && (piid >= AC_PIID_TIMER_1)) {
        return &timer_props[piid - AC_PIID_TIMER_1];
    } else {
        return &timer_props[TIMER_PROP_MAX_NUM - 1];
    }
}

esp_err_t ac_timer_init(void)
{
    // esp_err_t err = get_timer_props(timer_props);
    esp_err_t err = timer_manager_init_evloop();
    if (err != ESP_OK) {
        return err;
    }
    err = get_timer_props();
    if (err != ESP_OK) {
        hal_log_err("get timer props failed");
    }
    return err;
}

