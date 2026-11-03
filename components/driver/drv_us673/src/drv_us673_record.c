/* ======================= US673 录音数据面 框架卡 ==========================
 * 职责：独占 12 帧 PCM 队列和启停 ACK；服务控制任务调 open/start/stop/close，
 *       CIAS RX 任务只调 on_* 回调，WS 录音任务只调 recv。
 *
 *   来源（入口 3）                  关键链路（本模块）                        去向（出口 5）
 * ① 服务控制任务 ─┬─► reserve / open / close ────────────────────────────────► 占用标记
 *                 ├─► drv_us673_record_start ─► record_ack_prepare ─► cias_send ► CIAS TX
 *                 └─► drv_us673_record_stop ──► record_ack_prepare ─► cias_send ► CIAS TX
 * ② CIAS RX 任务 ─┬─► us673_record_on_start_ack ─[事务匹配]─► mode=模式 ────► ACK 信号量
 *                 ├─► us673_record_on_stop_ack ─[事务匹配]──► mode=0 ───────► ACK 信号量
 *                 └─► us673_record_on_pcm ─[正在录音且 1024 字节]─► xQueueSend ► PCM 队列
 * ③ WS 录音任务 ────► drv_us673_record_recv ─► xQueueReceive ────────────────► 取走 PCM 帧
 *
 * [前置条件] start 要会话已打开且没有 ACK 在途；收 PCM 要 mode 非 0 且长度 1024 字节
 * 时序：reserve → open → START(0x011A) → ACK → PCM(0x0123) → STOP(0x011B) → ACK → close
 * 文件职责：drv_us673_record.c 录音数据面；ACK 事务和 PCM 队列都只由本文件改
 * ======================================================================== */
#include "drv_us673.h"

#include <string.h>

#include "freertos/idf_additions.h"
#include "esp_heap_caps.h"

/* PCM 队列能缓存的帧数：每帧约 16ms，128 帧约 2 秒积压余量，
 * 用来扛住 WS 同步发送被 WiFi/对端抖动卡住的那一两秒（PSRAM 约 132KB）。 */
#define RECORD_DATA_QUEUE_LEN    128

/* ACK 命令字为空时的占位值，表示当前没有在等任何 ACK。 */
#define RECORD_ACK_NONE          0

/* 启停控制帧入发送队列时的最长等待，单位毫秒。 */
#define RECORD_SEND_WAIT_MS      100

/* 保护录音模式、ACK 事务及统计字段的轻量临界区锁。 */
static portMUX_TYPE s_record_lock = portMUX_INITIALIZER_UNLOCKED;

/* 录音数据面运行期上下文；RTOS 对象在 RX 任务存活期间不换址。 */
static struct
{
    QueueHandle_t queue;         /* 12 帧定长 PCM 队列，驱动运行期地址不变 */
    SemaphoreHandle_t ack_sem;   /* 0x011A/0x011B 共用 ACK 通知，运行期地址不变 */
    uint8_t mode;                /* 0 表示不收 PCM，1/2 是当前协议录音模式 */
    uint8_t ack_status;          /* 本轮 ACK 的协议状态，0 表示成功 */
    uint8_t ack_mode;            /* START ACK 回显的实际录音模式 */
    uint16_t ack_cmd;            /* 已收到且属于本轮事务的 ACK 命令字 */
    uint16_t expected_cmd;       /* 本轮唯一等待的 ACK 命令字，0 表示事务已失效 */
    uint8_t expected_mode;       /* START 请求的模式，用来拒绝模式不符的 ACK */
    uint32_t queue_drops;        /* 队列满时主动丢弃的累计帧数 */
    bool reserved;               /* 声学测试对 US673 的跨模块占用标记 */
    bool opened;                 /* 录音会话是否已打开 */
    bool recovery_required;      /* 事务没确认就被打断，要先硬复位或 STOP 才能重开 */
} s_record;

