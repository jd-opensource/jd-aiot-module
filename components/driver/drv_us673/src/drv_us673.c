/* ========================== drv_us673 驱动核心框架卡 ==========================
 * 职责：初始化/释放共享资源，维护运行、唤醒、对话状态，在 OTA、产测、刷机桥接、
 *       录音测试几种互斥用法之间做入口检查；各功能的数据处理在同目录的子文件里。
 *
 *   来源（入口 3）              本文件链路                              去向（出口 4）
 * ① 上层设置类调用 ──┬─► drv_us673_init ─► 建队列/锁 ─► 起任务 ─► 冷启动 US673
 *                    ├─► record_force_reset ─[互斥]─► 断电重启+恢复配置
 *                    └─► 音量/增益/灵敏度 ─────────────────────────► cias_send（UART2）
 * ② OTA/产测切换 ────► drv_us673_ota_begin ─[互斥]─► ota_takeover_locked ─► 静默链路
 *                     drv_us673_factory_audio ─[互斥]─► factory_request ─► 播放 actor
 * ③ 上层读状态 ──────► wake_pending / book_restart_pending ─────────► 一次性读走
 *
 * [互斥] 桥接占用 / OTA 正在运行 / 正在切换 / 录音测试已预约，任一成立就拒绝
 * 时序：init → 建队列与锁 → 起 RX、播放 actor、TX → 断电 300 毫秒 → 上电 → 恢复默认配置
 * 文件职责：drv_us673.c 入口检查与资源 | cias.c 帧收发 | play.c 播放 | prompt.c 提示音
 *           mic.c 上行 | ota.c OTA 通道 | factory.c 产测 | speaker.c 静音 | record.c 录音
 * ============================================================================ */
#include "drv_us673.h"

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

/* 日志标签。 */
static const char *TAG = "us673_core";

/* 音量百分比上限。 */
#define VOLUME_MAX_PERCENT                   100
/* MIC 与 AEC 模拟增益上限，对应芯片支持的最大档位。 */
#define MIC_AEC_GAIN_MAX                     19
/* 音量曲线类型：0 恢复默认音量表，1 对数曲线，2 自定义采样点。 */
#define VOLUME_CURVE_DEFAULT                 0
#define VOLUME_CURVE_LOG                     1
#define VOLUME_CURVE_CUSTOM                  2
/* 对数曲线的参数个数：max、min、k。 */
#define VOLUME_CURVE_LOG_PARAMS              3
/* 自定义曲线的采样点个数，vol 为 1、10 ... 100。 */
#define VOLUME_CURVE_CUSTOM_POINTS           11
/* 音量曲线负载上限：1 字节类型 + 最长的自定义曲线参数。 */
#define VOLUME_CURVE_PAYLOAD_MAX             (1 + VOLUME_CURVE_CUSTOM_POINTS * 4)
/* 等播放 actor 自己清掉录音测试状态的上限，单位毫秒。 */
#define RECORD_RESET_IDLE_WAIT_MS            1000
/* 等 RX 任务确认清空分帧状态的上限，单位毫秒。 */
#define RECORD_RESET_PARSER_WAIT_MS          100
/* 给 US673 断电后等它完成软关机的时间，单位毫秒。 */
#define US673_POWER_CYCLE_MS                 300
/* 起任务失败后，等已经起来的任务自己退出的时间，单位毫秒。 */
#define CIAS_TASK_EXIT_WAIT_MS               60
/* 反初始化后等 RX/TX 看到停止标记的时间，单位毫秒。 */
#define CIAS_TASK_STOP_WAIT_MS               80

/* CIAS 收发任务的名称、入口、栈、优先级、核心与内存能力。 */
static const app_task_spec_t k_cias_rx_task_spec =
{
    .name = "cias_rx",                       /* 任务名，出现在调试器和日志里 */
    .fn = cias_rx_task,                      /* 串口接收入口 */
    .stack_bytes = APP_TASK_STACK_CIAS_RX,   /* 栈大小 */
    .priority = APP_TASK_PRIO_CIAS_RX,       /* 优先级 */
    .core_id = APP_TASK_CORE_CIAS,           /* 绑定核心 */
    .caps = 0,                               /* 使用默认内存 */
};

