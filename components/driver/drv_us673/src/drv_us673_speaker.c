/*
 * US673 扬声器控制。
 *
 * 本模块独占 0x0119 静音事务：SET 与 GET 共用同一个命令字，串行等 US673 回当前静音
 * 标记，业务层因此不需要再存一份硬件状态。
 */
#include "drv_us673.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "joyinside_log.h"

/* 扬声器静音命令等应答的上限，单位毫秒。 */
#define SPEAKER_MUTE_TIMEOUT_MS   500
/* 0x0119 的查询操作值；0 和 1 分别留给解除静音与静音。 */
#define SPEAKER_MUTE_QUERY        2

/* 日志标签。 */
static const char *TAG = "us673_speaker";

/* 扬声器静音事务的唯一运行状态。 */
static struct
{
    SemaphoreHandle_t lock;       /* 串行化 SET/GET 请求 */
    SemaphoreHandle_t done;       /* 通知当前请求已收到应答 */
    StaticSemaphore_t lock_buf;   /* 静音事务锁的静态存储 */
    StaticSemaphore_t done_buf;   /* 应答信号量的静态存储 */
    volatile bool waiting;        /* 当前是否存在等应答的请求 */
    volatile bool response_valid; /* 最近应答是否带合法的 0/1 标记 */
    volatile bool muted;          /* US673 最近确认的实际静音状态 */
    volatile bool shutting_down;  /* 关闭期间不再接新事务 */
    uint32_t active_requests;     /* 已进入事务函数还没退出的调用数量 */
    portMUX_TYPE lifecycle_mux;   /* 保护关闭标志和活动调用计数 */
} s_speaker =
{
    .lifecycle_mux = portMUX_INITIALIZER_UNLOCKED,
};

/* 登记一次扬声器事务，让 deinit 等到本次调用退出后再删同步对象。 */
static bool speaker_request_enter(void)
{
    taskENTER_CRITICAL(&s_speaker.lifecycle_mux);
    bool accepted = !s_speaker.shutting_down && s_speaker.lock && s_speaker.done; /* 当前是否允许进入事务 */
    /* 同步对象可用且模块没在关闭时，记一笔活动调用。 */
    if (accepted)
    {
        s_speaker.active_requests++;
    }
    taskEXIT_CRITICAL(&s_speaker.lifecycle_mux);
    return accepted;
}

/* 注销一次已登记的扬声器事务。 */
static void speaker_request_leave(void)
{
    taskENTER_CRITICAL(&s_speaker.lifecycle_mux);
    /* 计数非零才减，避免异常路径把计数减成负数。 */
    if (s_speaker.active_requests > 0U)
    {
        s_speaker.active_requests--;
    }
    taskEXIT_CRITICAL(&s_speaker.lifecycle_mux);
}

/* 读关闭标志；读的时候进临界区，避免和 deinit 抢。 */
static bool speaker_is_shutting_down(void)
{
    taskENTER_CRITICAL(&s_speaker.lifecycle_mux);
    bool shutting_down = s_speaker.shutting_down; /* 等锁期间模块是否已进入关闭阶段 */
    taskEXIT_CRITICAL(&s_speaker.lifecycle_mux);
    return shutting_down;
}

/* 等 US673 回 0x0119 应答，最多等 500 毫秒。 */
static bool speaker_wait_response(void)
{
    /* 通知没等到，或通知带来的应答值非法，都算失败。 */
    if (xSemaphoreTake(s_speaker.done, pdMS_TO_TICKS(SPEAKER_MUTE_TIMEOUT_MS)) != pdTRUE)
    {
        return false;
    }
    return s_speaker.response_valid;
}

/* 持锁执行一次 0x0119 事务：发命令、等应答，需要时交出实际静音标记。 */
static esp_err_t speaker_run_transaction(uint8_t operation, bool *muted)
{
    /* 等锁期间模块可能已经开始关闭，这时不再发新请求。 */
    if (speaker_is_shutting_down())
    {
        return ESP_ERR_INVALID_STATE;
    }

    /* 清掉上一轮遗留的通知，再登记本轮等待。 */
    (void)xSemaphoreTake(s_speaker.done, 0);
    s_speaker.waiting = true;
    s_speaker.response_valid = false;

    /* 命令没排进 CIAS 队列时，本次事务直接失败。 */
    if (!cias_send(BYLE_CODEC_SET_VOLUME_MUTE_STATE, DEF_FILL, 1, &operation, NULL))
    {
        s_speaker.waiting = false;
        return ESP_FAIL;
    }

    /* 超时或应答值非法时，不能把目标值当成已生效的状态。 */
    if (!speaker_wait_response())
    {
        s_speaker.waiting = false;
        joyinside_log_warn(TAG, "0x0119 response timeout or invalid");
        return ESP_ERR_TIMEOUT;
    }

    /* 调用方要实际状态时，给出 US673 已确认的静音标记。 */
    if (muted)
    {
        *muted = s_speaker.muted;
    }
    return ESP_OK;
}

