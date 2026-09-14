/* US673 声学测试录音数据面：独占12帧PCM队列和启停ACK。
 * 服务控制任务调用 reserve/open/start/stop/close；CIAS RX 任务只调用 on_* 回调。
 * queue/ack_sem 在驱动运行期保持稳定，仅在 RX 任务退出后由内部 deinit 释放。 */
#include "drv_us673.h"

#include <string.h>

#include "freertos/idf_additions.h"
#include "esp_heap_caps.h"

#define RECORD_DATA_QUEUE_LEN 12
#define RECORD_ACK_NONE       0

/* 保护录音模式、ACK事务及统计字段的轻量临界区锁。 */
static portMUX_TYPE s_record_lock = portMUX_INITIALIZER_UNLOCKED;

/* 录音数据面运行期上下文；RTOS对象在RX任务存活期间不换址。 */
static struct
{
    QueueHandle_t queue;           /* 12个定长帧的PSRAM队列，驱动运行期地址稳定 */
    SemaphoreHandle_t ack_sem;     /* 0x011A/0x011B 共用ACK通知，驱动运行期地址稳定 */
    uint8_t mode;                  /* 0=不接收PCM，1/2=当前协议录音模式 */
    uint8_t ack_status;            /* 当前事务ACK的协议状态，0表示成功 */
    uint8_t ack_mode;              /* 当前START事务ACK回显的实际模式 */
    uint16_t ack_cmd;              /* 已收到且属于当前事务的ACK命令字 */
    uint16_t expected_cmd;         /* 当前唯一等待的ACK命令字，0表示事务已失效 */
    uint8_t expected_mode;         /* START事务请求模式，用于拒绝错误模式ACK */
    uint32_t queue_drops;          /* RX因队列满主动丢弃的累计帧数 */
    bool reserved;                 /* 声学测试对US673的跨模块独占标记 */
    bool opened;                   /* 替代旧“资源存在即已open”的会话边界 */
    bool recovery_required;        /* 未确认事务被中断后，须硬复位或STOP屏障才能重开 */
} s_record;

/* ACK等待结果，用于区分成功、超时和事务被主动作废。 */
typedef enum
{
    RECORD_ACK_WAIT_OK = 0,       /* 收到且匹配当前命令与模式的ACK */
    RECORD_ACK_WAIT_TIMEOUT,      /* 超时并锁存recovery_required，需STOP或硬复位建立协议屏障 */
    RECORD_ACK_WAIT_INVALIDATED,  /* close/force_idle主动取消了等待中的事务 */
} record_ack_wait_result_t;

/* 功能：清空尚未被WS任务取走的PCM，队列句柄在驱动运行期保持有效。
 * 参数：无。
 * 返回：无。 */
static void record_queue_reset(void)
{
    /* 队列句柄存在时才执行复位。 */
    if (s_record.queue)
    {
        xQueueReset(s_record.queue);
    }
}

/* 功能：在RX任务启动前一次性创建录音同步资源，避免运行期替换句柄。
 * 参数：无。
 * 返回：ESP_OK表示初始化成功，其他值表示资源状态异常或分配失败。 */
