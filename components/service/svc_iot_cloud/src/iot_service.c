#include "iot_service.h"

#include <stdbool.h>

#include "joyinside_log.h"

#include "app_event.h"
#include "app_task.h"
#include "app_task_prio.h"
#include "iot_provision.h"
#include "iot_cloud.h"
#include "iot_spec.h"
#include "iot_timer.h"
#include "iot_us673_ota.h"
#include "iot_xmodem_ota.h"
#include "joyinside_ota.h"

static const char *TAG = "iot_service";

static volatile bool s_connecting;

/* Blocking connect worker (off the event-pump task): activate the cert, then start the client. */
static void connect_task(void *arg)
{
    /* 确认证书可用后启动云客户端。 */
    (void)arg;

    if (iot_provision_ensure_cert() != ESP_OK) {
        joyinside_log_warn(TAG, "xiot cert not available; control cloud connect skipped");
        goto done;
    }

    if (iot_cloud_start() != ESP_OK) {
        joyinside_log_warn(TAG, "xiot control cloud start failed");
    }
    /* 启动后的链路状态由回调转为云事件。 */

done:
    s_connecting = false;
    vTaskDelete(NULL);
}

static void on_cloud_connect(const app_event_t *evt, void *ctx)
{
    /* 处理云连接事件并按需创建连接任务。 */
    (void)evt;
    (void)ctx;

    /* AI 链路断开会重投此事件；单事件泵内去重无需加锁。 */
    if (iot_cloud_is_started() || s_connecting) {
        joyinside_log_warn(TAG, "xiot cloud connect ignored: already started/connecting");
        return;
    }
    s_connecting = true;

    /* 创建独立连接任务，避免阻塞事件泵。 */
    const app_task_spec_t spec = {
        .name        = "iot_conn",
        .fn          = connect_task,
        .stack_bytes = APP_TASK_STACK_IOT_CONNECT,
        .priority    = APP_TASK_PRIO_IOT_CONNECT,
        .core_id     = APP_TASK_CORE_ANY,
        .caps        = 0,
    };
    if (app_task_create(&spec, NULL, NULL) != ESP_OK) {
        joyinside_log_err(TAG, "Failed to spawn xiot cloud connect task");
        s_connecting = false;
    }
}

static esp_err_t iot_service_init(void *ctx)
{
    /* 订阅云连接事件。 */
    esp_err_t err = app_event_subscribe(APP_EVT_CLOUD_CONNECT, on_cloud_connect, ctx);
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "Failed to subscribe APP_EVT_CLOUD_CONNECT: %s", esp_err_to_name(err));
        return err;
    }
    /* 注册物模型上行处理。 */
    iot_spec_init();
    /* 注册 US673 OTA 处理与推送回调。 */
    iot_us673_ota_init();
    joyinside_ota_register_us673_ota(iot_us673_ota_start);
    /* 注册外部主机 XMODEM OTA 桥接。 */
    iot_xmodem_ota_init();
    /* 启动定时器任务并恢复持久化配置。 */
    iot_timer_init();
    joyinside_log_info(TAG, "Init 'iot_service': xcp_client control link wired");
    return ESP_OK;
}

static const app_service_t s_service = {
    .name = "iot_service",
    .init = iot_service_init,
    .start = NULL,
    .stop = NULL,
    .deinit = NULL,
    .ctx = NULL,
};

const app_service_t *iot_service(void)
{
    /* 返回物联网服务描述。 */
    return &s_service;
}
