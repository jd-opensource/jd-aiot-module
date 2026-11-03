/* ========================= svc_near_wake 框架卡 =========================
 * 职责：近场唤醒仲裁——多台设备同时被唤醒时只让最近的一台响应。
 *
 *   来源（入口 4）              关键链路（本模块）                       去向（出口 4）
 * ① APP_EVT_WAKEUP ─► on_wakeup ─[无需仲裁]─► post_near_wake_win ───► 事件总线
 *                    └─[需仲裁]─► near_wake_arbitrate ───────────────► 检测通道（UDP/BLE）
 * ② 两路仲裁结果 ─► on_det_result ─┬─[胜出]─► post_near_wake_win ───► 事件总线
 *                                  └─[未胜出]─► drv_us673_wake_acknowledge
 * ③ 云端属性写入 ─► svc_near_wake_set_voice_enabled / set_nearby_enabled ► 写 Flash
 * ④ 服务 init ─► 读 Flash 开关与拟合参数 ─► 起检测通道
 *
 * [无需仲裁] 语音唤醒关闭、近场仲裁关闭、WiFi 未连，或 US673 没有 RMS
 * 时序：唤醒 → 取 RMS 拟合 → 开窗口 → 两路广播 → 首个结果胜出 → 投递唤醒事件
 * 文件职责：svc_near_wake.c 仲裁决策 | prox_wakeup_udp.c / prox_wakeup_ble.c 两路通道
 * ====================================================================== */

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

/* 语音唤醒业务启用状态。 */
static volatile bool s_voice_enabled = true;
/* 近场唤醒功能启用状态，默认关闭，仅显式打开后参与仲裁。 */
static volatile bool s_enabled = false;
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
#define RMS_FIT_LINEAR    1
#define RMS_FIT_DEFAULT_K 120900
#define RMS_FIT_DEFAULT_B (-168956) /* 放大 100 倍的定点数：-1689.56 */

/* RMS 线性拟合斜率。 */
static int32_t s_fit_k = RMS_FIT_DEFAULT_K;
/* RMS 线性拟合截距，按 100 倍定点数保存。 */
static int32_t s_fit_b = RMS_FIT_DEFAULT_B;

/* 服务描述符引用的 init 与 deinit。 */
static esp_err_t svc_near_wake_init(void *ctx);
static esp_err_t svc_near_wake_deinit(void *ctx);

/* 近场唤醒服务的回调与上下文。 */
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
 * @brief 从 Flash 读取 RMS 拟合参数，缺失时使用默认值。
 */
