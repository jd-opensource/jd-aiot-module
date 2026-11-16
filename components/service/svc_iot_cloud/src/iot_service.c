#include "iot_service.h"

#include <stdbool.h>

#include "joyinside_log.h"
#include "esp_timer.h"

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

/* ======================= iot_service 框架卡 ========================
 * 职责：注册 IoT 事件与子模块，并把 XIOT 控制云的连接准备挪到独立任务里做。
 *
 *   来源（入口 4）                关键链路（本文件）                     去向（出口 3 类）
 * ① 事件总线 ──► on_cloud_connect ─[能认领]─► cloud_spawn_connect_task
 *                                └─► app_task_create ─► connect_task ─► iot_cloud_start
 * ② 声学测试 ──► iot_service_set_suspended ─► cloud_apply_suspend ─┬─[要暂停]─► cloud_stop_and_wait
 *                                                                 └─[要恢复]─► cloud_repost_connect
 * ③ 服务框架 ──► iot_service() ─► iot_service_init ─┬─► 订阅云连接事件
 *                                                   ├─► 建重试定时器
 *                                                   └─► 子模块 init ─► 物模型 / OTA / 闹钟 / 定时器
 * ④ 建连失败 ──► connect_prepare_client ─[证书/地址没准备好]─► cloud_retry_schedule ─► esp_timer
 *                                          到期 ─► cloud_retry_timer_cb ─► cloud_spawn_connect_task
 *
 * [能认领] 云没被暂停，且当前没有连接任务在跑
 * 时序：APP_EVT_CLOUD_CONNECT ─► 认领 running 标记 ─► 建 iot_conn 任务 ─► 准备证书 ─► 启客户端
 *       ─[证书/地址没准备好]─► 按 2..60 s 退避自己再试，不再等别的链路补发连接事件
 *       ─[连接回调清标记]─► 清 running ─[有恢复请求]─► 补投 APP_EVT_CLOUD_CONNECT
 * 文件职责：云端消息分派与云回调在 iot_msg.c | 证书准备在 iot_provision.c
 * =================================================================== */

/* XIOT 连接控制状态：谁在建连接任务、是否被声学测试暂停、要不要补投连接事件。 */
typedef struct
{
    volatile bool connecting;     /* 证书准备或客户端启动任务是否还没结束。 */
    volatile bool suspended;      /* 声学测试是否禁止控制云运行。 */
    volatile bool resume_pending; /* 连接任务结束后是否要补投连接事件。 */
    portMUX_TYPE  mux;            /* 连接控制状态的临界区锁。 */
} cloud_conn_state_t;

/* 请求暂停或恢复控制云时要执行的动作。 */
typedef enum
{
    CLOUD_SUSPEND_NONE,           /* 状态没变也没有待补投请求，什么都不用做。 */
    CLOUD_SUSPEND_STOP,           /* 需要等连接任务退出后停掉客户端。 */
    CLOUD_SUSPEND_REPOST,         /* 需要直接补投云连接事件。 */
} cloud_suspend_action_t;

/* 连接控制状态的唯一实例。 */
static cloud_conn_state_t s_connect =
{
    .mux = portMUX_INITIALIZER_UNLOCKED,
};

/* 建连失败后的重试定时器；建不起来时退回“只等外部连接事件”。 */
static esp_timer_handle_t s_retry_timer;
/* 下一次建连重试前要等的毫秒数；cloud_retry_init 装基准值，建连成功后复位。 */
static uint32_t s_retry_ms = 0;

/* 由声学测试服务注册的活动态查询函数，避免 IoT 组件依赖其实现文件。 */
static bool (*s_audio_test_active)(void);

/* IoT 服务日志标签。 */
static const char *TAG = "iot_service";

