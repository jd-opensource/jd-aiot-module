#include "iot_service.h"

#include <stdbool.h>

#include "joyinside_log.h"

#include "app_event.h"
#include "app_task.h"
#include "app_task_prio.h"
#include "iot_provision.h"
#include "iot_cloud.h"
#include "iot_spec.h"
#include "iot_alarm.h"
#include "iot_timer.h"
#include "iot_us673_ota.h"
#include "iot_xmodem_ota.h"
#include "joyinside_ota.h"

/* IoT 服务日志标签。 */
static const char *TAG = "iot_service";
/* 由声学测试服务注册的活动态查询函数，避免 IoT 组件依赖其实现文件。 */
static bool (*s_audio_test_active)(void);

/**
 * @brief 注册声学测试活动态查询函数。
 * @param[in] active 声学测试活动态查询函数；传入 NULL 表示取消注册。
 * @return 无返回值。
 */
void iot_service_set_audio_test_guard(bool (*active)(void))
{
    s_audio_test_active = active;
}

/**
 * @brief 查询声学测试是否已进入资源占用阶段。
 * @return true：声学测试处于活动状态；false：声学测试未活动或查询函数未注册。
 */
bool iot_service_audio_test_active(void)
{
    return s_audio_test_active && s_audio_test_active();
}

/* XIOT 连接控制状态。 */
static struct
{
    volatile bool connecting;     /* 证书准备或客户端启动任务是否尚未结束。 */
    volatile bool suspended;      /* 声学测试是否禁止控制云运行。 */
    volatile bool resume_pending; /* 连接任务结束后是否需要补投连接事件。 */
    portMUX_TYPE mux;             /* 连接控制状态的临界区锁。 */
} s_connect =
{
    .mux = portMUX_INITIALIZER_UNLOCKED,
};

/**
 * @brief 向共享事件队列投递云连接事件，并在队列繁忙时有限重试。
 * @return ESP_OK：事件投递成功；其他错误码：重试后仍投递失败。
 */