static const app_task_spec_t k_cias_tx_task_spec =
{
    .name = "cias_tx",                       /* 任务名，出现在调试器和日志里 */
    .fn = cias_tx_task,                      /* 串口发送入口 */
    .stack_bytes = APP_TASK_STACK_CIAS_TX,   /* 栈大小 */
    .priority = APP_TASK_PRIO_CIAS_TX,       /* 优先级 */
    .core_id = APP_TASK_CORE_CIAS,           /* 绑定核心 */
    .caps = 0,                               /* 使用默认内存 */
};

/* CIAS 共享资源实例（类型与常量见 drv_us673.h）。 */
drv_us673_cias_resources_t s_cias_res;

/* 上层下推的对话会话活动状态。 */
static volatile bool s_chat_active;

/* 核心控制面独占运行状态、一次性事件标记和切换标记。 */
static struct
{
    bool running;                            /* 驱动任务和资源已经启动 */
    volatile bool wake_enable;               /* MIC 与唤醒功能的目标开关 */
    volatile bool multi_dialogue;            /* 当前是否用全双工多轮对话 */
    volatile bool us673_restarted;           /* 还没被上层取走的 US673 重启上报 */
    volatile bool wake_pending;              /* 还没被播放引擎处理的唤醒事件 */
    bool transitioning;                      /* 正在执行跨模式切换 */
} s_core;

/* 上层回调配置及其共享上下文。 */
drv_us673_config_t s_cb;

/* 本地刷机桥接把 PC 原始字节透传给 US673；状态由任务写、接收热路径读。 */
const uint8_t BRIDGE_EXIT_MAGIC[8] =
{
    0x5E, 0x71, 0x3D, 0xB0, 0x0B, 0xE1, 0x17, 0x99
};                                           /* 完整匹配后重启退出桥接 */
volatile bool s_bridge_active;               /* 当前是否处于桥接状态 */
volatile int64_t s_bridge_last_us;           /* 最近一次桥接收发时间 */
uint8_t s_bridge_exit_match;                 /* 跨分片保留的退出魔数已匹配长度 */
drv_us673_host_sink_cb_t s_bridge_host_sink; /* US673 到 PC 的数据回调 */

/* 读音频开关配置，没注册回调时按启用处理。 */
static bool cb_audio_enabled(void)
{
    return s_cb.audio_enabled ? s_cb.audio_enabled(s_cb.ctx) : true;
}

/* 读对话模式配置，没注册回调时按全双工多轮处理。 */
static bool cb_multi_dialogue(void)
{
    return s_cb.multi_dialogue ? s_cb.multi_dialogue(s_cb.ctx) : true;
}

/**
 * @brief 查询对话是否正在进行，驱动下推的状态优先
 * @return true 表示对话进行中，false 表示没有对话
 */
bool cb_chat_active(void)
{
    return s_chat_active ? true : (s_cb.chat_active ? s_cb.chat_active(s_cb.ctx) : false);
}

/**
 * @brief 查询驱动共享资源和任务是否已经启动
 * @return true 表示驱动正在运行，false 表示没初始化或已释放
 */
bool us673_running(void)
{
    return s_core.running;
}

/**
 * @brief 查询核心是否正在执行跨模式切换
 * @return true 表示正在切换，false 表示没有切换
 */
bool us673_transitioning(void)
{
    return s_core.transitioning;
}

/**
 * @brief 记住 US673 在运行中重新初始化过，等上层来取
 * @return 无
 */
void us673_mark_restarted(void)
{
    s_core.us673_restarted = true;
}

/**
 * @brief 清掉已经处理过的重启标记
 * @return 无
 */
void us673_clear_restarted(void)
{
    s_core.us673_restarted = false;
}

/**
 * @brief 记住有一个唤醒事件等着播放引擎处理
 * @return 无
 */
void us673_mark_wake_pending(void)
{
    s_core.wake_pending = true;
}

/**
 * @brief 清掉已经被处理过的唤醒标记
 * @return 无
 */
void us673_clear_wake_pending(void)
{
    s_core.wake_pending = false;
}

/**
 * @brief 查询是否还有没处理完的唤醒事件
 * @return true 表示有唤醒等着处理，false 表示没有
 */
bool drv_us673_wake_pending(void)
{
    return s_core.wake_pending;
}

/**
 * @brief 确认唤醒事件已经处理完，并清掉标记
 * @return 无
 */
