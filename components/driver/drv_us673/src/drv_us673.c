/*
 * US673 驱动核心门面。
 *
 * 本文件只统筹驱动生命周期和跨功能准入：初始化/释放共享资源，维护运行、唤醒、对话
 * 及受控切换状态，并在 OTA、产测、桥接等互斥模式之间做入口检查。各功能的具体
 * 状态和数据处理分别由 cias/play/prompt/book/factory/ota/mic 模块持有。
 */
#include "drv_us673.h"

static const char *TAG = "us673_core"; /* 核心门面日志标签 */

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/idf_additions.h"

#include "joyinside_log.h"
#include "driver/uart.h"
#include "driver/gpio.h"

#include "app_task.h"
#include "app_task_prio.h"

/* CIAS共享资源实例（类型与常量见 drv_us673.h） */
drv_us673_cias_resources_t s_cias_res;

static volatile bool s_chat_active; /* 上层下推的对话会话活动状态 */

/* 核心控制面独占驱动生命周期、运行门控和一次性锁存。 */
static struct
{
    bool running;                  /* 驱动任务和资源已经启动 */
    volatile bool wake_enable;     /* MIC与唤醒功能目标开关 */
    volatile bool multi_dialogue;  /* 当前是否使用全双工多轮对话 */
    volatile bool us673_restarted; /* 尚未被上层消费的重启上报 */
    volatile bool wake_pending;    /* 尚未被播放引擎处理的唤醒事件 */
    bool transitioning;            /* 正在执行跨模式受控切换 */
} s_core;

/* 上层回调配置及其共享上下文。 */
drv_us673_config_t s_cb;

/* 本地刷机桥接将 PC 原始字节透传至 US673；状态由任务写入、接收热路径读取。 */
const uint8_t BRIDGE_EXIT_MAGIC[8] =
{
    0x5E, 0x71, 0x3D, 0xB0, 0x0B, 0xE1, 0x17, 0x99
}; /* 完整匹配后重启退出桥接 */
volatile bool s_bridge_active;                  /* 当前是否处于桥接状态 */
volatile int64_t s_bridge_last_us;              /* 最近一次桥接收发时间 */
uint8_t s_bridge_exit_match;                    /* 跨分片保留已匹配的退出魔数前缀长度 */
drv_us673_host_sink_cb_t s_bridge_host_sink;   /* US673 至 PC 的数据回调 */

/**
 * @brief 读取音频使能配置
 * @return 已注册回调时返回回调结果，否则返回 true
 */
static bool cb_audio_enabled(void)
{
    return s_cb.audio_enabled ? s_cb.audio_enabled(s_cb.ctx) : true;
}

/**
 * @brief 合并驱动锁存与上层回调，查询对话活动状态
 * @return 对话会话活动时返回 true，否则返回 false
 */
bool cb_chat_active(void)
{
    return s_chat_active ? true : (s_cb.chat_active ? s_cb.chat_active(s_cb.ctx) : false);
}

/**
 * @brief 读取对话模式配置
 * @return 已注册回调时返回回调结果，否则返回 true
 */
static bool cb_multi_dialogue(void)
{
    return s_cb.multi_dialogue ? s_cb.multi_dialogue(s_cb.ctx) : true;
}

/**
 * @brief 查询核心是否正在执行跨模式切换
 * @return 正在切换时返回 true，否则返回 false
 */
bool us673_transitioning(void)
{
    return s_core.transitioning;
}

/**
 * @brief 查询驱动共享资源与任务是否正在运行
 * @return 驱动运行时返回 true，否则返回 false
 */
bool us673_running(void)
{
    return s_core.running;
}

/**
 * @brief 锁存 US673 运行中重新初始化事件
 * @return 无
 */
void us673_mark_restarted(void)
{
    s_core.us673_restarted = true;
}

/**
 * @brief 锁存待播放器仲裁的唤醒事件
 * @return 无
 */
void us673_mark_wake_pending(void)
{
    s_core.wake_pending = true;
}

/**
 * @brief 清除已完成仲裁的唤醒锁存
 * @return 无
 */
void us673_clear_wake_pending(void)
{
    s_core.wake_pending = false;
}

