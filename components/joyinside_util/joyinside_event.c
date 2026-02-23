
#include "joyinside_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"

#include "joyinside_err.h"


#define JOYINSIDE_EVENT_WAIT 0x0
#define JOYINSIDE_EVENT_UNKONW 0xFFFFFFFF

/* 事件回调函数 */
typedef void (*joyinside_event_cb_t)(int event, void *data);

typedef struct joyinside_event_process {
    joyinside_event_cb_t cb;
    int event;
    void *data;
    struct joyinside_event_process *next;
}joyinside_event_process_t;

struct joyinside_event {
    int running;
    QueueHandle_t event_queue;
    SemaphoreHandle_t event_semaphonre;
    joyinside_event_process_t *event_process_list;
};
static struct joyinside_event *g_event = NULL;

static joyinside_event_process_t *find_process(int event)
{   
    joyinside_event_process_t *tmp = NULL;
    for (tmp = g_event->event_process_list; tmp != NULL; tmp = tmp->next) {
        if (tmp->event == event) {
            break;
        }
    }
    return tmp;
}

joyinside_err_t joyinside_event_register(int event, joyinside_event_cb_t cb, void *data)
{   
    joyinside_event_process_t *process = find_process(event);
    if (process) {
        joyinside_log_warn("The event has the process callback.");
        return JOYINSIDE_ERR_INVALID_ARG;
    }

    process = (joyinside_event_process_t *)malloc(sizeof(joyinside_event_process_t));
    if (!process) {
        return ESP_ERR_NO_MEM;
    }
    process->cb = cb;
    process->event = event;
    process->data = data;

    if ( g_event->event_process_list ) {
        process->next = g_event->event_process_list;
    } else {
        process->next = NULL;
    }
    g_event->event_process_list = process;

    return JOYINSIDE_OK;
}

joyinside_err_t joyinside_set_event(int event)
{
    if (event == JOYINSIDE_EVENT_WAIT || event == JOYINSIDE_EVENT_UNKONW) {
        joyinside_log_err("The event Invalid parameter. Please check the event value.");
        return JOYINSIDE_ERR_INVALID_ARG;
    }

    joyinside_log_debug("Start set event %d", event);
    if(xQueueSend(g_event->event_queue, &event, 0) == pdPASS) {
        xSemaphoreGive(g_event->event_semaphonre);
        joyinside_log_debug("Set event %d success", event);
        return JOYINSIDE_OK;
    } else {
        joyinside_log_err("The event queue busy.");
        return JOYINSIDE_ERR_BUSY;
    }    
}

void joyinside_event_run()
{
    while(g_event->running) {
        if (uxQueueMessagesWaiting(g_event->event_queue) == 0) {
            xSemaphoreTake(g_event->event_semaphonre, portMAX_DELAY);
        }
        //joyinside_log_debug(">>>Wakeup to process the event.");
        int event = 0;
        while (xQueueReceive(g_event->event_queue, &event, 0) ==  pdTRUE) {
            //joyinside_log_debug(">>>> get the event: %d", event);
            joyinside_event_process_t *process_event = find_process(event);
            if (process_event) {
                //joyinside_log_debug(">>>> find the event process.");
                if (process_event->cb) {
                    joyinside_log_debug("Wakeup to process the event %d.", event);
                    //joyinside_log_verbose(">>>> call the event process function process the event.");
                    process_event->cb(event, process_event->data);
                    //joyinside_log_verbose(">>>> call the event process function process the event end.");
                }
            }
        }
    }

    if (g_event) {
        vQueueDelete(g_event->event_queue);
        vSemaphoreDelete(g_event->event_semaphonre);
        free(g_event);
        g_event = NULL;
    }

    return;
}

static void joyinside_event_process_task(void *params)
{
    joyinside_event_run();
    joyinside_log_warn("joyinside event task exit!!!!!!");
    vTaskDelete(NULL);
}

joyinside_err_t joyinside_event_init(int new_task)
{
    if (!g_event) {
        g_event = malloc(sizeof(struct joyinside_event));
        if (!g_event) {
            joyinside_log_err("OOM at alloc joyinside_event");
            return JOYINSIDE_ERR_NO_MEM;
        }
    }
    g_event->running = 1;
    g_event->event_semaphonre = xSemaphoreCreateBinary();
    if (!g_event->event_semaphonre) {
        joyinside_log_err("event xSemaphoreCreateBinary error.");
        return JOYINSIDE_ERR_FAIL;
    }
    g_event->event_queue = xQueueCreate(5, sizeof(int));
    if (!g_event->event_queue) {
        vSemaphoreDelete(g_event->event_semaphonre);
        joyinside_log_err("Create event queue error.");
        return JOYINSIDE_ERR_FAIL;
    }
    g_event->event_process_list = NULL;
    
    if (new_task) {
        xTaskCreate(joyinside_event_process_task, "st", 8192, NULL, 1, NULL);
    }
    return JOYINSIDE_OK;
}

void joyinside_event_finish()
{
    if (!g_event)
        return;
    g_event->running = 0;
    
    joyinside_set_event(JOYINSIDE_EVENT_UNKONW);
    return;
}