/* 云连接事件投递重试：最多 3 次、每次间隔 10 毫秒，合计最多等 30 毫秒。 */
#define CLOUD_CONNECT_POST_TRIES  3
#define CLOUD_CONNECT_POST_GAP_MS 10
/* 暂停云时等连接任务退出：每次轮询 10 毫秒、最多 500 次，合计最多等 5 秒。 */
#define CLOUD_SUSPEND_POLL_MS     10
#define CLOUD_SUSPEND_POLL_TRIES  500
/* 证书/地址准备失败后的重试节奏：先 2 秒，连续失败逐次加倍，最多 60 秒；
 * 与 ai_reconnect 的退避一致，网络恢复后两路云不会一个先一个等太久。 */
#define CLOUD_RETRY_BASE_MS       (2 * 1000)
#define CLOUD_RETRY_MAX_MS        (60 * 1000)

/* 连接任务和 init 在文件末尾定义，先声明给服务描述符引用。 */
static void connect_task(void *arg);
static esp_err_t iot_service_init(void *ctx);
/* 重试定时器到期后复用建连入口，先声明给定时器回调引用。 */
static void cloud_spawn_connect_task(void);
static void cloud_retry_timer_cb(void *arg);

/* 连接任务描述：证书准备和客户端启动都不在事件泵任务里做。 */
static const app_task_spec_t k_connect_task_spec =
{
    .name = "iot_conn",
    .fn = connect_task,
    .stack_bytes = APP_TASK_STACK_IOT_CONNECT,
    .priority = APP_TASK_PRIO_IOT_CONNECT,
    .core_id = APP_TASK_CORE_ANY,
    .caps = 0,
};

/* IoT 服务描述符：只有 init，没有 start/stop/deinit。 */
static const app_service_t s_service =
{
    .name = "iot_service",
    .init = iot_service_init,
    .start = NULL,
    .stop = NULL,
    .deinit = NULL,
    .ctx = NULL,
};

/* ---------------------------- 工具小动作 ---------------------------- */

/**
 * @brief 向共享事件队列投递云连接事件，并在队列繁忙时有限重试。
 * @return ESP_OK：事件投递成功；其他错误码：重试后仍投递失败。
 */
static esp_err_t post_cloud_connect(void)
{
    /* err 是最近一次事件投递结果。 */
    esp_err_t err = ESP_FAIL;

    /* i 是当前重试序号，最多投 3 次。 */
    for (int i = 0; i < CLOUD_CONNECT_POST_TRIES; i++)
    {
        err = app_event_post(APP_EVT_CLOUD_CONNECT);

        /* 投进去了就不用再试。 */
        if (err == ESP_OK)
        {
            return ESP_OK;
        }
        vTaskDelay(pdMS_TO_TICKS(CLOUD_CONNECT_POST_GAP_MS));
    }
    return err;
}

/* ---------------------------- 状态操作 ---------------------------- */

/* 在锁内复核暂停状态并认领建连接任务的权利；被拒不在这里打日志。 */
static bool cloud_connect_claim(void)
{
    /* claimed 表示本次是否认领到建连接任务的权利。 */
    bool claimed = false;
    /* suspended、connecting 是锁内取到的暂停状态和连接任务运行状态。 */
    bool suspended = false;
    bool connecting = false;

    /* 暂停复核和认领必须在同一个临界区里做完，避免检查完又被打断。 */
    taskENTER_CRITICAL(&s_connect.mux);
    suspended = s_connect.suspended;
    connecting = s_connect.connecting;
    if (!suspended && !connecting)
    {
        s_connect.connecting = true;
        claimed = true;
    }
    taskEXIT_CRITICAL(&s_connect.mux);

    /* 已有任务在连属于重复请求，打一条告警便于排查；暂停中静默抑制，与原实现一致。 */
    if (connecting && !suspended)
    {
        joyinside_log_warn(TAG, "xiot cloud connect ignored: already started/connecting");
    }
    return claimed;
}

/* 认领后建任务失败：清掉运行标记，并留下恢复请求等下次补投。 */
static void cloud_connect_release(void)
{
    taskENTER_CRITICAL(&s_connect.mux);
    s_connect.connecting = false;
    s_connect.resume_pending = true;
    taskEXIT_CRITICAL(&s_connect.mux);
}