/* ACK 等待结果，用于区分成功、超时和事务被主动作废。 */
typedef enum
{
    RECORD_ACK_WAIT_OK = 0,      /* 收到且匹配当前命令与模式的 ACK */
    RECORD_ACK_WAIT_TIMEOUT,     /* 超时并记下需要恢复，要 STOP 或硬复位才能重开 */
    RECORD_ACK_WAIT_INVALIDATED, /* close/force_idle 已取消正在等待的事务 */
} record_ack_wait_result_t;

/* 启停控制帧的发送选项：只等队列余量，不额外等 ACK。 */
static const cias_send_options_t k_record_send_options =
{
    .wait_ticks = pdMS_TO_TICKS(RECORD_SEND_WAIT_MS),
};

/* 清空尚未被 WS 任务取走的 PCM，队列句柄在驱动运行期保持有效。 */
static void record_queue_reset(void)
{
    /* 队列句柄存在时才执行复位。 */
    if (s_record.queue)
    {
        xQueueReset(s_record.queue);
    }
}

/* 清零本轮累计丢帧数。 */
static void record_drop_count_reset(void)
{
    portENTER_CRITICAL(&s_record_lock);
    s_record.queue_drops = 0;
    portEXIT_CRITICAL(&s_record_lock);
}

/* 清掉本轮 ACK 事务字段；调用方必须已进入临界区。 */
static void record_ack_fields_clear_locked(void)
{
    s_record.expected_cmd = RECORD_ACK_NONE;
    s_record.expected_mode = 0;
    s_record.ack_cmd = RECORD_ACK_NONE;
    s_record.ack_status = 1;
    s_record.ack_mode = 0;
}

/* 作废当前 ACK 事务。 */
static void record_ack_invalidate(void)
{
    portENTER_CRITICAL(&s_record_lock);
    record_ack_fields_clear_locked();
    portEXIT_CRITICAL(&s_record_lock);
}

/* 把录音模式以外的字段恢复成初始值；调用方必须已进入临界区。 */
static void record_context_reset_locked(void)
{
    s_record.mode = 0;
    s_record.ack_status = 1;
    s_record.ack_mode = 0;
    s_record.ack_cmd = RECORD_ACK_NONE;
    s_record.expected_cmd = RECORD_ACK_NONE;
    s_record.expected_mode = 0;
    s_record.queue_drops = 0;
    s_record.reserved = false;
    s_record.opened = false;
    s_record.recovery_required = false;
}

/* 释放初始化过程中已建出来的队列和信号量，允许传 NULL。 */
static void record_resource_free(QueueHandle_t queue, SemaphoreHandle_t ack_sem)
{
    /* 队列建出来过才释放。 */
    if (queue)
    {
        vQueueDeleteWithCaps(queue);
    }
    /* 信号量建出来过才释放。 */
    if (ack_sem)
    {
        vSemaphoreDelete(ack_sem);
    }
}

/* 建 PCM 队列和 ACK 信号量；任一失败时回收已建出来的那个。 */
static bool record_resource_create(QueueHandle_t *out_queue, SemaphoreHandle_t *out_sem)
{
    QueueHandle_t queue = xQueueCreateWithCaps(RECORD_DATA_QUEUE_LEN,
                                               sizeof(drv_us673_record_frame_t),
                                               MALLOC_CAP_SPIRAM);
    SemaphoreHandle_t ack_sem = xSemaphoreCreateBinary();

    /* 前置条件：两个资源没全建起来时，回收已建的那个并报失败。 */
    if (!queue || !ack_sem)
    {
        record_resource_free(queue, ack_sem);
        return false;
    }

    *out_queue = queue;
    *out_sem = ack_sem;
    return true;
}

/* 在临界区内读取当前录音模式。 */
static uint8_t record_mode_get(void)
{
    uint8_t mode = 0; /* 当前录音模式的同步快照 */

    portENTER_CRITICAL(&s_record_lock);
    mode = s_record.mode;
    portEXIT_CRITICAL(&s_record_lock);
    return mode;
}