esp_err_t us673_record_init(void)
{
    /* PCM队列已存在且ACK信号量也已存在时视为重复初始化成功。 */
    if (s_record.queue && s_record.ack_sem)
    {
        return ESP_OK;
    }
    /* PCM队列已存在或ACK信号量已存在时表示资源状态不完整。 */
    if (s_record.queue || s_record.ack_sem)
    {
        return ESP_ERR_INVALID_STATE;
    }

    /* 新建的PCM帧队列句柄，成功后发布到录音上下文。 */
    QueueHandle_t queue = xQueueCreateWithCaps(RECORD_DATA_QUEUE_LEN,
                                               sizeof(drv_us673_record_frame_t),
                                               MALLOC_CAP_SPIRAM);
    /* 新建的启停ACK二值信号量，成功后发布到录音上下文。 */
    SemaphoreHandle_t ack_sem = xSemaphoreCreateBinary();
    /* PCM队列创建失败或ACK信号量创建失败时回收已分配资源。 */
    if (!queue || !ack_sem)
    {
        /* PCM队列已成功创建时才释放队列。 */
        if (queue)
        {
            vQueueDeleteWithCaps(queue);
        }
        /* ACK信号量已成功创建时才释放信号量。 */
        if (ack_sem)
        {
            vSemaphoreDelete(ack_sem);
        }
        return ESP_ERR_NO_MEM;
    }

    portENTER_CRITICAL(&s_record_lock);
    s_record.queue = queue;
    s_record.ack_sem = ack_sem;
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
    portEXIT_CRITICAL(&s_record_lock);
    return ESP_OK;
}

/* 功能：在CIAS RX任务删除后释放录音模块的稳定句柄并清空状态。
 * 参数：无。
 * 返回：无。 */
void us673_record_deinit(void)
{
    /* 待释放的PCM队列句柄快照。 */
    QueueHandle_t queue = s_record.queue;
    /* 待释放的ACK信号量句柄快照。 */
    SemaphoreHandle_t ack_sem = s_record.ack_sem;

    portENTER_CRITICAL(&s_record_lock);
    s_record.queue = NULL;
    s_record.ack_sem = NULL;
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
    portEXIT_CRITICAL(&s_record_lock);

    /* PCM队列句柄有效时释放队列。 */
    if (queue)
    {
        vQueueDeleteWithCaps(queue);
    }
    /* ACK信号量句柄有效时释放信号量。 */
    if (ack_sem)
    {
        vSemaphoreDelete(ack_sem);
    }
}

/* 功能：在临界区内读取当前录音模式快照。
 * 参数：无。
 * 返回：0表示未录音，其他值表示当前协议录音模式。 */
static uint8_t record_mode_get(void)
{
    portENTER_CRITICAL(&s_record_lock);
    /* 当前录音模式的同步快照。 */
    uint8_t mode = s_record.mode;
    portEXIT_CRITICAL(&s_record_lock);
    return mode;
}

/* 功能：作废当前ACK事务，并按调用方要求关闭PCM门或唤醒等待者。
 * 参数：close_mode表示是否同时关闭PCM接收门。
 * 参数：wake_waiter表示是否唤醒当前ACK等待者。
 * 返回：无。 */
static void record_ack_invalidate(bool close_mode, bool wake_waiter)
{
    portENTER_CRITICAL(&s_record_lock);
    s_record.expected_cmd = RECORD_ACK_NONE;
    s_record.expected_mode = 0;
    s_record.ack_cmd = RECORD_ACK_NONE;
    s_record.ack_status = 1;
    s_record.ack_mode = 0;
    /* 调用方要求关闭PCM门时清零录音模式。 */
    if (close_mode)
    {
        s_record.mode = 0;
    }
    portEXIT_CRITICAL(&s_record_lock);

    /* 调用方要求唤醒且ACK信号量存在时发布通知。 */
    if (wake_waiter && s_record.ack_sem)
    {
        xSemaphoreGive(s_record.ack_sem);
    }
}

/* 功能：原子关闭录音会话，并在事务不确定时锁存恢复要求。
 * 参数：force_recovery表示是否无条件要求后续执行协议恢复。
 * 返回：无。 */
