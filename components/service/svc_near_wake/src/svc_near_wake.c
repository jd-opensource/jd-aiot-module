/*
 * 近场唤醒仲裁服务。
 *
 * 通过兼容 v1.6.0 的近场仲裁约束 APP_EVT_WAKEUP：经 UDP 组播广播拟合后的
 * 唤醒能量，NimBLE 主机已启动时同时使用 BLE；等待检测窗口后，仅胜出设备
 * 重新投递 APP_EVT_NEAR_WAKE_WIN，供 ai_cloud 按旧唤醒事件处理，失败设备
 * 保持静默。功能关闭、WiFi 不可用或 US673 无 RMS 时直接放行，以保持旧版行为。
 */

#include "svc_near_wake.h"

#include <string.h>

#include "app_event.h"
#include "joyinside_log.h"

#include "drv_us673.h"
#include "svc_dev_info.h"
#include "wifi_manager.h"
#include "svc_ble.h"

#include "prox_wakeup_udp.h"
#include "prox_wakeup_ble.h"

/* 日志模块标签。 */
static const char *TAG = "svc_near_wake";

#ifdef CONFIG_NEAR_WAKE_ENABLE_DEFAULT
#define NEAR_WAKE_DEFAULT_ENABLED 1
#else
#define NEAR_WAKE_DEFAULT_ENABLED 0
#endif

/* 语音唤醒业务启用状态。 */
static volatile bool s_voice_enabled = true;
/* 近场唤醒功能启用状态。 */
static volatile bool s_enabled = NEAR_WAKE_DEFAULT_ENABLED;
/* 仲裁窗口是否已开启，用于丢弃并发唤醒。 */
static bool s_det_pending;
/* 保护跨事件、UDP与BLE回调访问的仲裁状态。 */
static portMUX_TYPE s_det_mux = portMUX_INITIALIZER_UNLOCKED;

/* ── 唤醒能量拟合（兼容既有设备） ─────────────────────────────────────────
 * fitted = k * rms + b，将 US673 的归一化原始 RMS（0..1）映射到 v1.6.0
 * 设备群广播的“距离”域，保证跨产品比较有效。参数来自 NVS，沿用既有 KV 键名：
 *   "func_type"：1 表示线性拟合（当前仅支持线性）
 *   "param1"：int32 斜率 k
 *   "param2"：int32 截距 b，放大 100 倍的定点数
 *   "param3"：预留给抛物线拟合，暂不支持
 * 默认值取自 S3_2 校准结果（2026-08，采集数据2 大房间）：
 * 校准工具得到 y = 1.95x − 1881.38（x100000 域，产品映射至 S3 裸板），
 * 再合并既有 S3 至 P5 基线（62000，−523.10）：
 *   fitted = 62000×(1.95×rms − 0.0188138) − 523.1
 *          = 120900×rms − 1689.56
 * 校准服务写入 param1/param2 后，以 NVS 参数为准。
 */
#define RMS_FIT_LINEAR       1
#define RMS_FIT_DEFAULT_K    120900
#define RMS_FIT_DEFAULT_B    (-168956)  /* 放大 100 倍的定点数：-1689.56 */

/* RMS 线性拟合斜率。 */
static int32_t s_fit_k = RMS_FIT_DEFAULT_K;
/* RMS 线性拟合截距，按 100 倍定点数保存。 */
static int32_t s_fit_b = RMS_FIT_DEFAULT_B;

/**
 * @brief 从持久化配置加载 RMS 拟合参数，缺失时使用默认值。
 */
static void load_fit_params(void)
{
    /* 临时接收持久化截距。 */
    int32_t v;

    /* 斜率读取失败时恢复默认斜率。 */
    if (dev_info_get(KV_RMS_PARAM1, (char *)&s_fit_k, sizeof(s_fit_k)) != ESP_OK)
    {
        s_fit_k = RMS_FIT_DEFAULT_K;
    }
    /* 截距读取成功时采用持久化值。 */
    if (dev_info_get(KV_RMS_PARAM2, (char *)&v, sizeof(v)) == ESP_OK)
    {
        s_fit_b = v;
    }
    /* 截距读取失败时恢复默认截距。 */
    else
    {
        s_fit_b = RMS_FIT_DEFAULT_B;
    }
    joyinside_log_info(TAG, "RMS fit params: k=%d b=%d", (int)s_fit_k, (int)s_fit_b);
}