/* 判断桥接、OTA、核心切换或产测是否正在占用音频通路。 */
static bool record_other_mode_active(void)
{
    /* 桥接透传或 OTA 正在运行时不能录音。 */
    if (s_bridge_active || drv_us673_is_ota_running())
    {
        return true;
    }
    /* 核心切换或产测活动期间也不能录音。 */
    return us673_transitioning() || factory_audio_active();
}

/* 判断当前会话能不能打开：资源已占用、未录音、没有在途 ACK、不需要恢复。 */
static bool record_session_can_open_locked(void)
{
    /* 前置条件：资源没占用、正在录音或还有 ACK 在途时都不能开。 */
    if (!s_record.reserved || s_record.mode != 0 || s_record.expected_cmd != RECORD_ACK_NONE)
    {
        return false;
    }
    return !s_record.recovery_required;
}

/* 判断现在能不能发布 ACK 期望；调用方必须已进入临界区。 */
static bool record_ack_can_prepare_locked(uint16_t command)
{
    /* 前置条件：会话没打开或已有 ACK 在途时，不能再发新事务。 */
    if (!s_record.opened || s_record.expected_cmd != RECORD_ACK_NONE)
    {
        return false;
    }
    /* STOP 命令，或者已经没有待恢复的旧事务时，才允许发。 */
    return command == BYLE_CODEC_SET_AUDIO_STOP_RECORD || !s_record.recovery_required;
}

/* 判断 START ACK 是否确认了本轮期望的合法录音模式；调用方必须已进入临界区。 */
static bool record_start_ack_accepted_locked(uint8_t status, uint8_t mode)
{
    /* 前置条件：状态非零或回显模式不是本轮期望时，不算成功。 */
    if (status != 0 || mode != s_record.expected_mode)
    {
        return false;
    }
    /* 只有两个合法录音模式才算真正打开了 PCM 接收。 */
    return mode == DRV_US673_RECORD_RAW_REF || mode == DRV_US673_RECORD_RAW_AEC;
}

/* 清除旧信号并原子发布本轮期望 ACK。 */
static bool record_ack_prepare(uint16_t command, uint8_t expected_mode)
{
    /* ACK 信号量仍残留旧通知时持续清空，直至无可取信号。 */
    while (xSemaphoreTake(s_record.ack_sem, 0) == pdTRUE)
    {
    }

    portENTER_CRITICAL(&s_record_lock);
    bool ready = record_ack_can_prepare_locked(command); /* 本轮事务能不能发 */

    /* 前置条件满足时发布期望命令和模式。 */
    if (ready)
    {
        s_record.ack_status = 1;
        s_record.ack_mode = 0;
        s_record.ack_cmd = RECORD_ACK_NONE;
        s_record.expected_cmd = command;
        s_record.expected_mode = expected_mode;
    }
    portEXIT_CRITICAL(&s_record_lock);
    return ready;
}

/* 超时：本轮事务仍是当前期望命令时，作废事务并要求后续恢复。 */
static void record_ack_drop_on_timeout(uint16_t command)
{
    portENTER_CRITICAL(&s_record_lock);
    /* 期望命令仍是本轮命令时，说明 ACK 没来，必须要求恢复。 */
    if (s_record.expected_cmd == command)
    {
        s_record.expected_cmd = RECORD_ACK_NONE;
        s_record.expected_mode = 0;
        s_record.ack_cmd = RECORD_ACK_NONE;
        s_record.recovery_required = true;
    }
    portEXIT_CRITICAL(&s_record_lock);
}