/* 在锁内改暂停状态，并一次算出这次请求要执行的动作。 */
static cloud_suspend_action_t cloud_apply_suspend(bool suspended)
{
    /* action 是本次请求要执行的动作，默认什么都不用做。 */
    cloud_suspend_action_t action = CLOUD_SUSPEND_NONE;
    /* unchanged 表示本次请求和当前暂停状态相同。 */
    bool unchanged = false;

    taskENTER_CRITICAL(&s_connect.mux);
    unchanged = (s_connect.suspended == suspended);
    s_connect.suspended = suspended;

    /* 请求恢复但连接任务还在跑时，记下恢复请求等任务结束时补投。 */
    if (!suspended && s_connect.connecting)
    {
        s_connect.resume_pending = true;
    }

    /* 状态没变、没有待补投请求、也不用等连接任务退出时，什么都不用做。 */
    if (unchanged && !s_connect.resume_pending && !(suspended && s_connect.connecting))
    {
        action = CLOUD_SUSPEND_NONE;
    }
    /* 请求暂停：等连接任务退出后停客户端。 */
    else if (suspended)
    {
        action = CLOUD_SUSPEND_STOP;
    }
    /* 请求恢复且没有连接任务在跑：直接补投连接事件。 */
    else if (!s_connect.connecting)
    {
        action = CLOUD_SUSPEND_REPOST;
    }
    taskEXIT_CRITICAL(&s_connect.mux);
    return action;
}

/* 等连接任务退出再停掉云客户端；连接任务最多等 5 秒。 */
static esp_err_t cloud_stop_and_wait(void)
{
    /* i 是轮询序号，10 毫秒一轮、最多 500 轮。 */
    for (int i = 0; s_connect.connecting && i < CLOUD_SUSPEND_POLL_TRIES; i++)
    {
        vTaskDelay(pdMS_TO_TICKS(CLOUD_SUSPEND_POLL_MS));
    }

    /* 前置条件：连接任务还没退出，交给调用方按超时处理。 */
    if (s_connect.connecting)
    {
        return ESP_ERR_TIMEOUT;
    }
    iot_cloud_stop();
    joyinside_log_info(TAG, "XIOT cloud suspended for acoustic test");
    return ESP_OK;
}

/* 直接补投云连接事件；投不进去就把恢复请求记回去，等下次连接再补。 */
static esp_err_t cloud_repost_connect(void)
{
    /* err 是云连接事件的投递结果。 */
    esp_err_t err = post_cloud_connect();

    taskENTER_CRITICAL(&s_connect.mux);
    s_connect.resume_pending = (err != ESP_OK);
    taskEXIT_CRITICAL(&s_connect.mux);

    if (err != ESP_OK)
    {
        return err;
    }
    joyinside_log_info(TAG, "XIOT cloud resumed after acoustic test");
    return ESP_OK;
}

/* 停掉待执行的建连重试，并把退避值复位到基准。 */
static void cloud_retry_cancel(void)
{
    /* 定时器没建起来时没有待停的重试。 */
    if (s_retry_timer != NULL)
    {
        esp_timer_stop(s_retry_timer);
    }
    s_retry_ms = CLOUD_RETRY_BASE_MS;
}

/* 按当前退避值排一次建连重试，并把下一次等待加倍到上限。 */
static void cloud_retry_schedule(void)
{
    /* 前置条件：重试定时器没建起来，只能等外部连接事件再来一次。 */
    if (s_retry_timer == NULL)
    {
        joyinside_log_warn(TAG, "no retry timer; wait for next connect event");
        return;
    }

    esp_timer_stop(s_retry_timer);
    /* err 是本次单次定时器的启动结果。 */
    esp_err_t err = esp_timer_start_once(s_retry_timer, (uint64_t)s_retry_ms * 1000);

    /* 前置条件：定时器启动失败，等外部连接事件再来一次。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "arm retry failed: %s", esp_err_to_name(err));
        return;
    }

    joyinside_log_warn(TAG, "control cloud not ready; retry in %u ms", (unsigned)s_retry_ms);
    /* 连续失败时加倍；已经到上限就保持在 60 秒。 */
    s_retry_ms = (s_retry_ms > CLOUD_RETRY_MAX_MS / 2) ? CLOUD_RETRY_MAX_MS : s_retry_ms * 2;
}

