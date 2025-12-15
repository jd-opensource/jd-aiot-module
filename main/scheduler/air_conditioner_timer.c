

#include "hal_log.h"
#include "object_model.h"
#include "ac_protocol.h"
#include "timer_scheduler.h"
#include "air_conditioner_timer.h"


#define TIMER_DEFAULT_NAME      "timer"

static timer_prop_t timer_props[MAX_TIMER_TASK_COUNT] = {0};


static void air_conditioner_timer_cb(void *user_data)
{
    ac_set_value_t val = {0};
    val.type = XIOT_PROPERTY_TYPE_BOOL;
    val.val_bool = (bool)user_data;
    ac_set_command_status(AC_CMD_POWER, val);
    ac_send_protocol();
}

int air_conditioner_set_timer(uint32_t piid, uint32_t timestamp, uint32_t countdown_sec, bool on_off, bool valid)
{
    timer_task_t *task = NULL;
    if (piid == AC_PIID_COUNTDOWN_TIMER) {
        if (valid) {
            task = create_oneshot_task_delay(TIMER_DEFAULT_NAME, countdown_sec, air_conditioner_timer_cb, (void *)on_off);
            if (!task) return -1;
        } else {
            delete_oneshot_task(timer_props[MAX_TIMER_TASK_COUNT - 1].timer_id);
        }
        timer_props[MAX_TIMER_TASK_COUNT - 1].is_countdown = true;
        timer_props[MAX_TIMER_TASK_COUNT - 1].timestamp_sec = timestamp;
        timer_props[MAX_TIMER_TASK_COUNT - 1].countdown_sec = countdown_sec;
        timer_props[MAX_TIMER_TASK_COUNT - 1].on_off = on_off;
        timer_props[MAX_TIMER_TASK_COUNT - 1].valid = valid;
        if (task) {
            timer_props[MAX_TIMER_TASK_COUNT - 1].timer_id = task->id;
        } else {
            timer_props[MAX_TIMER_TASK_COUNT - 1].timer_id = 0;
        }
    } else {
        int index = piid - AC_PIID_TIMER_1;
        if (valid) {
            task = create_oneshot_task_timestamp(TIMER_DEFAULT_NAME, timestamp, air_conditioner_timer_cb, (void *)on_off);
            if (!task) return -1; 
        } else {
            delete_oneshot_task(timer_props[index].timer_id);
        }       
        timer_props[index].is_countdown = true;
        timer_props[index].timestamp_sec = timestamp;
        timer_props[index].countdown_sec = countdown_sec;
        timer_props[index].on_off = on_off;
        timer_props[index].valid = valid;
        if (task) {
            timer_props[MAX_TIMER_TASK_COUNT - 1].timer_id = task->id;
        } else {
            timer_props[MAX_TIMER_TASK_COUNT - 1].timer_id = 0;
        }
    }

    return 0;
}

timer_prop_t *air_conditioner_get_timer(uint32_t piid)
{
    if ((piid < AC_PIID_TIMER_MAX) && (piid >= AC_PIID_TIMER_1)) {
        return &timer_props[piid - AC_PIID_TIMER_1];
    } else {
        return &timer_props[MAX_TIMER_TASK_COUNT - 1];
    }
}