/* 核对刚到的 ACK：匹配时取走结果并清事务，同时报告事务是否已被作废。 */
static bool record_ack_take_result(uint16_t command, uint8_t *status, uint8_t *mode,
                                   bool *invalidated)
{
    bool matched = false; /* 收到的 ACK 是否就是本轮要等的那个 */

    portENTER_CRITICAL(&s_record_lock);
    /* 期望命令已变，说明事务被 close 或 force_idle 作废了。 */
    *invalidated = s_record.expected_cmd != command;
    matched = !*invalidated && s_record.ack_cmd == command;

    /* 匹配时把结果交给调用方，并清掉本轮事务。 */
    if (matched)
    {
        /* 调用方要状态时才复制协议状态。 */
        if (status)
        {
            *status = s_record.ack_status;
        }
        /* 调用方要模式时才复制回显模式。 */
        if (mode)
        {
            *mode = s_record.ack_mode;
        }
        s_record.expected_cmd = RECORD_ACK_NONE;
        s_record.expected_mode = 0;
        s_record.ack_cmd = RECORD_ACK_NONE;
    }
    portEXIT_CRITICAL(&s_record_lock);
    return matched;
}

/* 等待本轮 ACK，并区分成功、超时和事务被作废。 */
static record_ack_wait_result_t record_wait_ack(uint16_t command, uint32_t timeout_ms,
                                                uint8_t *status, uint8_t *mode)
{
    TickType_t start = xTaskGetTickCount();         /* ACK 等待起始节拍 */
    TickType_t timeout = pdMS_TO_TICKS(timeout_ms); /* 允许等待的节拍数 */

    for (;;)
    {
        TickType_t elapsed = xTaskGetTickCount() - start; /* 已经等了多少节拍 */

        /* 第 1 步：等到超期或等不到 ACK 信号时，作废事务并要求恢复。 */
        if (elapsed >= timeout || xSemaphoreTake(s_record.ack_sem, timeout - elapsed) != pdTRUE)
        {
            record_ack_drop_on_timeout(command);
            return RECORD_ACK_WAIT_TIMEOUT;
        }

        /* 第 2 步：信号到了就核对是不是本轮等的那条 ACK。 */
        bool invalidated = false; /* 本轮事务是否已被作废 */
        bool matched = record_ack_take_result(command, status, mode, &invalidated);

        if (matched)
        {
            return RECORD_ACK_WAIT_OK;
        }
        /* 第 3 步：事务已被作废时直接返回，不用继续空等。 */
        if (invalidated)
        {
            return RECORD_ACK_WAIT_INVALIDATED;
        }
    }
}

/* 原子关闭录音会话，并在事务不确定时记下恢复要求。 */
static void record_session_close(bool force_recovery)
{
    portENTER_CRITICAL(&s_record_lock);
    /* 还有 ACK 事务没确认，或者仍在录音，都说明协议状态不确定。 */
    bool uncertain = s_record.expected_cmd != RECORD_ACK_NONE || s_record.mode != 0;

    s_record.opened = false;
    s_record.recovery_required = s_record.recovery_required || force_recovery || uncertain;
    record_ack_fields_clear_locked();
    s_record.mode = 0;
    portEXIT_CRITICAL(&s_record_lock);

    /* ACK 信号量存在时唤醒可能正在等待的控制任务。 */
    if (s_record.ack_sem)
    {
        xSemaphoreGive(s_record.ack_sem);
    }
    record_queue_reset();
}

/* 发送 START 控制帧；入队失败时作废本轮 ACK 事务。 */
static bool record_send_start_frame(uint8_t value)
{
    /* 入队失败说明控制帧没发出去，本轮事务作废。 */
    if (!cias_send(BYLE_CODEC_SET_AUDIO_START_RECORD, DEF_FILL, 1, &value, &k_record_send_options))
    {
        record_ack_invalidate();
        return false;
    }
    return true;
}

/* 发送 STOP 控制帧；入队失败时作废本轮 ACK 事务。 */
static bool record_send_stop_frame(void)
{
    /* 入队失败说明控制帧没发出去，本轮事务作废。 */
    if (!cias_send(BYLE_CODEC_SET_AUDIO_STOP_RECORD, DEF_FILL, 0, NULL, &k_record_send_options))
    {
        record_ack_invalidate();
        return false;
    }
    return true;
}