/**
 * @brief 校验并持久化线性 RMS 拟合参数。
 * @param type 拟合类型，当前仅支持线性拟合。
 * @param param1 线性拟合斜率。
 * @param param2 放大 100 倍保存的线性拟合截距。
 * @param param3 预留拟合参数。
 * @return ESP_OK 表示保存成功；ESP_ERR_NOT_SUPPORTED 表示类型不支持；ESP_FAIL 表示保存失败。
 */
esp_err_t svc_near_wake_set_rms_params(uint8_t type, int32_t param1,
                                       int32_t param2, int32_t param3)
{
    /* 拟合类型不是当前支持的线性类型时拒绝设置。 */
    if (type != RMS_FIT_LINEAR)
    {
        return ESP_ERR_NOT_SUPPORTED;
    }
    /* 任一拟合配置项写入失败时返回失败。 */
    if (dev_info_set(KV_RMS_FUNC_TYPE, &type, sizeof(type)) != ESP_OK ||
        dev_info_set(KV_RMS_PARAM1, &param1, sizeof(param1)) != ESP_OK ||
        dev_info_set(KV_RMS_PARAM2, &param2, sizeof(param2)) != ESP_OK ||
        dev_info_set(KV_RMS_PARAM3, &param3, sizeof(param3)) != ESP_OK)
    {
        /* 各子条件依次校验拟合类型、斜率、截距和预留参数是否写入成功。 */
        return ESP_FAIL;
    }

    s_fit_k = param1;
    s_fit_b = param2;
    joyinside_log_info(TAG, "RMS params updated: type=%u p1=%d p2=%d p3=%d",
                       type, (int)param1, (int)param2, (int)param3);
    return ESP_OK;
}

/**
 * @brief 将原始 RMS 映射到跨设备比较域。
 * @param rms US673 提供的原始 RMS。
 * @return 拟合后的 RMS。
 */
static float fit_rms(float rms)
{
    return (float)s_fit_k * rms + (float)s_fit_b / 100.0f;
}

/**
 * @brief 投递近场唤醒胜出事件，失败时释放唤醒状态。
 */
static void post_near_wake_win(void)
{
    /* 胜出事件投递失败时确认本次唤醒，避免状态悬挂。 */
    if (app_event_post(APP_EVT_NEAR_WAKE_WIN) != ESP_OK)
    {
        drv_us673_wake_acknowledge();
        joyinside_log_warn(TAG, "Near-wake event dropped");
    }
}

/**
 * @brief 尝试占用唯一近场仲裁窗口。
 * @return true表示本次唤醒取得窗口；false表示已有仲裁进行中。
 */
static bool det_try_begin(void)
{
    taskENTER_CRITICAL(&s_det_mux);
    bool accepted = !s_det_pending; /* 当前是否可建立新的仲裁窗口。 */
    /* 尚无仲裁时原子标记本轮已开始。 */
    if (accepted)
    {
        s_det_pending = true;
    }
    taskEXIT_CRITICAL(&s_det_mux);
    return accepted;
}

/**
 * @brief 原子结束当前近场仲裁窗口。
 * @return true表示确有待处理窗口；false表示结果已过期。
 */
static bool det_finish(void)
{
    taskENTER_CRITICAL(&s_det_mux);
    bool pending = s_det_pending; /* 结束前是否存在有效仲裁。 */
    s_det_pending = false;
    taskEXIT_CRITICAL(&s_det_mux);
    return pending;
}

/* ── 仲裁结果（定时器上下文，不可阻塞） ────────────────────────────────── */
/**
 * @brief 接收首个通道的仲裁结果并决定是否响应唤醒。
 * @param need_wakeup true 表示本机胜出，false 表示本机保持静默。
 */
static void on_det_result(bool need_wakeup)
{
    /* 本轮仲裁已由另一通道或运行时开关结束时忽略重复结果。 */
    if (!det_finish())
    {
        return;
    }
    (void)prox_wakeup_ble_stop();

    /* 本机胜出时投递近场唤醒事件。 */
    if (need_wakeup)
    {
        joyinside_log_info(TAG, "Arbitration won: this device is the nearest, respond");
        post_near_wake_win();
    }
    /* 本机未胜出时确认唤醒并保持静默。 */
    else
    {
        drv_us673_wake_acknowledge();
        joyinside_log_info(TAG, "Arbitration lost: another device is nearer, stay silent");
    }
}

/* ── 唤醒门控（事件泵任务） ─────────────────────────────────────────────── */
/**
 * @brief 根据开关、网络和 RMS 条件决定直通或启动近场仲裁。
 * @param evt 唤醒事件，本函数无需读取事件内容。
 * @param ctx 订阅回调上下文，本函数未使用。
 */