/**
 * @brief 清除已处理的 US673 重启锁存
 * @return 无
 */
void us673_clear_restarted(void)
{
    s_core.us673_restarted = false;
}

/**
 * @brief 更新驱动侧对话活动锁存
 * @param[in] active true 表示对话活动，false 表示对话结束
 * @return 无
 */
void drv_us673_set_chat_active(bool active)
{
    s_chat_active = active;
}

/**
 * @brief 查询当前对话的半双工或全双工模式
 * @return 全双工多轮返回 true，半双工单轮返回 false
 */
bool drv_us673_is_multi_dialogue(void)
{
    return s_core.multi_dialogue;
}

/**
 * @brief 覆盖运行期对话模式并记录变化
 * @param[in] multi true 表示全双工多轮，false 表示半双工单轮
 * @return 无
 */
void drv_us673_set_multi_dialogue(bool multi)
{
    s_core.multi_dialogue = multi;
    joyinside_log_info(TAG, "dialogue mode -> %s", multi ? "multi-turn(full-duplex)" : "single-turn(half-duplex)");
}

/**
 * @brief 校验百分比音量并通过 CIAS 下发
 * @param[in] volume_100 百分比音量，范围为 0 至 100
 * @return ESP_OK表示控制帧已排入CIAS队列；其他值表示参数或发送失败
 */
esp_err_t drv_us673_set_volume(uint8_t volume_100)
{
    /* 音量超过芯片支持上限时拒绝下发。 */
    if (volume_100 > 100)
    {
        joyinside_log_warn(TAG, "Set volume: %d out of range (max 100)", volume_100);
        return ESP_ERR_INVALID_ARG;
    }
    /* 控制帧无法进入CIAS队列时返回失败。 */
    if (!cias_send(BYLE_CODEC_SET_AUDIO_VOLUME, DEF_FILL, 1, &volume_100, NULL))
    {
        return ESP_FAIL;
    }
    return ESP_OK;
}

/**
 * @brief 限幅麦克风与 AEC 增益后一次性下发
 * @param[in] mic_gain 麦克风增益，超过 19 时限幅
 * @param[in] aec_gain AEC 增益，超过 19 时限幅
 * @return 无
 */
void drv_us673_set_mic_aec_gain(uint8_t mic_gain, uint8_t aec_gain)
{
    /* 麦克风增益超过芯片上限时限幅为 19。 */
    if (mic_gain > 19)
    {
        joyinside_log_warn(TAG, "Set mic gain: %d out of range (max 19)", mic_gain);
        mic_gain = 19;
    }
    /* AEC 增益超过芯片上限时限幅为 19。 */
    if (aec_gain > 19)
    {
        joyinside_log_warn(TAG, "Set aec gain: %d out of range (max 19)", aec_gain);
        aec_gain = 19;
    }
    uint8_t payload[2] =
    {
        mic_gain,
        aec_gain
    }; /* 同时承载麦克风与 AEC 增益的协议负载 */
    (void)cias_send(BYLE_CODEC_SET_MIC_AEC_GAIN, DEF_FILL, 2, payload, NULL);
}

/**
 * @brief 把唤醒词与命令词的灵敏度偏移下发给 US673
 * @param[in] wakeup_offset_01 唤醒词灵敏度偏移，单位 0.1，取值 -100～100 即 -10.0～+10.0
 * @param[in] cmd_offset_01 命令词灵敏度偏移，单位 0.1，取值 -100～100 即 -10.0～+10.0
 * @return ESP_OK 表示控制帧已排入 CIAS 队列；其他值表示发送失败
 */
esp_err_t drv_us673_set_kws_sensitivity(int8_t wakeup_offset_01, int8_t cmd_offset_01)
{
    uint8_t payload[2] =
    {
        (uint8_t)wakeup_offset_01,  /* 唤醒词灵敏度偏移 */
        (uint8_t)cmd_offset_01      /* 命令词灵敏度偏移 */
    }; /* 依次承载唤醒词与命令词灵敏度偏移（各 1 字节有符号数）的协议负载 */
    /* 控制帧无法进入 CIAS 队列时返回失败。 */
    if (!cias_send(BYLE_CODEC_SET_VAD_SENSITIVITY, DEF_FILL, 2, payload, NULL))
    {
        return ESP_FAIL;
    }
    return ESP_OK;
}