static esp_err_t post_cloud_connect(void)
{
    /* 保存最近一次事件投递结果。 */
    esp_err_t err = ESP_FAIL;

    /* i 表示当前事件投递重试序号，最多执行三次。 */
    for (int i = 0; i < 3; i++)
    {
        err = app_event_post(APP_EVT_CLOUD_CONNECT);

        /* 事件投递成功时立即结束重试。 */
        if (err == ESP_OK)
        {
            return ESP_OK;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return err;
}

/**
 * @brief 在事件泵任务之外准备证书并启动 XIOT 云客户端。
 * @param[in] arg 任务入口参数，当前未使用。
 * @return 无返回值；任务完成后自行删除。
 */
static void connect_task(void *arg)
{
    (void)arg;

    /* 已发布暂停状态时跳过证书准备。 */
    if (s_connect.suspended)
    {
        goto done;
    }

    /* 证书不可用时结束本次连接任务。 */
    if (iot_provision_ensure_cert() != ESP_OK)
    {
        joyinside_log_warn(TAG, "xiot cert not available; control cloud connect skipped");
        goto done;
    }

    /* 证书准备期间切入暂停状态时跳过客户端启动。 */
    if (s_connect.suspended)
    {
        goto done;
    }

    /* 云客户端启动失败时记录告警。 */
    if (iot_cloud_start() != ESP_OK)
    {
        joyinside_log_warn(TAG, "xiot control cloud start failed");
    }
    /* 启动后的链路状态由回调转为云事件。 */

done:;
    /* 标记连接任务结束后是否需要补投连接事件。 */
    bool reconnect = false;

    taskENTER_CRITICAL(&s_connect.mux);
    s_connect.connecting = false;

    /* 子条件：存在待处理恢复请求；子条件：当前未处于暂停状态。 */
    if (s_connect.resume_pending && !s_connect.suspended)
    {
        s_connect.resume_pending = false;
        reconnect = true;
    }
    taskEXIT_CRITICAL(&s_connect.mux);

    /* 子条件：连接任务结束后需要重连；子条件：云连接事件投递失败。 */
    if (reconnect && post_cloud_connect() != ESP_OK)
    {
        taskENTER_CRITICAL(&s_connect.mux);
        s_connect.resume_pending = true;
        taskEXIT_CRITICAL(&s_connect.mux);
    }
    vTaskDelete(NULL);
}

/**
 * @brief 响应云连接事件并按需创建连接任务。
 * @param[in] evt 云连接事件，当前不读取事件内容。
 * @param[in] ctx 事件订阅上下文，当前未使用。
 * @return 无返回值。
 */
static void on_cloud_connect(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;

    /* 云客户端已经启动时忽略重复连接事件。 */
    if (iot_cloud_is_started())
    {
        joyinside_log_warn(TAG, "xiot cloud connect ignored: already started/connecting");
        return;
    }

    taskENTER_CRITICAL(&s_connect.mux);
    /* 保存暂停状态的一致快照。 */
    bool suspended = s_connect.suspended;
    /* 保存连接任务运行状态的一致快照。 */
    bool connecting = s_connect.connecting;

    /* 子条件：当前未暂停；子条件：当前没有连接任务运行。 */
    if (!suspended && !connecting)
    {
        s_connect.connecting = true;
    }
    taskEXIT_CRITICAL(&s_connect.mux);

    /* 当前处于暂停状态时忽略连接事件。 */
    if (suspended)
    {
        return;
    }

    /* 已有连接任务运行时忽略重复连接事件。 */
    if (connecting)
    {
        joyinside_log_warn(TAG, "xiot cloud connect ignored: already started/connecting");
        return;
    }

    /* 创建独立连接任务，避免阻塞事件泵。 */
    const app_task_spec_t spec =
    {
        .name = "iot_conn",
        .fn = connect_task,
        .stack_bytes = APP_TASK_STACK_IOT_CONNECT,
        .priority = APP_TASK_PRIO_IOT_CONNECT,
        .core_id = APP_TASK_CORE_ANY,
        .caps = 0,
    };

    /* 连接任务创建失败时释放认领状态并保留恢复请求。 */
    if (app_task_create(&spec, NULL, NULL) != ESP_OK)
    {
        joyinside_log_err(TAG, "Failed to spawn xiot cloud connect task");
        taskENTER_CRITICAL(&s_connect.mux);
        s_connect.connecting = false;
        s_connect.resume_pending = true;
        taskEXIT_CRITICAL(&s_connect.mux);
    }
}

/**
 * @brief 初始化 IoT 服务并注册事件、物模型、OTA 和定时器处理。
 * @param[in] ctx 服务初始化上下文，转交给云连接事件订阅。
 * @return ESP_OK 表示初始化成功；其他错误码表示事件订阅失败。
 */
static esp_err_t iot_service_init(void *ctx)
{
    /* 订阅云连接事件。 */
    esp_err_t err = app_event_subscribe(APP_EVT_CLOUD_CONNECT, on_cloud_connect, ctx);

    /* 云连接事件订阅失败时终止服务初始化。 */
    if (err != ESP_OK)
    {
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
    /* 启动闹钟状态、Flash 读写与墙钟同步后的调度恢复。 */
    err = iot_alarm_init();
    /* 闹钟模块资源初始化失败时终止IoT服务，避免云端出现假可用服务。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "Failed to initialize alarm: %s", esp_err_to_name(err));
        return err;
    }
    /* 启动定时器任务并从 Flash 读取设置。 */
    iot_timer_init();
    joyinside_log_info(TAG, "Init 'iot_service': xcp_client control link wired");
    return ESP_OK;
}

/**
 * @brief 判断声学测试是否允许进入资源占用阶段。
 * @return true：ESP32、US673 和外部 MCU OTA 全部空闲；false：至少一类 OTA 正在运行。
 */
bool iot_service_allows_audio_test(void)
{
    return !joyinside_ota_is_running() && !iot_us673_ota_is_running() && !iot_xmodem_ota_is_running();
}

/**
 * @brief 暂停或恢复 XIOT 控制云。
 * @param[in] suspended true：等待连接任务退出并停止客户端；false：异步重启客户端。
 * @return ESP_OK：暂停完成或恢复事件投递成功；ESP_ERR_TIMEOUT：连接任务未及时退出；其他错误码：恢复事件投递失败。
 */
esp_err_t iot_service_set_suspended(bool suspended)
{
    taskENTER_CRITICAL(&s_connect.mux);
    /* 标记请求状态是否与当前暂停状态相同。 */
    bool unchanged = s_connect.suspended == suspended;

    s_connect.suspended = suspended;

    /* 子条件：本次请求恢复运行；子条件：连接任务仍在运行。 */
    if (!suspended && s_connect.connecting)
    {
        s_connect.resume_pending = true;
    }

    /* 保存连接任务运行状态的一致快照。 */
    bool connecting = s_connect.connecting;
    /* 保存恢复请求待处理状态的一致快照。 */
    bool pending = s_connect.resume_pending;

    taskEXIT_CRITICAL(&s_connect.mux);

    /* 子条件：暂停状态未改变；子条件：没有待处理恢复请求；子条件：本次非暂停请求，或没有连接任务运行。 */
    if (unchanged && !pending && !(suspended && connecting))
    {
        return ESP_OK;
    }

    /* 请求暂停控制云时等待连接任务退出并停止客户端。 */
    if (suspended)
    {
        /* 连接任务仍在运行时继续等待；i 表示轮询次数，上限为五百次。 */
        for (int i = 0; s_connect.connecting && i < 500; i++)
        {
            vTaskDelay(pdMS_TO_TICKS(10));
        }

        /* 连接任务在五秒内未退出时返回超时。 */
        if (s_connect.connecting)
        {
            return ESP_ERR_TIMEOUT;
        }
        iot_cloud_stop();
        joyinside_log_info(TAG, "XIOT cloud suspended for acoustic test");
    }
    /* 请求恢复且没有连接任务运行时直接投递连接事件。 */
    else if (!connecting)
    {
        /* 保存云连接事件投递结果。 */
        esp_err_t err = post_cloud_connect();

        taskENTER_CRITICAL(&s_connect.mux);
        s_connect.resume_pending = err != ESP_OK;
        taskEXIT_CRITICAL(&s_connect.mux);

        /* 云连接事件投递失败时返回对应错误码。 */
        if (err != ESP_OK)
        {
            return err;
        }
        joyinside_log_info(TAG, "XIOT cloud resumed after acoustic test");
    }
    return ESP_OK;
}

/* IoT 服务生命周期描述符。 */
static const app_service_t s_service =
{
    .name = "iot_service",
    .init = iot_service_init,
    .start = NULL,
    .stop = NULL,
    .deinit = NULL,
    .ctx = NULL,
};

/**
 * @brief 获取 IoT 服务生命周期描述符。
 * @return 指向静态服务描述符的非空指针。
 */
const app_service_t *iot_service(void)
{
    return &s_service;
}