static void on_wakeup(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;

    /* 语音唤醒业务关闭时确认本次硬件唤醒并保持静默。 */
    if (!s_voice_enabled)
    {
        drv_us673_wake_acknowledge();
        joyinside_log_info(TAG, "Voice wake disabled; ignore wake event");
        return;
    }

    /* 近场仲裁关闭时保持直接响应行为。 */
    if (!s_enabled)
    {
        post_near_wake_win();
        return;
    }
    /* WiFi 未连接时无法使用 UDP 通道，直接响应唤醒。 */
    if (!wifi_manager_is_connected())
    {
        joyinside_log_info(TAG, "WiFi down: skip arbitration, respond directly");
        post_near_wake_win();
        return;
    }

    /* 保存 US673 最近一次唤醒的原始 RMS。 */
    float rms = 0.0f;
    /* US673 未提供 RMS，或 RMS 非正值时无法参与仲裁。 */
    if (!drv_us673_get_last_wake_rms(&rms) || rms <= 0.0f)
    {
        /* 子条件分别检查 RMS 是否可读取以及读取值是否有效。 */
        joyinside_log_warn(TAG, "No US673 wake RMS; skip arbitration, respond directly");
        post_near_wake_win();
        return;
    }

    /* 保存映射到跨设备比较域的 RMS。 */
    float fitted = fit_rms(rms);
    joyinside_log_info(TAG, "Wake: us673 rms=%.4f fitted=%.1f", (double)rms, (double)fitted);

    prox_wakeup_udp_set_local_rms(PROX_DEV_TYPE_S3_2, true, fitted);
    /* 已有仲裁进行时丢弃并发唤醒。 */
    if (!det_try_begin())
    {
        joyinside_log_info(TAG, "Arbitration already in progress; drop concurrent wake");
        return;
    }
    /* UDP多播检测窗口启动失败时释放仲裁并直接响应。 */
    if (prox_wakeup_udp_start_det_window(on_det_result) < 0)
    {
        (void)det_finish();
        joyinside_log_warn(TAG, "UDP arbitration start failed; respond directly");
        post_near_wake_win();
        return;
    }

    /* BLE 未被配网占用且 BLE 检测启动成功时并行参与仲裁。 */
    if (!svc_ble_is_provisioning() && prox_wakeup_ble_start() == 0)
    {
        /* 子条件分别要求当前不在 BLE 配网中，并且 BLE 检测成功启动。 */
        prox_wakeup_ble_set_local_volume(PROX_VOL_UNIT_TYPE_100, PROX_DEV_TYPE_S3_2, true, fitted);
        (void)prox_wakeup_ble_start_det_window(on_det_result);
    }
}

/* ── 功能开关 ────────────────────────────────────────────────────────────── */
/**
 * @brief 设置并持久化语音唤醒业务开关。
 * @param[in] enabled true表示处理硬件唤醒，false表示确认后保持静默。
 * @return ESP_OK表示成功；其他值表示持久化失败。
 */
esp_err_t svc_near_wake_set_voice_enabled(bool enabled)
{
#ifndef CONFIG_NEAR_WAKE_ENABLE_DEFAULT
    /* 编译时未启用近场唤醒服务：保持关闭，开启请求明确返回不支持。 */
    return enabled ? ESP_ERR_NOT_SUPPORTED : ESP_OK;
#else
    esp_err_t err = dev_info_set(KV_VOICE_WAKEUP, &enabled, sizeof(enabled)); /* 语音唤醒开关持久化结果。 */
    /* 持久化成功后更新运行态，并在关闭时原子取消当前仲裁。 */
    if (err == ESP_OK)
    {
        taskENTER_CRITICAL(&s_det_mux);
        s_voice_enabled = enabled;
        bool cancelled = !enabled && s_det_pending; /* 关闭语音唤醒是否取消了在途仲裁。 */
        /* 关闭语音唤醒时使所有迟到仲裁结果失效。 */
        if (!enabled)
        {
            s_det_pending = false;
        }
        taskEXIT_CRITICAL(&s_det_mux);
        /* 在途唤醒被取消时停止BLE检测并确认US673保持静默。 */
        if (cancelled)
        {
            (void)prox_wakeup_ble_stop();
            drv_us673_wake_acknowledge();
        }
    }
    return err;
#endif
}

/**
 * @brief 查询语音唤醒业务开关。
 * @return true表示启用，false表示关闭。
 */