/**
 * @brief 校验音量曲线参数并通过 CIAS 下发
 * @param[in] type 曲线类型，0 表示恢复默认音量表，1 为对数，2 为自定义
 * @param[in] params 曲线参数，对数型为 max、min、k，自定义型为 11 个采样点，
 *                   单位均为 dB 的 100 倍；type 为 0 时可为 NULL
 * @return ESP_OK 表示控制帧已排入 CIAS 队列；其他值表示参数或发送失败
 */
esp_err_t drv_us673_set_volume_curve(uint8_t type, const int32_t *params)
{
    /* 按曲线类型确定参数个数：默认型不带参数，对数型为 max/min/k，自定义型为 11 个采样点。 */
    uint8_t param_count = 0;
    /* 对数曲线只携带 max、min、k 三个参数。 */
    if (type == 1)
    {
        param_count = 3;
    }
    /* 自定义曲线携带 vol 为 1、10...100 的 11 个采样点。 */
    else if (type == 2)
    {
        param_count = 11;
    }
    /* 类型超出协议定义，或需要参数却未提供参数数组时拒绝下发。 */
    if (type > 2 || (param_count > 0 && !params))
    {
        joyinside_log_warn(TAG, "Set volume curve: bad type=%u", (unsigned)type);
        return ESP_ERR_INVALID_ARG;
    }
    /* 曲线帧负载为类型字节加曲线参数，最长不超过 1 + 11 * 4 字节。 */
    uint8_t payload[1 + 11 * 4]; /* 类型字节与最长的自定义曲线参数 */
    payload[0] = type;
    /* 每个参数按 CIAS 约定以大端序写入负载。 */
    for (uint8_t i = 0; i < param_count; i++)
    {
        uint32_t value = (uint32_t)params[i]; /* 当前采样点或曲线参数的值，按大端序拆分到负载 */
        payload[1 + i * 4] = (uint8_t)(value >> 24);
        payload[2 + i * 4] = (uint8_t)(value >> 16);
        payload[3 + i * 4] = (uint8_t)(value >> 8);
        payload[4 + i * 4] = (uint8_t)value;
    }
    /* 控制帧无法进入 CIAS 队列时返回失败。 */
    if (!cias_send(BYLE_CODEC_SET_VOLUME_CURVE, DEF_FILL, 1 + (int)param_count * 4, payload, NULL))
    {
        return ESP_FAIL;
    }
    return ESP_OK;
}

/**
 * @brief 在跨模式门禁内同步切换工厂音频模式
 * @param[in] mode 工厂音频模式编号
 * @return 无
 */
void drv_us673_factory_audio(int mode)
{
    /* TX 互斥锁未创建时无法执行跨模式准入。 */
    if (!s_cias_res.tx_mutex)
    {
        return;
    }
    xSemaphoreTake(s_cias_res.tx_mutex, portMAX_DELAY);
    /* 桥接占用、OTA 运行、已有切换或录音测试预约任一成立时拒绝切换。 */
    if (s_bridge_active || drv_us673_is_ota_running() || s_core.transitioning || drv_us673_record_reserved())
    {
        xSemaphoreGive(s_cias_res.tx_mutex);
        joyinside_log_warn(TAG, "Factory audio ignored during bridge/OTA/transition/record test");
        return;
    }
    s_core.transitioning = true;
    xSemaphoreGive(s_cias_res.tx_mutex);

    /* 播放 actor 未完成模式切换时记录失败。 */
    if (!us673_factory_request(mode))
    {
        joyinside_log_warn(TAG, "Factory audio control failed: mode=%d", mode);
    }

    xSemaphoreTake(s_cias_res.tx_mutex, portMAX_DELAY);
    s_core.transitioning = false;
    xSemaphoreGive(s_cias_res.tx_mutex);
}

/**
 * @brief 执行声学测试异常恢复的唯一硬复位流程
 *
 * @return ESP_OK 表示 US673 重新握手并恢复配置，其他值表示状态冲突、超时或恢复失败
 *
 * @note s_core.transitioning 归核心门面所有，link_quiesced 归 CIAS 层所有。建立静默
 *       复位边界后的失败会继续保持链路静默；进入边界前的检查失败不改变原链路状态。
 */