void drv_us673_wake_acknowledge(void)
{
    s_core.wake_pending = false;
}

/**
 * @brief 取走一次 US673 运行中重启事件，取过就清掉
 * @return true 表示确实有一次待处理的重启，false 表示没有
 */
bool drv_us673_book_restart_pending(void)
{
    bool restarted = s_core.us673_restarted; /* 本次取到的重启标记 */
    s_core.us673_restarted = false;
    return restarted;
}

/**
 * @brief 把上层算出的对话状态下推给驱动
 * @param[in] active true 表示对话进行中，false 表示对话结束
 * @return 无
 */
void drv_us673_set_chat_active(bool active)
{
    s_chat_active = active;
}

/**
 * @brief 查询当前对话是全双工多轮还是半双工单轮
 * @return true 表示全双工多轮，false 表示半双工单轮
 */
bool drv_us673_is_multi_dialogue(void)
{
    return s_core.multi_dialogue;
}

/**
 * @brief 运行期改对话模式，并打一条日志
 * @param[in] multi true 表示全双工多轮，false 表示半双工单轮
 * @return 无
 */
void drv_us673_set_multi_dialogue(bool multi)
{
    /* 日志里的模式名。 */
    const char *mode_name = multi ? "multi-turn(full-duplex)" : "single-turn(half-duplex)";

    s_core.multi_dialogue = multi;
    joyinside_log_info(TAG, "dialogue mode -> %s", mode_name);
}

/**
 * @brief 查询驱动记住的 MIC 与唤醒目标状态
 * @return true 表示目标状态是启用，false 表示是禁用
 */
bool drv_us673_get_wake_enable(void)
{
    return s_core.wake_enable;
}

/**
 * @brief 校验音量范围后通过 CIAS 下发
 * @param[in] volume_100 百分比音量，范围 0 至 100
 * @return ESP_OK 表示控制帧已排入 CIAS 队列，其他值表示参数或发送失败
 */
esp_err_t drv_us673_set_volume(uint8_t volume_100)
{
    /* 超过芯片支持的上限时不下发。 */
    if (volume_100 > VOLUME_MAX_PERCENT)
    {
        joyinside_log_warn(TAG, "Set volume: %d out of range (max 100)", volume_100);
        return ESP_ERR_INVALID_ARG;
    }

    /* 控制帧进不了 CIAS 队列时按发送失败返回。 */
    if (!cias_send(BYLE_CODEC_SET_AUDIO_VOLUME, DEF_FILL, 1, &volume_100, NULL))
    {
        return ESP_FAIL;
    }
    return ESP_OK;
}

/**
 * @brief 把麦克风和 AEC 增益限幅后一次性下发
 * @param[in] mic_gain 麦克风增益，超过 19 时限幅
 * @param[in] aec_gain AEC 增益，超过 19 时限幅
 * @return 无
 */
void drv_us673_set_mic_aec_gain(uint8_t mic_gain, uint8_t aec_gain)
{
    /* 麦克风增益超过芯片上限时限幅到 19。 */
    if (mic_gain > MIC_AEC_GAIN_MAX)
    {
        joyinside_log_warn(TAG, "Set mic gain: %d out of range (max 19)", mic_gain);
        mic_gain = MIC_AEC_GAIN_MAX;
    }

    /* AEC 增益超过芯片上限时限幅到 19。 */
    if (aec_gain > MIC_AEC_GAIN_MAX)
    {
        joyinside_log_warn(TAG, "Set aec gain: %d out of range (max 19)", aec_gain);
        aec_gain = MIC_AEC_GAIN_MAX;
    }

    uint8_t payload[2] =
    {
        mic_gain,
        aec_gain
    }; /* 依次放麦克风增益和 AEC 增益的协议负载 */
    (void)cias_send(BYLE_CODEC_SET_MIC_AEC_GAIN, DEF_FILL, 2, payload, NULL);
}

/**
 * @brief 把唤醒词和命令词的灵敏度偏移下发给 US673
 * @param[in] wakeup_offset_01 唤醒词灵敏度偏移，单位 0.1，取值 -100 到 100
 * @param[in] cmd_offset_01 命令词灵敏度偏移，单位 0.1，取值 -100 到 100
 * @return ESP_OK 表示控制帧已排入 CIAS 队列，其他值表示发送失败
 */