bool svc_near_wake_is_voice_enabled(void)
{
#ifndef CONFIG_NEAR_WAKE_ENABLE_DEFAULT
    return false;
#else
    return s_voice_enabled;
#endif
}

/**
 * @brief 设置并持久化近场唤醒仲裁开关。
 * @param[in] enabled true表示启用近场仲裁，false表示直接响应唤醒。
 * @return ESP_OK表示成功；其他值表示持久化失败。
 */
esp_err_t svc_near_wake_set_nearby_enabled(bool enabled)
{
#ifndef CONFIG_NEAR_WAKE_ENABLE_DEFAULT
    /* 编译时未启用近场唤醒服务：保持关闭，开启请求明确返回不支持。 */
    return enabled ? ESP_ERR_NOT_SUPPORTED : ESP_OK;
#else
    esp_err_t err = dev_info_set(KV_NEARBY_WAKEUP, &enabled, sizeof(enabled)); /* 近场仲裁开关持久化结果。 */
    /* 持久化成功后更新运行态，并在关闭时原子取消当前仲裁。 */
    if (err == ESP_OK)
    {
        taskENTER_CRITICAL(&s_det_mux);
        s_enabled = enabled;
        bool cancelled = !enabled && s_det_pending; /* 关闭近场仲裁是否取消了在途检测。 */
        /* 关闭近场仲裁时使所有迟到检测结果失效。 */
        if (!enabled)
        {
            s_det_pending = false;
        }
        taskEXIT_CRITICAL(&s_det_mux);
        /* 在途检测被取消时停止BLE并按关闭语义直接放行本次唤醒。 */
        if (cancelled)
        {
            (void)prox_wakeup_ble_stop();
            post_near_wake_win();
        }
    }
    return err;
#endif
}

/**
 * @brief 查询近场唤醒仲裁开关。
 * @return true表示启用，false表示关闭。
 */
bool svc_near_wake_is_nearby_enabled(void)
{
#ifndef CONFIG_NEAR_WAKE_ENABLE_DEFAULT
    return false;
#else
    return s_enabled;
#endif
}

/**
 * @brief 加载持久化开关和拟合参数并初始化UDP、BLE仲裁通道。
 * @param ctx 服务初始化上下文，本函数未使用。
 * @return ESP_OK 表示初始化成功，ESP_FAIL 表示 UDP 通道初始化失败。
 */
static esp_err_t svc_near_wake_init(void *ctx)
{
    (void)ctx;

    load_fit_params();
    bool voice_enabled = s_voice_enabled; /* 接收持久化语音唤醒开关的临时值。 */
    bool nearby_enabled = s_enabled; /* 接收持久化近场仲裁开关的临时值。 */
    (void)dev_info_get(KV_VOICE_WAKEUP, (char *)&voice_enabled, sizeof(voice_enabled));
    (void)dev_info_get(KV_NEARBY_WAKEUP, (char *)&nearby_enabled, sizeof(nearby_enabled));
    s_voice_enabled = voice_enabled;
    s_enabled = nearby_enabled;

    /* UDP仲裁通道初始化失败时终止服务初始化。 */
    if (prox_wakeup_udp_init() != 0)
    {
        joyinside_log_err(TAG, "UDP arbitration init failed");
        return ESP_FAIL;
    }
    (void)prox_wakeup_ble_init();

    app_event_subscribe(APP_EVT_WAKEUP, on_wakeup, NULL);

    joyinside_log_info(TAG, "Init 'svc_near_wake': %s", s_enabled ? "enabled" : "disabled");
    return ESP_OK;
}

/**
 * @brief 停止 BLE 仲裁并释放 UDP 通道。
 * @param ctx 服务反初始化上下文，本函数未使用。
 * @return 固定返回 ESP_OK。
 */
static esp_err_t svc_near_wake_deinit(void *ctx)
{
    (void)ctx;
    (void)prox_wakeup_ble_stop();
    (void)prox_wakeup_udp_deinit();
    return ESP_OK;
}

/* 近场唤醒服务生命周期描述符。 */
static const app_service_t s_service =
{
    .name = "svc_near_wake",
    .init = svc_near_wake_init,
    .start = NULL,
    .stop = NULL,
    .deinit = svc_near_wake_deinit,
    .ctx = NULL,
};

/**
 * @brief 获取用于注册的近场唤醒服务生命周期描述符。
 * @return 近场唤醒服务描述符指针。
 */
const app_service_t *svc_near_wake_service(void)
{
    return &s_service;
}