/* 发一次 0x0119 请求并等应答，进出都成对登记与注销事务。 */
static esp_err_t speaker_mute_request(uint8_t operation, bool *muted)
{
    /* 驱动没运行或模块正在关闭时，不接受新请求。 */
    if (!us673_running() || !speaker_request_enter())
    {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(s_speaker.lock, portMAX_DELAY);
    esp_err_t err = speaker_run_transaction(operation, muted); /* 本次事务的结果 */
    xSemaphoreGive(s_speaker.lock);
    speaker_request_leave();
    return err;
}

/* 唤醒正在等应答的请求，让它尽快退出。 */
static void speaker_wake_waiting_request(void)
{
    /* 应答信号量还在时才需要给通知。 */
    if (s_speaker.done)
    {
        xSemaphoreGive(s_speaker.done);
    }
}

/* 等所有已登记的调用退出，避免删同步对象时还有人在用。 */
static void speaker_wait_requests_leave(void)
{
    while (1)
    {
        taskENTER_CRITICAL(&s_speaker.lifecycle_mux);
        bool idle = s_speaker.active_requests == 0U; /* 现在是否已经没有存量事务 */
        taskEXIT_CRITICAL(&s_speaker.lifecycle_mux);

        /* 全部调用都退出了就结束等待。 */
        if (idle)
        {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }
}

/* 删除两个同步对象并清空句柄。 */
static void speaker_delete_sync_objects(void)
{
    /* 事务锁已经创建过才需要删。 */
    if (s_speaker.lock)
    {
        vSemaphoreDelete(s_speaker.lock);
        s_speaker.lock = NULL;
    }

    /* 应答信号量已经创建过才需要删。 */
    if (s_speaker.done)
    {
        vSemaphoreDelete(s_speaker.done);
        s_speaker.done = NULL;
    }
}

/**
 * @brief 设置 US673 扬声器静音状态，并核对实际应答
 * @param[in] muted true 表示静音，false 表示解除静音
 * @return ESP_OK 表示 US673 已应答且实际状态与目标一致；其他值表示失败
 */
esp_err_t drv_us673_set_speaker_muted(bool muted)
{
    bool actual_muted = false; /* US673 应答的实际静音状态 */
    esp_err_t err = speaker_mute_request(muted ? 1 : 0, &actual_muted); /* 本次 SET 事务的结果 */

    /* 通信成功但实际状态和目标不一致时，按执行失败返回。 */
    if (err == ESP_OK && actual_muted != muted)
    {
        return ESP_FAIL;
    }
    return err;
}

/**
 * @brief 查询 US673 当前的扬声器静音标记
 * @param[out] muted 接收当前静音状态，不能为空
 * @return ESP_OK 表示查询成功，其他值表示参数或通信错误
 */
esp_err_t drv_us673_get_speaker_muted(bool *muted)
{
    /* 输出地址为空时没法把查询结果交出去。 */
    if (!muted)
    {
        return ESP_ERR_INVALID_ARG;
    }
    return speaker_mute_request(SPEAKER_MUTE_QUERY, muted);
}

/**
 * @brief 在 CIAS RX 任务中接收 0x0119 应答
 * @param[in] data 应答负载，首字节是当前静音标记
 * @param[in] len 应答负载长度
 * @return 无；没有等待中的事务或应答非法时直接忽略
 */
void us673_speaker_on_mute_response(const uint8_t *data, uint16_t len)
{
    /* 只有正等着应答、且应答正好是一个合法布尔值时才接收。 */
    if (!s_speaker.waiting || !data || len != 1 || data[0] > 1)
    {
        return;
    }

    s_speaker.muted = data[0] != 0;
    s_speaker.response_valid = true;
    s_speaker.waiting = false;
    xSemaphoreGive(s_speaker.done);
}

/**
 * @brief 创建扬声器静音事务的同步对象
 * @return ESP_OK 表示成功，ESP_ERR_NO_MEM 表示同步对象创建失败
 */
esp_err_t us673_speaker_init(void)
{
    s_speaker.lock = xSemaphoreCreateMutexStatic(&s_speaker.lock_buf);
    s_speaker.done = xSemaphoreCreateBinaryStatic(&s_speaker.done_buf);
    s_speaker.waiting = false;
    s_speaker.response_valid = false;
    s_speaker.muted = false;
    s_speaker.shutting_down = false;
    s_speaker.active_requests = 0;

    /* 任一个同步对象没建出来，静音事务就用不了。 */
    if (!s_speaker.lock || !s_speaker.done)
    {
        us673_speaker_deinit();
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

/**
 * @brief 释放扬声器静音事务的同步对象
 * @return 无
 */
void us673_speaker_deinit(void)
{
    taskENTER_CRITICAL(&s_speaker.lifecycle_mux);
    s_speaker.shutting_down = true;
    taskEXIT_CRITICAL(&s_speaker.lifecycle_mux);

    speaker_wake_waiting_request();
    speaker_wait_requests_leave();
    speaker_delete_sync_objects();

    s_speaker.waiting = false;
    s_speaker.response_valid = false;
}