esp_err_t drv_us673_record_force_reset(void)
{
    /* 驱动未运行或 TX 互斥锁未创建时，不能进入硬复位流程。 */
    if (!s_core.running || !s_cias_res.tx_mutex)
    {
        return ESP_ERR_INVALID_STATE;
    }

    /* 播放 actor 未能在一秒内清除测试状态时，不贸然断电。 */
    if (us673_play_test_force_idle(1000) != ESP_OK)
    {
        return ESP_FAIL;
    }

    /* 持 TX 锁再次核对互斥状态并建立复位边界；队列、RX分帧器及录音门均在断电前清空。 */
    xSemaphoreTake(s_cias_res.tx_mutex, portMAX_DELAY);
    /* OTA 正在运行、桥接已占用或其它切换未结束时，拒绝录音测试硬复位。 */
    if (drv_us673_is_ota_running() || s_bridge_active || s_core.transitioning)
    {
        xSemaphoreGive(s_cias_res.tx_mutex);
        return ESP_ERR_INVALID_STATE;
    }
    s_core.transitioning = true;
    cias_set_link_quiesced(true);
    us673_record_force_idle();
    xQueueReset(s_cias_res.tx_queue);
    drv_us673_power_off();
    uart_flush_input(CIAS_UART_NUM);
    /* RX 任务未在一百毫秒内确认清理分帧状态时，保持链路静默并返回超时。 */
    if (!cias_parser_reset_sync(100))
    {
        s_core.transitioning = false;
        xSemaphoreGive(s_cias_res.tx_mutex);
        return ESP_ERR_TIMEOUT;
    }
    xSemaphoreGive(s_cias_res.tx_mutex);

    vTaskDelay(pdMS_TO_TICKS(300));
    drv_us673_power_on();
    /* 恢复结果用于决定是否解除事务隔离和链路静默。 */
    bool recovered = cias_recovery_config_after_ready();

    /* 握手及全部恢复帧均成功时，旧 UART 确认已被清空，可以解除录音事务隔离。 */
    if (recovered)
    {
        us673_record_recovery_complete();
    }

    xSemaphoreTake(s_cias_res.tx_mutex, portMAX_DELAY);
    /* 恢复失败继续隔离链路，恢复成功后重新放行业务帧。 */
    cias_set_link_quiesced(!recovered);
    s_core.transitioning = false;
    xSemaphoreGive(s_cias_res.tx_mutex);
    return recovered ? ESP_OK : ESP_FAIL;
}

/**
 * @brief 更新唤醒目标并向 US673 同步开关
 * @param[in] enable true 表示启用 MIC 与唤醒，false 表示禁用
 * @return ESP_OK表示命令已排入CIAS队列；其他值表示驱动状态或发送失败
 */
