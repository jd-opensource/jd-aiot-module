/*
 * US673 扬声器控制。
 *
 * 本模块独占 0x0119 静音事务：SET 与 GET 共用命令字，串行等待 US673
 * 返回当前静音标记，避免业务层维护第二份硬件状态。
 */
#include "drv_us673.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "joyinside_log.h"

/* 扬声器静音命令应答等待上限。 */
#define SPEAKER_MUTE_TIMEOUT_MS 500
/* 0x0119 查询操作值；0 和 1 分别保留给解除静音与静音。 */
#define SPEAKER_MUTE_QUERY 2

/* 扬声器控制模块日志标签。 */
static const char *TAG = "us673_speaker";

/* 扬声器静音事务的唯一运行态。 */
static struct
{
    SemaphoreHandle_t lock;       /* 串行化 SET/GET 请求。 */
    SemaphoreHandle_t done;       /* 通知当前请求已收到应答。 */
    StaticSemaphore_t lock_buf;   /* 静音事务锁的静态存储。 */
    StaticSemaphore_t done_buf;   /* 应答信号量的静态存储。 */
    volatile bool waiting;        /* 当前是否存在等待应答的请求。 */
    volatile bool response_valid; /* 最近应答是否包含合法 0/1 标记。 */
    volatile bool muted;          /* US673 最近确认的实际静音状态。 */
    volatile bool shutting_down;  /* 反初始化期间拒绝新事务。 */
    uint32_t active_requests;     /* 已进入事务函数且尚未退出的调用数量。 */
    portMUX_TYPE lifecycle_mux;   /* 保护关闭标志和活动调用计数。 */
} s_speaker =
{
    .lifecycle_mux = portMUX_INITIALIZER_UNLOCKED,
};