esp_err_t drv_us673_set_kws_sensitivity(int8_t wakeup_offset_01, int8_t cmd_offset_01)
{
    uint8_t payload[2] =
    {
        (uint8_t)wakeup_offset_01, /* 唤醒词灵敏度偏移 */
        (uint8_t)cmd_offset_01     /* 命令词灵敏度偏移 */
    }; /* 依次放唤醒词和命令词灵敏度偏移，各 1 字节有符号数 */

    /* 控制帧进不了 CIAS 队列时按发送失败返回。 */
    if (!cias_send(BYLE_CODEC_SET_VAD_SENSITIVITY, DEF_FILL, 2, payload, NULL))
    {
        return ESP_FAIL;
    }
    return ESP_OK;
}

/* 按曲线类型算参数个数：默认不带参数，对数 3 个，自定义 11 个。 */
static uint8_t volume_curve_param_count(uint8_t type)
{
    /* 对数曲线只带 max、min、k 三个参数。 */
    if (type == VOLUME_CURVE_LOG)
    {
        return VOLUME_CURVE_LOG_PARAMS;
    }

    /* 自定义曲线带 vol 为 1、10 ... 100 的 11 个采样点。 */
    if (type == VOLUME_CURVE_CUSTOM)
    {
        return VOLUME_CURVE_CUSTOM_POINTS;
    }
    return 0;
}

/* 把每个曲线参数按 CIAS 约定写成大端序，紧跟在类型字节后面。 */
static void volume_curve_fill_payload(uint8_t *payload, const int32_t *params, uint8_t count)
{
    for (uint8_t i = 0; i < count; i++)
    {
        uint32_t value = (uint32_t)params[i]; /* 当前参数值，按大端序拆进负载 */
        payload[1 + i * 4] = (uint8_t)(value >> 24);
        payload[2 + i * 4] = (uint8_t)(value >> 16);
        payload[3 + i * 4] = (uint8_t)(value >> 8);
        payload[4 + i * 4] = (uint8_t)value;
    }
}

/**
 * @brief 校验音量曲线参数后通过 CIAS 下发
 * @param[in] type 曲线类型，0 恢复默认音量表，1 对数，2 自定义
 * @param[in] params 曲线参数，对数型为 max、min、k，自定义型为 11 个采样点，
 *                   单位都是 dB 的 100 倍；type 为 0 时可以是 NULL
 * @return ESP_OK 表示控制帧已排入 CIAS 队列，其他值表示参数或发送失败
 */