esp_err_t drv_us673_set_wake_enable(bool enable)
{
    /* 驱动未运行或OTA独占正在运行时拒绝修改唤醒配置。 */
    if (!s_core.running || drv_us673_is_ota_running())
    {
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t value = enable ? 1 : 0; /* 唤醒开关的单字节协议值。 */
    /* 控制帧未能进入CIAS队列时保留旧的驱动目标状态。 */
    if (!cias_send(BYLE_CODEC_SET_WAKE_ENABLE, DEF_FILL, 1, &value, NULL))
    {
        return ESP_FAIL;
    }
    s_core.wake_enable = enable;
    return ESP_OK;
}

/**
 * @brief 查询驱动保存的 MIC 与唤醒目标状态
 * @return 启用时返回 true，否则返回 false
 */
bool drv_us673_get_wake_enable(void)
{
    /* 返回当前唤醒开关状态。 */
    return s_core.wake_enable;
}

/**
 * @brief 原子接管 CIAS 通道并进入 US673 OTA 静默模式
 * @return ESP_OK 表示接管成功，其他值表示资源未就绪、模式冲突或接管失败
 */
esp_err_t drv_us673_ota_begin(void)
{
    /* 门面负责跨模式准入，OTA模块负责锁内通道接管。 */
    /* 阶段一：校验驱动、工厂同步对象和 CIAS 发送资源均已就绪。 */
    if (!s_core.running || !factory_audio_ready() || !s_cias_res.tx_mutex || !s_cias_res.tx_queue)
    {
        return ESP_ERR_INVALID_STATE;
    }

    /* 阶段二：在 TX 锁内检查桥接/OTA/切换互斥，并排入静默控制帧。 */
    xSemaphoreTake(s_cias_res.tx_mutex, portMAX_DELAY);
    /* 桥接已占用、OTA 正在运行、其它切换未结束或录音测试已预约时，拒绝 OTA 接管。 */
    if (s_bridge_active || drv_us673_is_ota_running() || s_core.transitioning || drv_us673_record_reserved())
    {
        xSemaphoreGive(s_cias_res.tx_mutex);
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = us673_ota_takeover_locked(); /* OTA 通道接管结果 */
    /* OTA 通道接管失败时释放 TX 锁并返回原错误。 */
    if (err != ESP_OK)
    {
        xSemaphoreGive(s_cias_res.tx_mutex);
        return err;
    }
    /* 阶段三：同步清理播放与上行缓存，完成 OTA 数据面的独占。 */
    us673_play_ota_begin();
    xSemaphoreGive(s_cias_res.tx_mutex);
    drv_us673_encode_reset();
    joyinside_log_info(TAG, "US673 CIAS 已进入 OTA 静默");
    return ESP_OK;
}

/**
 * @brief 退出 OTA 门控并恢复进入 OTA 前保存的唤醒目标
 * @return 无
 */
void drv_us673_ota_resume(void)
{
    /* OTA 门控成功释放时恢复原唤醒目标。 */
    if (us673_ota_release())
    {
        drv_us673_set_wake_enable(s_core.wake_enable);
    }
}

/**
 * @brief 异常中止 OTA 时仅解除通道占用
 * @return 无
 */
void drv_us673_ota_abort(void)
{
    /* 只释放通道，不改变既有唤醒恢复行为。 */
    (void)us673_ota_release();
}

/**
 * @brief 查询是否仍有未处理的唤醒事件
 * @return 有待处理唤醒时返回 true，否则返回 false
 */
bool drv_us673_wake_pending(void)
{
    /* 返回是否有待确认的唤醒事件。 */
    return s_core.wake_pending;
}

/**
 * @brief 确认唤醒事件已完成仲裁并清除锁存
 * @return 无
 */
void drv_us673_wake_acknowledge(void)
{
    /* 确认并清除待处理唤醒事件。 */
    s_core.wake_pending = false;
}

/**
 * @brief 消费一次 US673 运行中重启事件
 * @return 有待处理重启时返回 true，否则返回 false
 */
bool drv_us673_book_restart_pending(void)
{
    bool r = s_core.us673_restarted; /* 本次消费到的重启状态 */
    s_core.us673_restarted = false;
    return r;
}

/* ── 初始化与反初始化 ───────────────────────────────────────────────────── */

/**
 * @brief 按依赖逆序释放 CIAS 及各功能模块资源
 * @return 无
 */
static void cias_free_resources(void)
{
    /* 录音队列会被CIAS RX直接访问，必须在RX退出后最先释放。 */
    us673_record_deinit();
    us673_speaker_deinit();
    us673_play_deinit();
    us673_factory_deinit();
    /* TX 互斥锁存在时删除并清空句柄。 */
    if (s_cias_res.tx_mutex)
    {
        vSemaphoreDelete(s_cias_res.tx_mutex);
        s_cias_res.tx_mutex = NULL;
    }
    /* 音频就绪信号量存在时删除并清空句柄。 */
    if (s_cias_res.audio_ready_sem)
    {
        vSemaphoreDelete(s_cias_res.audio_ready_sem);
        s_cias_res.audio_ready_sem = NULL;
    }
    /* CIAS 发送队列存在时删除并清空句柄。 */
    if (s_cias_res.tx_queue)
    {
        vQueueDeleteWithCaps(s_cias_res.tx_queue);
        s_cias_res.tx_queue = NULL;
    }
    /* 上行编码队列存在时删除并清空句柄。 */
    if (s_cias_res.encode_queue)
    {
        vQueueDeleteWithCaps(s_cias_res.encode_queue);
        s_cias_res.encode_queue = NULL;
    }
    uart_driver_delete(CIAS_UART_NUM);
}

/**
 * @brief 初始化驱动状态、CIAS 资源、播放引擎与收发任务并冷启动 US673
 * @param[in] config 上层回调配置；NULL 表示全部采用默认行为
 * @return ESP_OK 表示成功，其他值表示重复初始化、资源不足或 UART 配置失败
 */
esp_err_t drv_us673_init(const drv_us673_config_t *config)
{
    /* 驱动已经运行时拒绝重复初始化。 */
    if (s_core.running)
    {
        joyinside_log_err(TAG, "Init failed: already initialised");
        return ESP_ERR_INVALID_STATE;
    }
    /* 阶段一：清空各模块运行态并保存上层回调配置。 */
    memset(&s_cias_res, 0, sizeof(s_cias_res));
    memset(&s_core, 0, sizeof(s_core));
    us673_ota_reset();
    s_chat_active = false;
    cias_runtime_reset();
    us673_mic_reset();
    memset(&s_cb, 0, sizeof(s_cb));
    /* 调用方提供配置时复制全部回调与上下文。 */
    if (config)
    {
        s_cb = *config;
    }
    /* 从配置初始化唤醒开关的单一事实源。 */
    s_core.wake_enable = cb_audio_enabled();
    /* 从配置初始化对话模式的单一事实源。 */
    s_core.multi_dialogue = cb_multi_dialogue();

    /* 阶段二：配置 UART2 物理链路，任一步失败都统一回收。 */
    /* UART2 的波特率、数据位、校验位、停止位、流控与时钟配置。 */
    uart_config_t cfg =
    {
        .baud_rate = CIAS_UART_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    /* UART 参数配置、引脚绑定或驱动安装任一步失败时统一回收。 */
    if (uart_param_config(CIAS_UART_NUM, &cfg) != ESP_OK ||
        uart_set_pin(CIAS_UART_NUM, CIAS_UART_TX_PIN, CIAS_UART_RX_PIN, -1, -1) != ESP_OK ||
        uart_driver_install(CIAS_UART_NUM, CIAS_UART_BUF_SIZE * 2, CIAS_UART_BUF_SIZE, 0, NULL, 0) != ESP_OK)
    {
        joyinside_log_err(TAG, "Init failed: UART2 driver install/config error");
        cias_free_resources();
        return ESP_FAIL;
    }

    /* 阶段三：创建 CIAS 队列、同步对象和各功能模块资源。 */
    s_cias_res.encode_queue = xQueueCreateWithCaps(ENCODE_DATA_QUEUE_LEN, sizeof(encode_packet_t), MALLOC_CAP_SPIRAM);
    s_cias_res.tx_queue = xQueueCreateWithCaps(CIAS_TX_QUEUE_LEN, sizeof(cias_tx_frame_t), MALLOC_CAP_SPIRAM);
    s_cias_res.audio_ready_sem = xSemaphoreCreateBinary();
    /* 记录录音模块运行期资源的初始化结果。 */
    esp_err_t record_err = us673_record_init();
    /* 标记扬声器静音事务同步对象是否创建成功。 */
    esp_err_t speaker_err = us673_speaker_init();
    /* 标记工厂音频模块的同步资源是否创建成功。 */
    bool factory_ready = us673_factory_init() == ESP_OK;
    s_cias_res.tx_mutex = xSemaphoreCreateMutex();
    /* 任一编码队列、发送队列、就绪信号量、录音资源、扬声器资源、工厂资源或 TX 互斥锁不可用时，统一回收。 */
    if (!s_cias_res.encode_queue || !s_cias_res.tx_queue || !s_cias_res.audio_ready_sem || record_err != ESP_OK ||
        speaker_err != ESP_OK || !factory_ready || !s_cias_res.tx_mutex)
    {
        joyinside_log_err(TAG, "Init failed: out of memory for buffers/queues");
        cias_free_resources();
        return ESP_ERR_NO_MEM;
    }
    /* 播放模块运行期资源的初始化结果。 */
    esp_err_t play_err = us673_play_init();
    /* 播放资源初始化失败时回收此前创建的全部资源。 */
    if (play_err != ESP_OK)
    {
        joyinside_log_err(TAG, "Init failed: could not create playback resources");
        cias_free_resources();
        return play_err;
    }

    s_core.running = true;

    /* 阶段四：依次启动 RX、播放 actor 和 TX，失败时等待并清理已启动任务。 */
    /* CIAS RX 任务的名称、入口、栈、优先级、核心与内存能力配置。 */
    app_task_spec_t rx_spec =
    {
        .name = "cias_rx",
        .fn = cias_rx_task,
        .stack_bytes = APP_TASK_STACK_CIAS_RX,
        .priority = APP_TASK_PRIO_CIAS_RX,
        .core_id = APP_TASK_CORE_CIAS,
        .caps = 0,
    };
    /* CIAS TX 任务的名称、入口、栈、优先级、核心与内存能力配置。 */
    app_task_spec_t tx_spec =
    {
        .name = "cias_tx",
        .fn = cias_tx_task,
        .stack_bytes = APP_TASK_STACK_CIAS_TX,
        .priority = APP_TASK_PRIO_CIAS_TX,
        .core_id = APP_TASK_CORE_CIAS,
        .caps = 0,
    };
    /* RX 任务创建、播放 actor 启动或 TX 任务创建任一步失败时统一回收。 */
    if (app_task_create(&rx_spec, NULL, &s_cias_res.rx_task) != ESP_OK || us673_play_start() != ESP_OK ||
        app_task_create(&tx_spec, NULL, &s_cias_res.tx_task) != ESP_OK)
    {
        joyinside_log_err(TAG, "Init failed: could not create CIAS tasks");
        s_core.running = false;
        /* 先让已启动任务退出并释放任务内缓冲，再兜底删除残留任务。 */
        vTaskDelay(pdMS_TO_TICKS(60));
        /* RX 任务句柄已创建时删除残留任务并清空句柄。 */
        if (s_cias_res.rx_task)
        {
            vTaskDelete(s_cias_res.rx_task);
            s_cias_res.rx_task = NULL;
        }
        /* TX 任务句柄已创建时删除残留任务并清空句柄。 */
        if (s_cias_res.tx_task)
        {
            vTaskDelete(s_cias_res.tx_task);
            s_cias_res.tx_task = NULL;
        }
        cias_free_resources();
        return ESP_ERR_NO_MEM;
    }

    joyinside_log_info(TAG, "Init 'drv_us673': UART2 1Mbps up");

    /* 阶段五：任务稳定后冷启动芯片，并通过就绪握手恢复默认配置。 */
    drv_us673_power_off();
    vTaskDelay(pdMS_TO_TICKS(300)); /* 等待 US673 完成软关机。 */
    drv_us673_power_on();
    cias_config_after_ready();
    return ESP_OK;
}

/**
 * @brief 停止驱动任务并按初始化逆序释放全部资源
 * @return 无
 */
void drv_us673_deinit(void)
{
    /* 驱动未运行时没有任务或运行期资源需要释放。 */
    if (!s_core.running)
    {
        return;
    }
    /* 先关闭PCM门并作废ACK事务，但保持队列/信号量供尚未退出的RX安全访问。 */
    drv_us673_record_close();
    drv_us673_record_release();
    s_core.running = false;
    vTaskDelay(pdMS_TO_TICKS(80)); /* 等待RX/TX观察停止状态并停止访问运行期资源。 */
    /* RX 任务仍保留句柄时删除任务并清空句柄。 */
    if (s_cias_res.rx_task)
    {
        vTaskDelete(s_cias_res.rx_task);
        s_cias_res.rx_task = NULL;
    }
    /* TX 任务仍保留句柄时删除任务并清空句柄。 */
    if (s_cias_res.tx_task)
    {
        vTaskDelete(s_cias_res.tx_task);
        s_cias_res.tx_task = NULL;
    }
    /* cias_free_resources中的record_deinit此时才释放RX曾直接访问的录音资源。 */
    cias_free_resources();
}