/**
 * @brief 创建扬声器静音事务同步对象。
 * @return ESP_OK 表示成功；ESP_ERR_NO_MEM 表示同步对象创建失败。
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

    /* 任一同步对象创建失败时，扬声器静音事务不可用。 */
    if (!s_speaker.lock || !s_speaker.done)
    {
        us673_speaker_deinit();
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

/**
 * @brief 释放扬声器静音事务同步对象。
 * @return 无。
 */
void us673_speaker_deinit(void)
{
    taskENTER_CRITICAL(&s_speaker.lifecycle_mux);
    s_speaker.shutting_down = true;
    taskEXIT_CRITICAL(&s_speaker.lifecycle_mux);

    /* 正在等待应答的事务需要被唤醒，使其尽快退出。 */
    if (s_speaker.done)
    {
        xSemaphoreGive(s_speaker.done);
    }

    /* 等待所有已准入调用离开后再删除同步对象，避免并发use-after-delete。 */
    while (1)
    {
        taskENTER_CRITICAL(&s_speaker.lifecycle_mux);
        bool idle = s_speaker.active_requests == 0U; /* 当前是否已无存量事务。 */
        taskEXIT_CRITICAL(&s_speaker.lifecycle_mux);
        /* 所有调用均已退出时结束等待。 */
        if (idle)
        {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }

    /* 事务锁存在时删除并清空句柄。 */
    if (s_speaker.lock)
    {
        vSemaphoreDelete(s_speaker.lock);
        s_speaker.lock = NULL;
    }
    /* 应答信号量存在时删除并清空句柄。 */
    if (s_speaker.done)
    {
        vSemaphoreDelete(s_speaker.done);
        s_speaker.done = NULL;
    }
    s_speaker.waiting = false;
    s_speaker.response_valid = false;
}

/**
 * @brief 尝试进入一个受生命周期保护的扬声器事务。
 * @return true表示已计入活动调用；false表示模块正在关闭或未初始化。
 */
static bool speaker_request_enter(void)
{
    taskENTER_CRITICAL(&s_speaker.lifecycle_mux);
    bool accepted = !s_speaker.shutting_down && s_speaker.lock && s_speaker.done; /* 当前事务是否允许进入。 */
    /* 同步对象可用且模块未关闭时登记活动调用。 */
    if (accepted)
    {
        s_speaker.active_requests++;
    }
    taskEXIT_CRITICAL(&s_speaker.lifecycle_mux);
    return accepted;
}

/**
 * @brief 注销一个已进入的扬声器事务。
 * @return 无。
 */
static void speaker_request_leave(void)
{
    taskENTER_CRITICAL(&s_speaker.lifecycle_mux);
    /* 活动计数非零时才递减，防止异常路径下溢。 */
    if (s_speaker.active_requests > 0U)
    {
        s_speaker.active_requests--;
    }
    taskEXIT_CRITICAL(&s_speaker.lifecycle_mux);
}

/**
 * @brief 发送 0x0119 请求并等待 US673 返回当前静音标记。
 * @param[in] operation 0 表示解除静音，1 表示静音，大于等于 2 表示查询。
 * @param[out] muted 非空时接收 US673 返回的当前静音状态。
 * @return ESP_OK 表示收到合法应答；其他值表示资源未就绪、发送失败或超时。
 */
static esp_err_t speaker_mute_request(uint8_t operation, bool *muted)
{
    /* 驱动未运行或模块生命周期不再接受事务时拒绝请求。 */
    if (!us673_running() || !speaker_request_enter())
    {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err = ESP_OK; /* 本次静音事务的最终结果。 */
    xSemaphoreTake(s_speaker.lock, portMAX_DELAY);
    taskENTER_CRITICAL(&s_speaker.lifecycle_mux);
    bool shutting_down = s_speaker.shutting_down; /* 等锁期间模块是否已进入关闭阶段。 */
    taskEXIT_CRITICAL(&s_speaker.lifecycle_mux);
    /* 模块已进入关闭阶段时不再向CIAS发送新请求。 */
    if (shutting_down)
    {
        err = ESP_ERR_INVALID_STATE;
        goto done;
    }

    (void)xSemaphoreTake(s_speaker.done, 0);
    s_speaker.waiting = true;
    s_speaker.response_valid = false;

    /* 命令未能排入CIAS队列时立即结束本次事务。 */
    if (!cias_send(BYLE_CODEC_SET_VOLUME_MUTE_STATE, DEF_FILL, 1, &operation, NULL))
    {
        s_speaker.waiting = false;
        err = ESP_FAIL;
        goto done;
    }

    /* 超时或应答值非法时，不允许业务层把目标值当成已生效状态。 */
    if (xSemaphoreTake(s_speaker.done, pdMS_TO_TICKS(SPEAKER_MUTE_TIMEOUT_MS)) != pdTRUE ||
        !s_speaker.response_valid)
    {
        s_speaker.waiting = false;
        joyinside_log_warn(TAG, "0x0119 response timeout or invalid");
        err = ESP_ERR_TIMEOUT;
        goto done;
    }

    /* 调用方需要实际状态时返回US673已确认的静音标记。 */
    if (muted)
    {
        *muted = s_speaker.muted;
    }

done:
    xSemaphoreGive(s_speaker.lock);
    speaker_request_leave();
    return err;
}

/**
 * @brief 设置 US673 扬声器静音状态并校验实际应答。
 * @param[in] muted true 表示静音，false 表示解除静音。
 * @return ESP_OK 表示 US673 回复且实际状态与目标一致；其他值表示失败。
 */
esp_err_t drv_us673_set_speaker_muted(bool muted)
{
    bool actual_muted = false; /* US673 应答的实际静音状态。 */
    esp_err_t err = speaker_mute_request(muted ? 1 : 0, &actual_muted); /* 本次 SET 事务结果。 */

    /* 通信成功但实际状态与目标不一致时按执行失败处理。 */
    if (err == ESP_OK && actual_muted != muted)
    {
        return ESP_FAIL;
    }
    return err;
}

/**
 * @brief 查询 US673 当前扬声器静音标记。
 * @param[out] muted 接收当前静音状态，不得为空。
 * @return ESP_OK 表示查询成功；其他值表示参数或通信错误。
 */
esp_err_t drv_us673_get_speaker_muted(bool *muted)
{
    /* 输出地址为空时无法返回查询结果。 */
    if (!muted)
    {
        return ESP_ERR_INVALID_ARG;
    }
    return speaker_mute_request(SPEAKER_MUTE_QUERY, muted);
}

/**
 * @brief 在 CIAS RX 任务中接收 0x0119 应答。
 * @param[in] data 应答负载，首字节为当前静音标记。
 * @param[in] len 应答负载长度。
 * @return 无；无等待事务或应答非法时忽略。
 */
void us673_speaker_on_mute_response(const uint8_t *data, uint16_t len)
{
    /* 仅当前存在等待事务且应答恰好包含一个合法布尔值时接收。 */
    if (!s_speaker.waiting || !data || len != 1 || data[0] > 1)
    {
        return;
    }

    s_speaker.muted = data[0] != 0;
    s_speaker.response_valid = true;
    s_speaker.waiting = false;
    xSemaphoreGive(s_speaker.done);
}