static void load_fit_params(void)
{
    /* 临时接收从 Flash 读取的截距。 */
    int32_t v;

    /* 斜率读取失败时恢复默认斜率。 */
    if (dev_info_get(KV_RMS_PARAM1, (char *)&s_fit_k, sizeof(s_fit_k)) != ESP_OK)
    {
        s_fit_k = RMS_FIT_DEFAULT_K;
    }
    /* 截距读取成功时采用从 Flash 读取的值。 */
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
 * @brief 校验线性 RMS 拟合参数并写入 Flash。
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
 * @brief 尝试占用唯一的近场仲裁窗口。
 * @return true 表示这次唤醒拿到了窗口；false 表示已有仲裁在进行。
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
 * @return true 表示确实还有一个仲裁窗口；false 表示结果已过期。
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

/* ── 唤醒事件处理（事件泵任务） ─────────────────────────────────────────── */
/* 判断这次唤醒是不是不参与仲裁、直接响应；跳过时顺手记一条原因。 */
static bool near_wake_skip_arbitration(void)
{
    /* 近场仲裁没开时，保持直接响应。 */
    if (!s_enabled)
    {
        return true;
    }
    /* WiFi 没连上时用不了 UDP 通道，也直接响应。 */
    if (!wifi_manager_is_connected())
    {
        joyinside_log_info(TAG, "WiFi down: skip arbitration, respond directly");
        return true;
    }
    return false;
}

/* 读 US673 最近一次唤醒的原始 RMS，并映射到跨设备比较域。 */
static bool near_wake_fit_current_rms(float *out_fitted)
{
    float rms = 0.0f; /* US673 最近一次唤醒的原始 RMS */

    /* 前置条件：读不到 RMS，或 RMS 不是正值时，参与不了仲裁。 */
    if (!drv_us673_get_last_wake_rms(&rms) || rms <= 0.0f)
    {
        joyinside_log_warn(TAG, "No US673 wake RMS; skip arbitration, respond directly");
        return false;
    }

    *out_fitted = fit_rms(rms);
    joyinside_log_info(TAG, "Wake: us673 rms=%.4f fitted=%.1f", (double)rms, (double)*out_fitted);
    return true;
}

/* BLE 没被配网占用时，并行起一路 BLE 仲裁。 */
static void near_wake_start_ble_channel(float fitted)
{
    /* 前置条件：BLE 正在配网，或 BLE 检测没起来时，只用 UDP 这一路。 */
    if (svc_ble_is_provisioning() || prox_wakeup_ble_start() != 0)
    {
        return;
    }
    prox_wakeup_ble_set_local_volume(PROX_VOL_UNIT_TYPE_100, PROX_DEV_TYPE_S3_2, true, fitted);
    (void)prox_wakeup_ble_start_det_window(on_det_result);
}

/* 起本次仲裁：先占仲裁窗口起 UDP 多播检测，再按需并行起 BLE。 */
static void near_wake_arbitrate(float fitted)
{
    prox_wakeup_udp_set_local_rms(PROX_DEV_TYPE_S3_2, true, fitted);

    /* 前置条件：已有仲裁在跑时，丢掉这次并发唤醒，不做任何响应。 */
    if (!det_try_begin())
    {
        joyinside_log_info(TAG, "Arbitration already in progress; drop concurrent wake");
        return;
    }
    /* 前置条件：UDP 检测窗口起不来时，放开窗口并直接响应本次唤醒。 */
    if (prox_wakeup_udp_start_det_window(on_det_result) < 0)
    {
        (void)det_finish();
        joyinside_log_warn(TAG, "UDP arbitration start failed; respond directly");
        post_near_wake_win();
        return;
    }

    near_wake_start_ble_channel(fitted);
}

/**
 * @brief 根据开关、网络和 RMS 条件决定直接响应或启动近场仲裁。
 * @param evt 唤醒事件，本函数无需读取事件内容。
 * @param ctx 订阅回调上下文，本函数未使用。
 */
static void on_wakeup(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;

    /* 前置条件：语音唤醒业务关闭时，确认本次硬件唤醒后保持静默。 */
    if (!s_voice_enabled)
    {
        drv_us673_wake_acknowledge();
        joyinside_log_info(TAG, "Voice wake disabled; ignore wake event");
        return;
    }

    /* 前置条件：这一轮不参与仲裁时，直接响应唤醒。 */
    if (near_wake_skip_arbitration())
    {
        post_near_wake_win();
        return;
    }

    /* 第 1 步：取本次唤醒的 RMS 并映射到跨设备比较域。 */
    float fitted = 0.0f; /* 映射到跨设备比较域的 RMS */
    if (!near_wake_fit_current_rms(&fitted))
    {
        post_near_wake_win();
        return;
    }

    /* 第 2 步：起 UDP 和 BLE 两路仲裁。 */
    near_wake_arbitrate(fitted);
}

/* ── 功能开关 ────────────────────────────────────────────────────────────── */
/**
 * @brief 设置语音唤醒业务开关并写入 Flash。
 * @param[in] enabled true表示处理硬件唤醒，false表示确认后保持静默。
 * @return ESP_OK表示成功；其他值表示写入 Flash 失败。
 */
esp_err_t svc_near_wake_set_voice_enabled(bool enabled)
{
    /* 语音唤醒开关写入 Flash 的结果。 */
    esp_err_t err = dev_info_set(KV_VOICE_WAKEUP, &enabled, sizeof(enabled));
    /* 成功写入 Flash 后更新内存里的开关，关闭时取消当前仲裁。 */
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
}

/**
 * @brief 查询语音唤醒业务开关。
 * @return true表示启用，false表示关闭。
 */
bool svc_near_wake_is_voice_enabled(void)
{
    return s_voice_enabled;
}

/**
 * @brief 设置近场唤醒仲裁开关并写入 Flash。
 * @param[in] enabled true表示启用近场仲裁，false表示直接响应唤醒。
 * @return ESP_OK表示成功；其他值表示写入 Flash 失败。
 */
esp_err_t svc_near_wake_set_nearby_enabled(bool enabled)
{
    /* 近场仲裁开关写入 Flash 的结果。 */
    esp_err_t err = dev_info_set(KV_NEARBY_WAKEUP, &enabled, sizeof(enabled));
    /* 成功写入 Flash 后更新内存里的开关，关闭时取消当前仲裁。 */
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
        /* 在途检测被取消时停止 BLE，并按关闭语义直接响应本次唤醒。 */
        if (cancelled)
        {
            (void)prox_wakeup_ble_stop();
            post_near_wake_win();
        }
    }
    return err;
}

/**
 * @brief 查询近场唤醒仲裁开关。
 * @return true表示启用，false表示关闭。
 */
bool svc_near_wake_is_nearby_enabled(void)
{
    return s_enabled;
}

/**
 * @brief 从 Flash 读取开关和拟合参数，并初始化 UDP、BLE 仲裁通道。
 * @param ctx 服务初始化上下文，本函数未使用。
 * @return ESP_OK 表示初始化成功，ESP_FAIL 表示 UDP 通道初始化失败。
 */
static esp_err_t svc_near_wake_init(void *ctx)
{
    (void)ctx;

    load_fit_params();
    bool voice_enabled = s_voice_enabled; /* 接收从 Flash 读取的语音唤醒开关。 */
    bool nearby_enabled = s_enabled; /* 接收从 Flash 读取的近场仲裁开关。 */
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

/**
 * @brief 获取用于注册的近场唤醒服务描述符。
 * @return 近场唤醒服务描述符指针。
 */
const app_service_t *svc_near_wake_service(void)
{
    return &s_service;
}