/* 按 START ACK 的结果给出启动结论；必要时补发 STOP 收掉可能已开始的推流。 */
static esp_err_t record_start_result(record_ack_wait_result_t wait, uint8_t ack_status,
                                     uint8_t ack_mode, uint8_t value, uint32_t timeout_ms)
{
    /* 等待期间事务被作废时，启动结果不确定。 */
    if (wait == RECORD_ACK_WAIT_INVALIDATED)
    {
        return ESP_ERR_INVALID_STATE;
    }
    /* 等不到 ACK 时补发 STOP，把可能已经开始的推流停掉。 */
    if (wait == RECORD_ACK_WAIT_TIMEOUT)
    {
        (void)drv_us673_record_stop(timeout_ms);
        return ESP_ERR_TIMEOUT;
    }
    /* ACK 状态非零或回显模式不符时，启动失败。 */
    if (ack_status != 0 || ack_mode != value)
    {
        /* 状态成功但模式不符时补发 STOP，建立下一轮协议边界。 */
        if (ack_status == 0)
        {
            (void)drv_us673_record_stop(timeout_ms);
        }
        return ESP_FAIL;
    }
    return ESP_OK;
}

/* 按 STOP ACK 的结果给出停止结论。 */
static esp_err_t record_stop_result(record_ack_wait_result_t wait, uint8_t ack_status)
{
    /* 等待期间事务被作废时，停止结果不确定。 */
    if (wait == RECORD_ACK_WAIT_INVALIDATED)
    {
        return ESP_ERR_INVALID_STATE;
    }
    /* 等不到 ACK 时按超时处理。 */
    if (wait == RECORD_ACK_WAIT_TIMEOUT)
    {
        return ESP_ERR_TIMEOUT;
    }
    /* ACK 协议状态非零表示对端停止失败。 */
    if (ack_status != 0)
    {
        return ESP_FAIL;
    }
    return ESP_OK;
}

/**
 * @brief 占用声学测试资源。
 * @return ESP_OK 表示占用成功；ESP_ERR_INVALID_STATE 表示驱动未运行或存在冲突。
 */