/* 重试到期：客户端还没起来才重新拉建连任务。 */
static void cloud_retry_timer_cb(void *arg)
{
    (void)arg;

    /* 前置条件：客户端已经在线，这次重试不用做。 */
    if (iot_cloud_is_started())
    {
        return;
    }
    cloud_spawn_connect_task();
}

/* 创建建连重试定时器；创建失败时退回“只等外部连接事件”的旧行为，不影响服务启动。 */
static void cloud_retry_init(void)
{
    const esp_timer_create_args_t args =
    {
        .callback = cloud_retry_timer_cb,
        .arg = NULL,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "iot_retry",
    };

    /* 定时器没建起来时置空，cloud_retry_schedule 会按降级路径处理。 */
    if (esp_timer_create(&args, &s_retry_timer) != ESP_OK)
    {
        s_retry_timer = NULL;
        joyinside_log_warn(TAG, "create retry timer failed; rely on connect events");
        return;
    }
    s_retry_ms = CLOUD_RETRY_BASE_MS;
}

/* ---------------------------- 业务步骤 ---------------------------- */

/* 认领建连权并拉起建连任务；被暂停或已有任务在跑时什么都不做。 */
static void cloud_spawn_connect_task(void)
{
    /* 前置条件：没认领到建连权（被暂停或已有任务在跑），本次不重复建链。 */
    if (!cloud_connect_claim())
    {
        return;
    }

    /* 建不起来就把认领状态还回去，等下一次连接事件。 */
    if (app_task_create(&k_connect_task_spec, NULL, NULL) != ESP_OK)
    {
        joyinside_log_err(TAG, "Failed to spawn xiot cloud connect task");
        cloud_connect_release();
    }
}

/* 准备证书并启动云客户端；证书/地址没准备好时排一次自己的退避重试。 */
static void connect_prepare_client(void)
{
    /* 前置条件：声学测试已经禁止控制云运行，恢复流程会自己重新连接。 */
    if (s_connect.suspended)
    {
        return;
    }
    /* 前置条件：证书准备不出来，本次不启动控制云。 */
    esp_err_t prov = iot_provision_ensure_cert();
    if (prov != ESP_OK)
    {
        joyinside_log_warn(TAG, "xiot cert not available; control cloud connect skipped");
        /* 配网材料缺失（没配置地址、没证书令牌）重试也没用，只有请求失败才值得退避重试。 */
        if (prov != ESP_ERR_NOT_FOUND)
        {
            cloud_retry_schedule();
        }
        return;
    }
    /* 前置条件：准备证书期间被切成了暂停。 */
    if (s_connect.suspended)
    {
        return;
    }

    /* 启动失败只记告警并自己重试，之后的链路状态由连接回调转成云事件。 */
    if (iot_cloud_start() != ESP_OK)
    {
        joyinside_log_warn(TAG, "xiot control cloud start failed");
        cloud_retry_schedule();
        return;
    }
    /* 客户端已经启起来，取消上一轮失败留下的重试。 */
    cloud_retry_cancel();
}

/* 连接任务收尾：清运行标记，必要时补投连接事件，最后删掉本任务。 */
static void connect_finish(void)
{
    /* reconnect 表示收尾时发现需要立刻补投一次连接事件。 */
    bool reconnect = false;

    taskENTER_CRITICAL(&s_connect.mux);
    s_connect.connecting = false;

    /* 有人等连接任务退出、且当前没有暂停时，这次退出要补投连接事件。 */
    if (s_connect.resume_pending && !s_connect.suspended)
    {
        s_connect.resume_pending = false;
        reconnect = true;
    }
    taskEXIT_CRITICAL(&s_connect.mux);

    /* 补投失败时把恢复请求记回去，等下次连接再补。 */
    if (reconnect && post_cloud_connect() != ESP_OK)
    {
        taskENTER_CRITICAL(&s_connect.mux);
        s_connect.resume_pending = true;
        taskEXIT_CRITICAL(&s_connect.mux);
    }
    vTaskDelete(NULL);
}