esp_err_t drv_us673_set_volume_curve(uint8_t type, const int32_t *params)
{
    uint8_t param_count = volume_curve_param_count(type); /* 本次曲线带几个参数 */

    /* 类型超出协议定义，或该带参数却没给数组时不下发。 */
    if (type > VOLUME_CURVE_CUSTOM || (param_count > 0 && !params))
    {
        joyinside_log_warn(TAG, "Set volume curve: bad type=%u", (unsigned)type);
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t payload[VOLUME_CURVE_PAYLOAD_MAX]; /* 类型字节加上最长的曲线参数 */
    payload[0] = type;
    volume_curve_fill_payload(payload, params, param_count);

    /* 控制帧进不了 CIAS 队列时按发送失败返回。 */
    if (!cias_send(BYLE_CODEC_SET_VOLUME_CURVE, DEF_FILL, 1 + (int)param_count * 4, payload, NULL))
    {
        return ESP_FAIL;
    }
    return ESP_OK;
}

/**
 * @brief 更新唤醒目标并同步给 US673
 * @param[in] enable true 表示打开 MIC 与唤醒，false 表示关闭
 * @return ESP_OK 表示命令已排入 CIAS 队列，其他值表示状态或发送失败
 */
esp_err_t drv_us673_set_wake_enable(bool enable)
{
    /* 驱动没跑或 OTA 正在独占时不能改唤醒配置。 */
    if (!s_core.running || drv_us673_is_ota_running())
    {
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t value = enable ? 1 : 0; /* 唤醒开关的单字节协议值 */

    /* 控制帧没进队列时保留原来的目标状态。 */
    if (!cias_send(BYLE_CODEC_SET_WAKE_ENABLE, DEF_FILL, 1, &value, NULL))
    {
        return ESP_FAIL;
    }
    s_core.wake_enable = enable;
    return ESP_OK;
}

/**
 * @brief 在跨模式检查内同步切换产测音频模式
 * @param[in] mode 产测音频模式编号
 * @return 无
 */
void drv_us673_factory_audio(int mode)
{
    /* TX 锁还没建出来时做不了跨模式检查。 */
    if (!s_cias_res.tx_mutex)
    {
        return;
    }

    xSemaphoreTake(s_cias_res.tx_mutex, portMAX_DELAY);

    /* 桥接占用、OTA 在跑、正在切换或录音测试已预约时都拒绝切换。 */
    if (s_bridge_active || drv_us673_is_ota_running() || s_core.transitioning || drv_us673_record_reserved())
    {
        xSemaphoreGive(s_cias_res.tx_mutex);
        joyinside_log_warn(TAG, "Factory audio ignored during bridge/OTA/transition/record test");
        return;
    }
    s_core.transitioning = true;
    xSemaphoreGive(s_cias_res.tx_mutex);

    /* 播放 actor 没切成功时记一条告警。 */
    if (!us673_factory_request(mode))
    {
        joyinside_log_warn(TAG, "Factory audio control failed: mode=%d", mode);
    }

    xSemaphoreTake(s_cias_res.tx_mutex, portMAX_DELAY);
    s_core.transitioning = false;
    xSemaphoreGive(s_cias_res.tx_mutex);
}

/* 断电前建立静默边界：占住切换标记，静默链路，清队列和分帧器。 */
static esp_err_t record_reset_quiesce_locked(void)
{
    xSemaphoreTake(s_cias_res.tx_mutex, portMAX_DELAY);

    /* 持锁再核对一次：OTA 在跑、桥接占用或别的切换没结束时都不碰硬件。 */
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

    /* RX 任务没在时限内确认清空分帧状态时，链路继续保持静默。 */
    if (!cias_parser_reset_sync(RECORD_RESET_PARSER_WAIT_MS))
    {
        s_core.transitioning = false;
        xSemaphoreGive(s_cias_res.tx_mutex);
        return ESP_ERR_TIMEOUT;
    }

    xSemaphoreGive(s_cias_res.tx_mutex);
    return ESP_OK;
}

/* 重新上电走一遍严格握手和配置；成功后解除录音测试的隔离。 */
static bool record_reset_recover(void)
{
    drv_us673_power_on();
    bool recovered = cias_recovery_config_after_ready(); /* 握手和恢复配置是否都成功 */

    /* 全部成功时旧 UART 确认已经清空，可以解除隔离。 */
    if (recovered)
    {
        us673_record_recovery_complete();
    }
    return recovered;
}

/* 按恢复结果决定链路是否继续静默，并放开切换标记。 */
static void record_reset_release(bool recovered)
{
    xSemaphoreTake(s_cias_res.tx_mutex, portMAX_DELAY);

    /* 恢复成功才让业务帧重新通过，失败就继续静默。 */
    cias_set_link_quiesced(!recovered);
    s_core.transitioning = false;
    xSemaphoreGive(s_cias_res.tx_mutex);
}

/**
 * @brief 声学测试出异常时做唯一的一次硬复位
 * @return ESP_OK 表示 US673 重新握手并恢复配置，其他值表示状态冲突、超时或恢复失败
 *
 * @note s_core.transitioning 归核心门面所有，link_quiesced 归 CIAS 层所有。建立静默边界
 *       之后失败会继续保持静默；进边界之前的检查失败不改动原链路状态。
 */
esp_err_t drv_us673_record_force_reset(void)
{
    /* 驱动没跑或 TX 锁没建出来时进不了硬复位。 */
    if (!s_core.running || !s_cias_res.tx_mutex)
    {
        return ESP_ERR_INVALID_STATE;
    }

    /* 播放 actor 没在一秒内清掉测试状态时，不贸然断电。 */
    if (us673_play_test_force_idle(RECORD_RESET_IDLE_WAIT_MS) != ESP_OK)
    {
        return ESP_FAIL;
    }

    /* 断电前先建立静默边界，建不起来就直接返回。 */
    esp_err_t err = record_reset_quiesce_locked(); /* 静默边界建立结果 */
    if (err != ESP_OK)
    {
        return err;
    }

    vTaskDelay(pdMS_TO_TICKS(US673_POWER_CYCLE_MS));
    bool recovered = record_reset_recover(); /* 重新握手和恢复配置是否成功 */
    record_reset_release(recovered);
    return recovered ? ESP_OK : ESP_FAIL;
}

/**
 * @brief 在发送锁内占住 CIAS 通道，并让 US673 进入 OTA 静默
 * @return ESP_OK 表示占用成功，其他值表示资源没就绪、模式冲突或占用失败
 */
esp_err_t drv_us673_ota_begin(void)
{
    /* 驱动没跑、产测同步对象或发送资源没建好时进不了 OTA。 */
    if (!s_core.running || !factory_audio_ready() || !s_cias_res.tx_mutex || !s_cias_res.tx_queue)
    {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(s_cias_res.tx_mutex, portMAX_DELAY);

    /* 桥接占用、OTA 已在跑、正在切换或录音测试已预约时都拒绝。 */
    if (s_bridge_active || drv_us673_is_ota_running() || s_core.transitioning || drv_us673_record_reserved())
    {
        xSemaphoreGive(s_cias_res.tx_mutex);
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err = us673_ota_takeover_locked(); /* OTA 通道占用结果 */

    /* 占用失败时放开发送锁并返回原错误。 */
    if (err != ESP_OK)
    {
        xSemaphoreGive(s_cias_res.tx_mutex);
        return err;
    }

    /* 通道占住之后清播放和上行缓存，OTA 独占数据面。 */
    us673_play_ota_begin();
    xSemaphoreGive(s_cias_res.tx_mutex);
    drv_us673_encode_reset();
    joyinside_log_info(TAG, "US673 CIAS 已进入 OTA 静默");
    return ESP_OK;
}

/**
 * @brief 退出 OTA 后恢复进入前记住的唤醒目标
 * @return 无
 */
void drv_us673_ota_resume(void)
{
    /* 通道真的放开了才恢复唤醒目标。 */
    if (us673_ota_release())
    {
        drv_us673_set_wake_enable(s_core.wake_enable);
    }
}

/**
 * @brief OTA 异常中止时只放开通道，不动唤醒开关
 * @return 无
 */
void drv_us673_ota_abort(void)
{
    (void)us673_ota_release();
}

/* 按依赖逆序释放 CIAS 和各功能模块的资源。 */
static void cias_free_resources(void)
{
    /* 录音队列会被 CIAS RX 直接访问，必须在 RX 退出后最先释放。 */
    us673_record_deinit();
    us673_speaker_deinit();
    us673_play_deinit();
    us673_factory_deinit();

    /* TX 锁建过才删。 */
    if (s_cias_res.tx_mutex)
    {
        vSemaphoreDelete(s_cias_res.tx_mutex);
        s_cias_res.tx_mutex = NULL;
    }

    /* 音频就绪信号量建过才删。 */
    if (s_cias_res.audio_ready_sem)
    {
        vSemaphoreDelete(s_cias_res.audio_ready_sem);
        s_cias_res.audio_ready_sem = NULL;
    }

    /* CIAS 发送队列建过才删。 */
    if (s_cias_res.tx_queue)
    {
        vQueueDeleteWithCaps(s_cias_res.tx_queue);
        s_cias_res.tx_queue = NULL;
    }

    /* 上行编码队列建过才删。 */
    if (s_cias_res.encode_queue)
    {
        vQueueDeleteWithCaps(s_cias_res.encode_queue);
        s_cias_res.encode_queue = NULL;
    }

    uart_driver_delete(CIAS_UART_NUM);
}

/* 删掉还留着句柄的 RX/TX 任务，并清空句柄。 */
static void cias_delete_tasks(void)
{
    /* RX 任务句柄建过才删。 */
    if (s_cias_res.rx_task)
    {
        vTaskDelete(s_cias_res.rx_task);
        s_cias_res.rx_task = NULL;
    }

    /* TX 任务句柄建过才删。 */
    if (s_cias_res.tx_task)
    {
        vTaskDelete(s_cias_res.tx_task);
        s_cias_res.tx_task = NULL;
    }
}

/* 初始化中途失败：打日志、回收已经建好的资源，再把错误码交回调用方。 */
static esp_err_t cias_abort_init(const char *message, esp_err_t err)
{
    joyinside_log_err(TAG, "%s", message);
    cias_free_resources();
    return err;
}

/* 清空各子模块运行状态，并把上层回调配置整份记进 s_cb。 */
static void core_init_state(const drv_us673_config_t *config)
{
    memset(&s_cias_res, 0, sizeof(s_cias_res));
    memset(&s_core, 0, sizeof(s_core));
    us673_ota_reset();
    s_chat_active = false;
    cias_runtime_reset();
    us673_mic_reset();
    memset(&s_cb, 0, sizeof(s_cb));

    /* 调用方给了配置就整份复制过来。 */
    if (config)
    {
        s_cb = *config;
    }

    /* 唤醒开关和对话模式的初值都从配置回调里取。 */
    s_core.wake_enable = cb_audio_enabled();
    s_core.multi_dialogue = cb_multi_dialogue();
}

/* 配好 UART2 的波特率、数据位、校验位、停止位、流控、时钟和引脚。 */
static esp_err_t cias_uart_open(void)
{
    uart_config_t cfg =
    {
        .baud_rate = CIAS_UART_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    /* 参数配置、引脚绑定、驱动安装任一步失败都算 UART 打不开。 */
    if (uart_param_config(CIAS_UART_NUM, &cfg) != ESP_OK)
    {
        return ESP_FAIL;
    }
    if (uart_set_pin(CIAS_UART_NUM, CIAS_UART_TX_PIN, CIAS_UART_RX_PIN, -1, -1) != ESP_OK)
    {
        return ESP_FAIL;
    }
    /* RX 环形缓冲给到 4 倍（约 65ms）：录音 1Mbps 连续收 PCM 时，
     * RX 任务偶尔被控制帧处理或日志拖住几十毫秒，缓冲太浅会丢字节导致整帧校验失败。 */
    if (uart_driver_install(CIAS_UART_NUM, CIAS_UART_BUF_SIZE * 4, CIAS_UART_BUF_SIZE, 0, NULL, 0) != ESP_OK)
    {
        return ESP_FAIL;
    }
    return ESP_OK;
}

/* 建 CIAS 队列、同步对象和录音、扬声器、产测三个子模块的资源。 */
static esp_err_t cias_create_resources(void)
{
    s_cias_res.encode_queue = xQueueCreateWithCaps(ENCODE_DATA_QUEUE_LEN, sizeof(encode_packet_t),
                                                   MALLOC_CAP_SPIRAM);
    s_cias_res.tx_queue = xQueueCreateWithCaps(CIAS_TX_QUEUE_LEN, sizeof(cias_tx_frame_t), MALLOC_CAP_SPIRAM);
    s_cias_res.audio_ready_sem = xSemaphoreCreateBinary();

    esp_err_t record_err = us673_record_init();          /* 录音模块初始化结果 */
    esp_err_t speaker_err = us673_speaker_init();        /* 扬声器模块初始化结果 */
    bool factory_ready = us673_factory_init() == ESP_OK; /* 产测模块初始化结果 */
    s_cias_res.tx_mutex = xSemaphoreCreateMutex();

    /* 编码队列、发送队列或就绪信号量有任一个没建出来。 */
    if (!s_cias_res.encode_queue || !s_cias_res.tx_queue || !s_cias_res.audio_ready_sem)
    {
        return ESP_ERR_NO_MEM;
    }

    /* 子模块资源或发送锁有任一个没建出来。 */
    if (record_err != ESP_OK || speaker_err != ESP_OK || !factory_ready || !s_cias_res.tx_mutex)
    {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

/* 建好全部运行期资源：CIAS 队列和子模块资源，最后是播放资源。 */
static esp_err_t cias_create_all_resources(void)
{
    /* 队列和子模块资源先建，失败时自己回收并返回内存不足。 */
    if (cias_create_resources() != ESP_OK)
    {
        return cias_abort_init("Init failed: out of memory for buffers/queues", ESP_ERR_NO_MEM);
    }

    esp_err_t play_err = us673_play_init(); /* 播放模块初始化结果 */

    /* 播放资源没建出来时回收已创建的资源，并把它自己的错误码交回去。 */
    if (play_err != ESP_OK)
    {
        return cias_abort_init("Init failed: could not create playback resources", play_err);
    }
    return ESP_OK;
}

/* 按 RX、播放 actor、TX 的顺序起三个执行体。 */
static esp_err_t cias_start_tasks(void)
{
    /* RX 先起来收帧。 */
    if (app_task_create(&k_cias_rx_task_spec, NULL, &s_cias_res.rx_task) != ESP_OK)
    {
        return ESP_FAIL;
    }

    /* 播放 actor 接着起来，才有地方放下行数据。 */
    if (us673_play_start() != ESP_OK)
    {
        return ESP_FAIL;
    }

    /* TX 最后起来发帧。 */
    if (app_task_create(&k_cias_tx_task_spec, NULL, &s_cias_res.tx_task) != ESP_OK)
    {
        return ESP_FAIL;
    }
    return ESP_OK;
}

/* 起任务失败时收回已经起来的任务，再释放全部资源。 */
static esp_err_t cias_start_tasks_or_rollback(void)
{
    /* 三个执行体起齐了就直接返回。 */
    if (cias_start_tasks() == ESP_OK)
    {
        return ESP_OK;
    }

    joyinside_log_err(TAG, "Init failed: could not create CIAS tasks");
    s_core.running = false;

    /* 先给已经起来的任务一点时间退出并释放任务内缓冲，再兜底删除。 */
    vTaskDelay(pdMS_TO_TICKS(CIAS_TASK_EXIT_WAIT_MS));
    cias_delete_tasks();
    cias_free_resources();
    return ESP_ERR_NO_MEM;
}

/* 任务起来之后冷启动 US673，并按就绪握手恢复默认配置。 */
static void cias_cold_start_chip(void)
{
    drv_us673_power_off();
    vTaskDelay(pdMS_TO_TICKS(US673_POWER_CYCLE_MS)); /* 等 US673 完成软关机 */
    drv_us673_power_on();
    cias_config_after_ready();
}

/**
 * @brief 初始化驱动状态、CIAS 资源、播放引擎和收发任务，并冷启动 US673
 * @param[in] config 上层回调配置，NULL 表示全部用默认行为
 * @return ESP_OK 表示成功，其他值表示重复初始化、资源不足或 UART 配置失败
 */
esp_err_t drv_us673_init(const drv_us673_config_t *config)
{
    /* 驱动已经在跑时拒绝重复初始化。 */
    if (s_core.running)
    {
        joyinside_log_err(TAG, "Init failed: already initialised");
        return ESP_ERR_INVALID_STATE;
    }

    /* 第 1 步：清空各模块运行状态，记下上层回调配置。 */
    core_init_state(config);

    /* 第 2 步：配 UART2。 */
    if (cias_uart_open() != ESP_OK)
    {
        return cias_abort_init("Init failed: UART2 driver install/config error", ESP_FAIL);
    }

    /* 第 3 步：建 CIAS 队列、同步对象、子模块资源和播放资源。 */
    esp_err_t res_err = cias_create_all_resources(); /* 运行期资源初始化结果 */
    if (res_err != ESP_OK)
    {
        return res_err;
    }

    /* 第 4 步：标记驱动已运行，再起 RX、播放 actor 和 TX。 */
    s_core.running = true;
    if (cias_start_tasks_or_rollback() != ESP_OK)
    {
        return ESP_ERR_NO_MEM;
    }
    joyinside_log_info(TAG, "Init 'drv_us673': UART2 1Mbps up");

    /* 第 5 步：冷启动 US673，按就绪握手恢复默认配置。 */
    cias_cold_start_chip();
    return ESP_OK;
}

/**
 * @brief 停掉驱动任务，并按初始化逆序释放全部资源
 * @return 无
 */
void drv_us673_deinit(void)
{
    /* 驱动没跑时没有任务或运行期资源要释放。 */
    if (!s_core.running)
    {
        return;
    }

    /* 先关录音并作废没完成的确认，队列和信号量留给还没退出的 RX 用。 */
    drv_us673_record_close();
    drv_us673_record_release();
    s_core.running = false;

    /* 等 RX/TX 看到停止标记，不再碰运行期资源。 */
    vTaskDelay(pdMS_TO_TICKS(CIAS_TASK_STOP_WAIT_MS));
    cias_delete_tasks();

    /* 到这一步才能释放 RX 曾经直接访问过的录音资源。 */
    cias_free_resources();
}