static void record_session_close(bool force_recovery)
{
    portENTER_CRITICAL(&s_record_lock);
    /* 未完成ACK事务或仍在录音表示协议状态不确定。 */
    bool uncertain = s_record.expected_cmd != RECORD_ACK_NONE || s_record.mode != 0;
    s_record.opened = false;
    s_record.recovery_required = s_record.recovery_required || force_recovery || uncertain;
    s_record.expected_cmd = RECORD_ACK_NONE;
    s_record.expected_mode = 0;
    s_record.ack_cmd = RECORD_ACK_NONE;
    s_record.ack_status = 1;
    s_record.ack_mode = 0;
    s_record.mode = 0;
    portEXIT_CRITICAL(&s_record_lock);

    /* ACK信号量存在时唤醒可能正在等待的控制任务。 */
    if (s_record.ack_sem)
    {
        xSemaphoreGive(s_record.ack_sem);
    }
    record_queue_reset();
}

/* 功能：在共享TX锁内占用声学测试资源，阻止OTA、桥接和产测并发进入。
 * 参数：无。
 * 返回：ESP_OK表示占用成功，ESP_ERR_INVALID_STATE表示资源不可用或存在冲突。 */
esp_err_t drv_us673_record_reserve(void)
{
    /* 驱动未运行或共享TX互斥锁不存在时不能占用录音资源。 */
    if (!us673_running() || !s_cias_res.tx_mutex)
    {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(s_cias_res.tx_mutex, portMAX_DELAY);
    portENTER_CRITICAL(&s_record_lock);
    /* 进入共享锁后的既有占用状态快照。 */
    bool already_reserved = s_record.reserved;
    portEXIT_CRITICAL(&s_record_lock);
    /* 已被占用、桥接活动、OTA运行、核心切换或产测活动任一成立时禁止占用。 */
    bool blocked = already_reserved || s_bridge_active || drv_us673_is_ota_running() ||
                   us673_transitioning() || factory_audio_active();
    /* 没有任何互斥模式阻塞时发布声学测试占用标记。 */
    if (!blocked)
    {
        portENTER_CRITICAL(&s_record_lock);
        s_record.reserved = true;
        portEXIT_CRITICAL(&s_record_lock);
    }
    xSemaphoreGive(s_cias_res.tx_mutex);

    /* 任一互斥模式阻塞时返回状态错误。 */
    if (blocked)
    {
        return ESP_ERR_INVALID_STATE;
    }

    return ESP_OK;
}

/* 功能：释放声学测试的跨模块占用，保留录音队列至驱动反初始化。
 * 参数：无。
 * 返回：无。 */
void drv_us673_record_release(void)
{
    /* 共享TX互斥锁不存在时无法安全修改占用状态。 */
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

/* 功能：读取声学测试跨模块占用的同步快照。
 * 参数：无。
 * 返回：true表示资源已被声学测试占用，false表示未占用。 */
bool drv_us673_record_reserved(void)
{
    portENTER_CRITICAL(&s_record_lock);
    /* 声学测试资源占用状态的同步快照。 */
    bool reserved = s_record.reserved;
    portEXIT_CRITICAL(&s_record_lock);
    return reserved;
}

/* 功能：打开一轮录音会话，并拒绝尚未经过协议屏障恢复的旧事务。
 * 参数：无。
 * 返回：ESP_OK表示会话已打开，ESP_ERR_INVALID_STATE表示前置状态不满足。 */
esp_err_t drv_us673_record_open(void)
{
    /* 驱动未运行、PCM队列缺失或ACK信号量缺失时不能打开会话。 */
    if (!us673_running() || !s_record.queue || !s_record.ack_sem)
    {
        return ESP_ERR_INVALID_STATE;
    }
    portENTER_CRITICAL(&s_record_lock);
    /* 已占用资源、当前未录音、没有待确认命令且无需恢复时允许打开会话。 */
    bool ready = s_record.reserved && s_record.mode == 0 &&
                 s_record.expected_cmd == RECORD_ACK_NONE && !s_record.recovery_required;
    /* 全部会话前置条件满足时发布打开状态。 */
    if (ready)
    {
        s_record.opened = true;
    }
    portEXIT_CRITICAL(&s_record_lock);
    /* 任一会话前置条件不满足时拒绝打开。 */
    if (!ready)
    {
        return ESP_ERR_INVALID_STATE;
    }
    record_queue_reset();
    return ESP_OK;
}

/* 功能：关闭PCM门并作废未完成ACK事务，保留稳定队列资源。
 * 参数：无。
 * 返回：无。 */
void drv_us673_record_close(void)
{
    record_session_close(false);
}

/* 功能：读取同步后的录音活动状态，供CIAS RX热路径过滤PCM帧。
 * 参数：无。
 * 返回：true表示PCM接收门已开启，false表示未开启。 */
bool us673_record_active(void)
{
    return record_mode_get() != 0;
}

/* 功能：进入强制复位边界，关闭会话并锁存恢复要求但不发送CIAS命令。
 * 参数：无。
 * 返回：无。 */
void us673_record_force_idle(void)
{
    record_session_close(true);
}

/* 功能：在硬复位和协议恢复均成功后解除旧ACK隔离。
 * 参数：无。
 * 返回：无。 */
void us673_record_recovery_complete(void)
{
    portENTER_CRITICAL(&s_record_lock);
    s_record.recovery_required = false;
    portEXIT_CRITICAL(&s_record_lock);
}

/* 功能：清除旧信号并原子发布本轮期望ACK。
 * 参数：command表示本轮等待的CIAS ACK命令字。
 * 参数：expected_mode表示START事务期望回显的录音模式。
 * 返回：true表示事务准备成功，false表示会话或恢复状态不允许发送。 */
static bool record_ack_prepare(uint16_t command, uint8_t expected_mode)
{
    /* ACK信号量仍残留旧通知时持续清空，直至无可取信号。 */
    while (xSemaphoreTake(s_record.ack_sem, 0) == pdTRUE)
    {
    }
    portENTER_CRITICAL(&s_record_lock);
    /* 会话已打开、无其他ACK在途，且STOP命令或无需恢复时允许准备事务。 */
    bool ready = s_record.opened && s_record.expected_cmd == RECORD_ACK_NONE &&
                 (command == BYLE_CODEC_SET_AUDIO_STOP_RECORD || !s_record.recovery_required);
    /* 全部事务前置条件满足时发布期望命令和模式。 */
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

/* 功能：等待当前ACK事务完成，并区分超时与外部作废。
 * 参数：command表示本轮等待的CIAS ACK命令字。
 * 参数：timeout_ms表示最大等待毫秒数。
 * 参数：status用于输出ACK协议状态，允许为空。
 * 参数：mode用于输出START ACK回显模式，允许为空。
 * 返回：ACK匹配、等待超时或事务被作废三种结果之一。 */
static record_ack_wait_result_t record_wait_ack(uint16_t command, uint32_t timeout_ms,
                                                uint8_t *status, uint8_t *mode)
{
    /* ACK等待起始时刻。 */
    TickType_t start = xTaskGetTickCount();
    /* ACK允许等待的系统节拍数。 */
    TickType_t timeout = pdMS_TO_TICKS(timeout_ms);
    while (1)
    {
        /* 当前事务已经等待的系统节拍数。 */
        TickType_t elapsed = xTaskGetTickCount() - start;
        /* 已达到超时期限或剩余期限内未取得ACK信号时锁存恢复要求。 */
        if (elapsed >= timeout ||
            xSemaphoreTake(s_record.ack_sem, timeout - elapsed) != pdTRUE)
        {
            portENTER_CRITICAL(&s_record_lock);
            /* 当前期望命令仍属于本事务时才作废事务并要求恢复。 */
            if (s_record.expected_cmd == command)
            {
                s_record.expected_cmd = RECORD_ACK_NONE;
                s_record.expected_mode = 0;
                s_record.ack_cmd = RECORD_ACK_NONE;
                s_record.recovery_required = true;
            }
            portEXIT_CRITICAL(&s_record_lock);
            return RECORD_ACK_WAIT_TIMEOUT;
        }

        portENTER_CRITICAL(&s_record_lock);
        /* 当前期望命令已变化时表示事务被close或force_idle作废。 */
        bool invalidated = s_record.expected_cmd != command;
        /* 事务未作废且收到的ACK命令匹配时表示本轮完成。 */
        bool matched = !invalidated && s_record.ack_cmd == command;
        /* ACK与当前事务匹配时复制结果并清除事务字段。 */
        if (matched)
        {
            /* 调用方提供状态输出地址时复制ACK协议状态。 */
            if (status)
            {
                *status = s_record.ack_status;
            }
            /* 调用方提供模式输出地址时复制ACK回显模式。 */
            if (mode)
            {
                *mode = s_record.ack_mode;
            }
            s_record.expected_cmd = RECORD_ACK_NONE;
            s_record.expected_mode = 0;
            s_record.ack_cmd = RECORD_ACK_NONE;
        }
        portEXIT_CRITICAL(&s_record_lock);
        /* 已匹配当前ACK时返回成功结果。 */
        if (matched)
        {
            return RECORD_ACK_WAIT_OK;
        }
        /* 当前事务已被外部作废时返回失效结果。 */
        if (invalidated)
        {
            return RECORD_ACK_WAIT_INVALIDATED;
        }
    }
}

/* 功能：发送0x011A并同步核对ACK，异常时按原策略补发STOP或返回错误。
 * 参数：mode表示请求的协议录音模式。
 * 参数：timeout_ms表示每次ACK等待的最大毫秒数。
 * 返回：ESP_OK表示录音启动成功，其他值表示状态、发送、ACK或超时失败。 */
esp_err_t drv_us673_record_start(drv_us673_record_mode_t mode, uint32_t timeout_ms)
{
    /* PCM队列缺失、ACK信号量缺失、录音已活动或模式不是RAW_REF/RAW_AEC时拒绝启动。 */
    if (!s_record.queue || !s_record.ack_sem || us673_record_active() ||
        (mode != DRV_US673_RECORD_RAW_REF && mode != DRV_US673_RECORD_RAW_AEC))
    {
        return ESP_ERR_INVALID_STATE;
    }
    record_queue_reset();
    /* 转换为CIAS载荷使用的单字节录音模式。 */
    uint8_t value = (uint8_t)mode;
    /* 当前会话无法发布START ACK期望时拒绝发送。 */
    if (!record_ack_prepare(BYLE_CODEC_SET_AUDIO_START_RECORD, value))
    {
        return ESP_ERR_INVALID_STATE;
    }
    portENTER_CRITICAL(&s_record_lock);
    s_record.queue_drops = 0;
    portEXIT_CRITICAL(&s_record_lock);

    /* START控制帧的队列等待选项。 */
    cias_send_options_t options =
    {
        .wait_ticks = pdMS_TO_TICKS(100),
    };
    /* START控制帧未能入发送队列时作废本轮ACK事务。 */
    if (!cias_send(BYLE_CODEC_SET_AUDIO_START_RECORD, DEF_FILL, 1, &value, &options))
    {
        record_ack_invalidate(false, false);
        return ESP_FAIL;
    }

    /* START ACK返回的协议状态，默认按失败处理。 */
    uint8_t ack_status = 1;
    /* START ACK返回的实际录音模式。 */
    uint8_t ack_mode = 0;
    /* START ACK同步等待结果。 */
    record_ack_wait_result_t wait = record_wait_ack(BYLE_CODEC_SET_AUDIO_START_RECORD,
                                                    timeout_ms, &ack_status, &ack_mode);
    /* 等待期间事务被外部作废时返回状态错误。 */
    if (wait == RECORD_ACK_WAIT_INVALIDATED)
    {
        return ESP_ERR_INVALID_STATE;
    }
    /* START ACK等待超时时同步STOP，收口可能已开始的推流。 */
    if (wait == RECORD_ACK_WAIT_TIMEOUT)
    {
        (void)drv_us673_record_stop(timeout_ms);
        return ESP_ERR_TIMEOUT;
    }
    /* ACK状态失败或回显模式不等于请求模式时判定启动失败。 */
    if (ack_status != 0 || ack_mode != value)
    {
        /* ACK状态成功但模式不符时补发STOP建立下一轮协议边界。 */
        if (ack_status == 0)
        {
            (void)drv_us673_record_stop(timeout_ms);
        }
        return ESP_FAIL;
    }
    return ESP_OK;
}

/* 功能：发送空负载0x011B并同步等待ACK，成功后关闭录音模式。
 * 参数：timeout_ms表示ACK等待的最大毫秒数。
 * 返回：ESP_OK表示停止成功，其他值表示状态、发送、ACK或超时失败。 */
esp_err_t drv_us673_record_stop(uint32_t timeout_ms)
{
    /* ACK信号量不存在时无法执行同步停止。 */
    if (!s_record.ack_sem)
    {
        return ESP_ERR_INVALID_STATE;
    }
    /* 当前会话无法发布STOP ACK期望时拒绝发送。 */
    if (!record_ack_prepare(BYLE_CODEC_SET_AUDIO_STOP_RECORD, 0))
    {
        return ESP_ERR_INVALID_STATE;
    }
    /* STOP控制帧的队列等待选项。 */
    cias_send_options_t options =
    {
        .wait_ticks = pdMS_TO_TICKS(100),
    };
    /* STOP控制帧未能入发送队列时作废本轮ACK事务。 */
    if (!cias_send(BYLE_CODEC_SET_AUDIO_STOP_RECORD, DEF_FILL, 0, NULL, &options))
    {
        record_ack_invalidate(false, false);
        return ESP_FAIL;
    }

    /* STOP ACK返回的协议状态，默认按失败处理。 */
    uint8_t ack_status = 1;
    /* STOP ACK同步等待结果。 */
    record_ack_wait_result_t wait = record_wait_ack(BYLE_CODEC_SET_AUDIO_STOP_RECORD,
                                                    timeout_ms, &ack_status, NULL);
    /* 等待期间事务被外部作废时返回状态错误。 */
    if (wait == RECORD_ACK_WAIT_INVALIDATED)
    {
        return ESP_ERR_INVALID_STATE;
    }
    /* STOP ACK等待超时时返回超时错误。 */
    if (wait == RECORD_ACK_WAIT_TIMEOUT)
    {
        return ESP_ERR_TIMEOUT;
    }
    /* STOP ACK协议状态非零时返回失败。 */
    if (ack_status != 0)
    {
        return ESP_FAIL;
    }

    return ESP_OK;
}

/* 功能：供WS录音任务在稳定PCM队列中阻塞接收一帧。
 * 参数：frame用于接收完整PCM帧。
 * 参数：timeout_ms表示队列等待的最大毫秒数。
 * 返回：1表示成功取得帧，0表示参数、资源或等待失败。 */
int drv_us673_record_recv(drv_us673_record_frame_t *frame, uint32_t timeout_ms)
{
    /* 输出帧地址为空或PCM队列不存在时不能接收。 */
    if (!frame || !s_record.queue)
    {
        return 0;
    }
    /* 是否在期限内成功取得PCM帧。 */
    BaseType_t received = xQueueReceive(s_record.queue, frame, pdMS_TO_TICKS(timeout_ms));

    /* 队列接收失败时返回0。 */
    if (received != pdPASS)
    {
        return 0;
    }

    return 1;
}

/* 功能：读取本轮录音因消费者背压造成的累计丢帧数。
 * 参数：无。
 * 返回：当前会话累计丢弃的PCM帧数。 */
uint32_t drv_us673_record_queue_drops(void)
{
    portENTER_CRITICAL(&s_record_lock);
    /* PCM队列累计丢帧数的同步快照。 */
    uint32_t drops = s_record.queue_drops;
    portEXIT_CRITICAL(&s_record_lock);
    return drops;
}

/* 功能：由CIAS RX处理START ACK，在事务匹配时保存结果并开启PCM门。
 * 参数：status表示START ACK协议状态，0表示成功。
 * 参数：mode表示START ACK回显的实际录音模式。
 * 返回：无。 */
void us673_record_on_start_ack(uint8_t status, uint8_t mode)
{
    /* 是否需要唤醒START事务等待者。 */
    bool notify = false;
    portENTER_CRITICAL(&s_record_lock);
    /* 当前唯一等待命令为START ACK时才消费该应答。 */
    if (s_record.expected_cmd == BYLE_CODEC_SET_AUDIO_START_RECORD)
    {
        s_record.ack_cmd = BYLE_CODEC_SET_AUDIO_START_RECORD;
        s_record.ack_status = status;
        s_record.ack_mode = mode;
        /* ACK状态成功、模式匹配本轮期望且模式属于两个合法值时开启PCM门。 */
        if (status == 0 && mode == s_record.expected_mode &&
            (mode == DRV_US673_RECORD_RAW_REF || mode == DRV_US673_RECORD_RAW_AEC))
        {
            s_record.mode = mode;
        }
        notify = true;
    }
    portEXIT_CRITICAL(&s_record_lock);
    /* 已消费当前START ACK时唤醒同步等待者。 */
    if (notify)
    {
        xSemaphoreGive(s_record.ack_sem);
    }
}

/* 功能：由CIAS RX处理STOP ACK，在事务匹配时保存结果并关闭PCM门。
 * 参数：status表示STOP ACK协议状态，0表示成功。
 * 返回：无。 */
void us673_record_on_stop_ack(uint8_t status)
{
    /* 是否需要唤醒STOP事务等待者。 */
    bool notify = false;
    portENTER_CRITICAL(&s_record_lock);
    /* 当前唯一等待命令为STOP ACK时才消费该应答。 */
    if (s_record.expected_cmd == BYLE_CODEC_SET_AUDIO_STOP_RECORD)
    {
        s_record.ack_cmd = BYLE_CODEC_SET_AUDIO_STOP_RECORD;
        s_record.ack_status = status;
        s_record.ack_mode = 0;
        /* STOP ACK状态成功时关闭PCM门并解除旧START事务隔离。 */
        if (status == 0)
        {
            s_record.mode = 0;
            s_record.recovery_required = false;
        }
        notify = true;
    }
    portEXIT_CRITICAL(&s_record_lock);
    /* 已消费当前STOP ACK时唤醒同步等待者。 */
    if (notify)
    {
        xSemaphoreGive(s_record.ack_sem);
    }
}

/* 功能：由CIAS RX非阻塞接收0x0123 PCM帧并投递到稳定队列。
 * 参数：sequence表示CIAS fill_data携带的连续帧序号。
 * 参数：data指向PCM负载。
 * 参数：len表示PCM负载字节数。
 * 返回：无。 */
void us673_record_on_pcm(uint32_t sequence, const uint8_t *data, uint16_t len)
{
    /* 录音门未开启、负载地址为空或负载长度不是固定帧长时丢弃输入。 */
    if (!us673_record_active() || !data || len != DRV_US673_RECORD_FRAME_BYTES)
    {
        return;
    }
    /* 待投递到稳定队列的完整PCM帧。 */
    drv_us673_record_frame_t frame =
    {
        .sequence = sequence,
    };
    memcpy(frame.data, data, len);
    /* PCM队列已满导致零等待投递失败时累计丢帧数。 */
    if (xQueueSend(s_record.queue, &frame, 0) != pdPASS)
    {
        portENTER_CRITICAL(&s_record_lock);
        s_record.queue_drops++;
        portEXIT_CRITICAL(&s_record_lock);
    }
}