/* ---------------------------- 事件处理 ---------------------------- */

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

    /* 前置条件：云客户端已经启动或正在连，重复事件直接忽略。 */
    if (iot_cloud_is_started())
    {
        joyinside_log_warn(TAG, "xiot cloud connect ignored: already started/connecting");
        return;
    }
    cloud_spawn_connect_task();
}

/* ---------------------------- 对外 API ---------------------------- */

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
 * @return ESP_OK：暂停完成或恢复事件投递成功；ESP_ERR_TIMEOUT：连接任务未及时退出；
 *         其他错误码：恢复事件投递失败。
 */
esp_err_t iot_service_set_suspended(bool suspended)
{
    /* action 是本次请求要执行的动作，在锁内一次算完。 */
    cloud_suspend_action_t action = cloud_apply_suspend(suspended);

    /* 按动作停云、补投连接事件，或者什么都不用做。 */
    switch (action)
    {
    case CLOUD_SUSPEND_STOP:
        return cloud_stop_and_wait();
    case CLOUD_SUSPEND_REPOST:
        return cloud_repost_connect();
    default:
        return ESP_OK;
    }
}

/* ---------------------------- 后台任务 ---------------------------- */

/**
 * @brief 在事件泵任务之外准备证书并启动 XIOT 云客户端。
 * @param[in] arg 任务入口参数，当前未使用。
 * @return 无返回值；任务完成后自行删除。
 */
static void connect_task(void *arg)
{
    (void)arg;

    /* 第 1 步：准备证书并启动客户端；第 2 步：收尾并补投连接事件。 */
    connect_prepare_client();
    connect_finish();
}

/* ---------------------------- 入口链 ---------------------------- */

/**
 * @brief 初始化 IoT 服务并注册事件、物模型、OTA 和定时器处理。
 * @param[in] ctx 服务初始化上下文，转交给云连接事件订阅。
 * @return ESP_OK 表示初始化成功；其他错误码表示事件订阅失败。
 */
static esp_err_t iot_service_init(void *ctx)
{
    /* err 是订阅或子模块初始化的结果。 */
    esp_err_t err = app_event_subscribe(APP_EVT_CLOUD_CONNECT, on_cloud_connect, ctx);

    /* 云连接事件订阅失败时不再初始化其余子模块。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "Failed to subscribe APP_EVT_CLOUD_CONNECT: %s", esp_err_to_name(err));
        return err;
    }

    /* 第 1 步：创建建连失败后的重试定时器。 */
    cloud_retry_init();

    /* 第 2 步：注册物模型上行处理、US673 OTA 处理与回调。 */
    iot_spec_init();
    iot_us673_ota_init();
    joyinside_ota_register_us673_ota(iot_us673_ota_start);

    /* 第 3 步：注册外部主机 XMODEM OTA 桥接。 */
    iot_xmodem_ota_init();

    /* 第 4 步：初始化闹钟；失败就整体失败，避免云端出现假可用服务。 */
    err = iot_alarm_init();

    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "Failed to initialize alarm: %s", esp_err_to_name(err));
        return err;
    }

    /* 第 5 步：启定时器任务并从 Flash 读取设置。 */
    iot_timer_init();
    joyinside_log_info(TAG, "Init 'iot_service': xcp_client control link wired");
    return ESP_OK;
}

/**
 * @brief 获取 IoT 服务描述符。
 * @return 指向静态服务描述符的非空指针。
 */
const app_service_t *iot_service(void)
{
    return &s_service;
}