esp_err_t drv_us673_record_reserve(void)
{
    /* 前置条件：驱动未运行或共享 TX 互斥锁不存在时不能占用。 */
    if (!us673_running() || !s_cias_res.tx_mutex)
    {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(s_cias_res.tx_mutex, portMAX_DELAY);
    portENTER_CRITICAL(&s_record_lock);
    bool already_reserved = s_record.reserved; /* 进入共享锁后的既有占用状态 */
    portEXIT_CRITICAL(&s_record_lock);

    /* 第 1 步：已经占用过或别的模式正在用音频通路时，不再占用。 */
    bool blocked = already_reserved || record_other_mode_active();

    /* 第 2 步：没有冲突时发布占用标记。 */
    if (!blocked)
    {
        portENTER_CRITICAL(&s_record_lock);
        s_record.reserved = true;
        portEXIT_CRITICAL(&s_record_lock);
    }
    xSemaphoreGive(s_cias_res.tx_mutex);

    /* 收尾：有冲突时返回状态错误。 */
    if (blocked)
    {
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

/** @brief 释放声学测试占用，保留录音队列到驱动反初始化。 */
void drv_us673_record_release(void)
{
    /* 前置条件：共享 TX 互斥锁不存在时无法安全修改占用状态。 */
    if (!s_cias_res.tx_mutex)
    {
        return;
    }
    xSemaphoreTake(s_cias_res.tx_mutex, portMAX_DELAY);
    portENTER_CRITICAL(&s_record_lock);
    s_record.reserved = false;
    portEXIT_CRITICAL(&s_record_lock);
    xSemaphoreGive(s_cias_res.tx_mutex);
}

/**
 * @brief 查询资源是否已被声学测试占用。
 * @return true 表示已被占用，false 表示未占用。
 */
bool drv_us673_record_reserved(void)
{
    bool reserved = false; /* 占用状态的同步快照 */

    portENTER_CRITICAL(&s_record_lock);
    reserved = s_record.reserved;
    portEXIT_CRITICAL(&s_record_lock);
    return reserved;
}

/**
 * @brief 打开录音会话。
 * @return ESP_OK 表示会话已打开；ESP_ERR_INVALID_STATE 表示前置状态不满足。
 */
esp_err_t drv_us673_record_open(void)
{
    /* 前置条件：驱动未运行、PCM 队列或 ACK 信号量缺失时不能打开。 */
    if (!us673_running() || !s_record.queue || !s_record.ack_sem)
    {
        return ESP_ERR_INVALID_STATE;
    }

    portENTER_CRITICAL(&s_record_lock);
    bool ready = record_session_can_open_locked(); /* 全部会话前置条件是否满足 */

    /* 前置条件满足时发布打开状态。 */
    if (ready)
    {
        s_record.opened = true;
    }
    portEXIT_CRITICAL(&s_record_lock);

    /* 前置条件不满足时拒绝打开。 */
    if (!ready)
    {
        return ESP_ERR_INVALID_STATE;
    }

    record_queue_reset();
    return ESP_OK;
}

/** @brief 关闭录音会话，作废未完成的 ACK 事务。 */
void drv_us673_record_close(void)
{
    record_session_close(false);
}

/** @brief 查询是否正在录音（收 PCM）。 */
bool us673_record_active(void)
{
    return record_mode_get() != 0;
}

/** @brief 强制回到空闲：关闭会话并要求后续恢复。 */
void us673_record_force_idle(void)
{
    record_session_close(true);
}

/** @brief 硬复位和协议恢复都成功后解除需要恢复的标记。 */
void us673_record_recovery_complete(void)
{
    portENTER_CRITICAL(&s_record_lock);
    s_record.recovery_required = false;
    portEXIT_CRITICAL(&s_record_lock);
}

/**
 * @brief 启动录音并等待 ACK。
 * @param mode 请求的协议录音模式。
 * @param timeout_ms 每次 ACK 等待的最大毫秒数。
 * @return ESP_OK 表示录音已启动；其他值表示状态、发送、ACK 或超时失败。
 */
esp_err_t drv_us673_record_start(drv_us673_record_mode_t mode, uint32_t timeout_ms)
{
    /* 前置条件：PCM 队列或 ACK 信号量缺失、已在录音时，拒绝启动。 */
    if (!s_record.queue || !s_record.ack_sem || us673_record_active())
    {
        return ESP_ERR_INVALID_STATE;
    }
    /* 前置条件：模式不是 RAW_REF 或 RAW_AEC 时，拒绝对端不认识的模式。 */
    if (mode != DRV_US673_RECORD_RAW_REF && mode != DRV_US673_RECORD_RAW_AEC)
    {
        return ESP_ERR_INVALID_STATE;
    }

    /* 第 1 步：清掉上一轮 PCM 和丢帧计数，再发布本轮 START ACK 期望。 */
    uint8_t value = (uint8_t)mode; /* CIAS 载荷里的单字节录音模式 */

    record_queue_reset();
    if (!record_ack_prepare(BYLE_CODEC_SET_AUDIO_START_RECORD, value))
    {
        return ESP_ERR_INVALID_STATE;
    }
    record_drop_count_reset();

    /* 第 2 步：发 START 控制帧。 */
    if (!record_send_start_frame(value))
    {
        return ESP_FAIL;
    }

    /* 第 3 步：等 START ACK，再按结果给结论。 */
    uint8_t ack_status = 1; /* START ACK 状态，先按失败算 */
    uint8_t ack_mode = 0;   /* START ACK 回显的模式 */
    record_ack_wait_result_t wait = record_wait_ack(BYLE_CODEC_SET_AUDIO_START_RECORD,
                                                    timeout_ms, &ack_status, &ack_mode);

    return record_start_result(wait, ack_status, ack_mode, value, timeout_ms);
}

/**
 * @brief 停止录音并等待 ACK。
 * @param timeout_ms ACK 等待的最大毫秒数。
 * @return ESP_OK 表示停止成功；其他值表示状态、发送、ACK 或超时失败。
 */
esp_err_t drv_us673_record_stop(uint32_t timeout_ms)
{
    /* 前置条件：ACK 信号量不存在时无法同步停止。 */
    if (!s_record.ack_sem)
    {
        return ESP_ERR_INVALID_STATE;
    }
    /* 前置条件：发布不了本轮 STOP ACK 期望时拒绝发送。 */
    if (!record_ack_prepare(BYLE_CODEC_SET_AUDIO_STOP_RECORD, 0))
    {
        return ESP_ERR_INVALID_STATE;
    }

    /* 第 1 步：发 STOP 控制帧。 */
    if (!record_send_stop_frame())
    {
        return ESP_FAIL;
    }

    /* 第 2 步：等 STOP ACK，再按结果给结论。 */
    uint8_t ack_status = 1; /* STOP ACK 状态，先按失败算 */
    record_ack_wait_result_t wait = record_wait_ack(BYLE_CODEC_SET_AUDIO_STOP_RECORD, timeout_ms,
                                                    &ack_status, NULL);

    return record_stop_result(wait, ack_status);
}

/**
 * @brief 取走一帧 PCM。
 * @param frame 用于接收完整 PCM 帧。
 * @param timeout_ms 队列等待的最大毫秒数。
 * @return 1 表示取到帧，0 表示参数、资源或等待失败。
 */
int drv_us673_record_recv(drv_us673_record_frame_t *frame, uint32_t timeout_ms)
{
    /* 前置条件：输出帧地址为空或 PCM 队列不存在时不能接收。 */
    if (!frame || !s_record.queue)
    {
        return 0;
    }

    BaseType_t received = xQueueReceive(s_record.queue, frame, pdMS_TO_TICKS(timeout_ms));

    /* 队列接收失败时返回 0。 */
    if (received != pdPASS)
    {
        return 0;
    }
    return 1;
}

/**
 * @brief 查询本轮累计丢帧数。
 * @return 当前会话累计丢弃的 PCM 帧数。
 */
uint32_t drv_us673_record_queue_drops(void)
{
    uint32_t drops = 0; /* 累计丢帧数的同步快照 */

    portENTER_CRITICAL(&s_record_lock);
    drops = s_record.queue_drops;
    portEXIT_CRITICAL(&s_record_lock);
    return drops;
}

/**
 * @brief 处理 START ACK。
 * @param status START ACK 协议状态，0 表示成功。
 * @param mode START ACK 回显的实际录音模式。
 * @return 无。
 */
void us673_record_on_start_ack(uint8_t status, uint8_t mode)
{
    bool notify = false; /* 是否需要唤醒 START 事务的等待者 */

    portENTER_CRITICAL(&s_record_lock);
    /* 当前唯一等待的是 START ACK 时才消费这条应答。 */
    if (s_record.expected_cmd == BYLE_CODEC_SET_AUDIO_START_RECORD)
    {
        s_record.ack_cmd = BYLE_CODEC_SET_AUDIO_START_RECORD;
        s_record.ack_status = status;
        s_record.ack_mode = mode;
        /* 状态成功且模式是期望的合法值时，开始收 PCM。 */
        if (record_start_ack_accepted_locked(status, mode))
        {
            s_record.mode = mode;
        }
        notify = true;
    }
    portEXIT_CRITICAL(&s_record_lock);

    /* 已消费这条 START ACK 时唤醒同步等待者。 */
    if (notify)
    {
        xSemaphoreGive(s_record.ack_sem);
    }
}

/**
 * @brief 处理 STOP ACK。
 * @param status STOP ACK 协议状态，0 表示成功。
 * @return 无。
 */
void us673_record_on_stop_ack(uint8_t status)
{
    bool notify = false; /* 是否需要唤醒 STOP 事务的等待者 */

    portENTER_CRITICAL(&s_record_lock);
    /* 当前唯一等待的是 STOP ACK 时才消费这条应答。 */
    if (s_record.expected_cmd == BYLE_CODEC_SET_AUDIO_STOP_RECORD)
    {
        s_record.ack_cmd = BYLE_CODEC_SET_AUDIO_STOP_RECORD;
        s_record.ack_status = status;
        s_record.ack_mode = 0;
        /* 状态成功时停止收 PCM，并解除旧 START 事务的隔离。 */
        if (status == 0)
        {
            s_record.mode = 0;
            s_record.recovery_required = false;
        }
        notify = true;
    }
    portEXIT_CRITICAL(&s_record_lock);

    /* 已消费这条 STOP ACK 时唤醒同步等待者。 */
    if (notify)
    {
        xSemaphoreGive(s_record.ack_sem);
    }
}

/**
 * @brief 收一帧 PCM 并投进队列。
 * @param sequence CIAS fill_data 携带的连续帧序号。
 * @param data PCM 负载。
 * @param len PCM 负载字节数。
 * @return 无。
 */
void us673_record_on_pcm(uint32_t sequence, const uint8_t *data, uint16_t len)
{
    /* 前置条件：没收 PCM、负载地址为空或负载长度不是固定帧长时丢弃。 */
    if (!us673_record_active() || !data || len != DRV_US673_RECORD_FRAME_BYTES)
    {
        return;
    }

    drv_us673_record_frame_t frame =
    {
        .sequence = sequence,
    };
    memcpy(frame.data, data, len);

    /* 队列已满导致零等待投递失败时，记一次丢帧。 */
    if (xQueueSend(s_record.queue, &frame, 0) != pdPASS)
    {
        portENTER_CRITICAL(&s_record_lock);
        s_record.queue_drops++;
        portEXIT_CRITICAL(&s_record_lock);
    }
}

/** @brief 在 CIAS RX 任务删除后释放队列和信号量。 */
void us673_record_deinit(void)
{
    QueueHandle_t queue = s_record.queue;         /* 待释放的 PCM 队列句柄快照 */
    SemaphoreHandle_t ack_sem = s_record.ack_sem; /* 待释放的 ACK 信号量句柄快照 */

    portENTER_CRITICAL(&s_record_lock);
    s_record.queue = NULL;
    s_record.ack_sem = NULL;
    record_context_reset_locked();
    portEXIT_CRITICAL(&s_record_lock);

    record_resource_free(queue, ack_sem);
}

/**
 * @brief 创建录音队列和 ACK 信号量，必须先于 CIAS RX 任务调用。
 * @return ESP_OK 表示成功；ESP_ERR_INVALID_STATE 表示资源状态不完整；
 *         ESP_ERR_NO_MEM 表示分配失败。
 */
esp_err_t us673_record_init(void)
{
    QueueHandle_t queue = NULL;       /* 新建的 PCM 帧队列句柄 */
    SemaphoreHandle_t ack_sem = NULL; /* 新建的启停 ACK 二值信号量 */

    /* 前置条件：两个同步资源都在时，视为重复初始化成功。 */
    if (s_record.queue && s_record.ack_sem)
    {
        return ESP_OK;
    }
    /* 前置条件：只有一个存在时，资源状态不完整。 */
    if (s_record.queue || s_record.ack_sem)
    {
        return ESP_ERR_INVALID_STATE;
    }

    /* 第 1 步：建队列和信号量，任一失败就回收。 */
    if (!record_resource_create(&queue, &ack_sem))
    {
        return ESP_ERR_NO_MEM;
    }

    /* 第 2 步：发布句柄，并把上下文恢复成初始值。 */
    portENTER_CRITICAL(&s_record_lock);
    s_record.queue = queue;
    s_record.ack_sem = ack_sem;
    record_context_reset_locked();
    portEXIT_CRITICAL(&s_record_lock);
    return ESP_OK;
}
