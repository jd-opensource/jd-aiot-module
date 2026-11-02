#include "svc_audio_record.h"

#include <stdio.h>
#include <stdatomic.h>
#include <string.h>
#include <unistd.h>

#include "cJSON.h"
#include "esp_attr.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_http_server.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/inet.h"

#include "ai_cloud.h"
#include "app_event.h"
#include "app_task.h"
#include "app_task_prio.h"
#include "drv_us673.h"
#include "iot_service.h"
#include "joyinside_log.h"
#include "wifi_manager.h"

/* ========================== svc_audio_record 框架卡 ==========================
 * 职责：本地声学测试入口——一个控制任务按顺序管 HTTP/WS 服务、录音上传和 WAV 播放
 *
 *   来源（入口 4）               关键链路（本模块）                        去向（出口 4）
 * ① AT 命令 ──► *_async ─────────────────► 控制队列 ─┐                 ─► AT 状态回调
 * ② WS 命令 ──► ws_handler ─► 校验解析 ─► 控制队列 ──┤                 ─► WS 响应与状态事件
 * ③ 网络事件 ─► on_network_ready / on_network_down ─► 任务通知位 ─┤   ─► US673 控制帧
 * ④ WS 关闭 ──► ws_close ─► 任务通知位 ──────────────────────┘   ─► 云服务暂停与恢复
 *                 └─► audio_ctrl 任务 ─► ctrl_xxx_handle ─► 推进 s_test.state
 * 录音数据面：drv_us673_record_recv ─► 拼成 MRNN 四声道 ─► ws_send ─► 网站
 * 播放数据面：HTTP 拉 WAV ─► 校验 fmt/data ─► test_play_feed ─► 排空 ─► CTRL_PLAY_DONE
 *
 * [前置条件] 只有 audio_ctrl 任务推进 s_test.state；离开 TEST_NORMAL 就占着 US673 和云服务
 * 时序：WS 命令 → 控制队列 → handler → 改状态 → 起停 worker → 响应 + 状态事件
 * 文件职责：svc_audio_record.c 本地声学测试全流程 | svc_audio_record.h 对外 AT 接口
 * ============================================================================ */

/* 本地服务端口与协议容量。 */
#define TEST_PORT               80
#define TEST_PATH               "/ws"
#define CTRL_QUEUE_LEN          8
#define REQUEST_ID_MAX          63
#define URL_MAX                 511

/* 各阶段等待上限，单位毫秒；停止等待必须覆盖 HTTP 阻塞上限。 */
#define RECORD_ACK_MS           1200
#define WORKER_STOP_MS          3000
#define HTTP_TIMEOUT_MS         5000
#define PLAY_WORKER_STOP_MS     (HTTP_TIMEOUT_MS + 1000)
#define PLAY_START_WAIT_MS      3000
#define PLAY_DRAIN_MS           30000

/* 录音格式：US673 固定上送 MIC 与参考/AEC 两路，网站统一接收 MRNN 四声道裸 PCM。 */
#define HTTP_READ_BYTES         1024
#define RECORD_INPUT_CHANNELS   2
#define RECORD_OUTPUT_CHANNELS  4
#define RECORD_SAMPLE_BYTES     2
#define RECORD_OUTPUT_BYTES     (DRV_US673_RECORD_FRAME_BYTES * RECORD_OUTPUT_CHANNELS / \
                                 RECORD_INPUT_CHANNELS)

/* 控制任务通知位：普通队列、网络中断、客户端关闭和网络就绪分开处理。 */
#define CTRL_NOTIFY_QUEUE       (1U << 0)
#define CTRL_NOTIFY_NETWORK     (1U << 1)
#define CTRL_NOTIFY_CLOSE       (1U << 2)
#define CTRL_NOTIFY_NET_READY   (1U << 3)

/* 任务目录与 WS 路由要引用文件后面的函数，先在这里声明。 */
static void control_task(void *arg);
static void record_sender_task(void *arg);
static void play_download_task(void *arg);
static esp_err_t ws_handler(httpd_req_t *req);
static void ws_close(httpd_handle_t server, int fd);
static bool server_stop(void);

/* 任务目录：控制任务、录音发送任务、WAV 下载任务。 */
static const app_task_spec_t k_ctrl_task_spec =
{
    .name        = "audio_ctrl",
    .fn          = control_task,
    .stack_bytes = APP_TASK_STACK_RECORD_CTRL,
    .priority    = APP_TASK_PRIO_RECORD_CTRL,
    .core_id     = APP_TASK_CORE_ANY,
    .caps        = MALLOC_CAP_SPIRAM,
};

static const app_task_spec_t k_record_task_spec =
{
    .name        = "record_send",
    .fn          = record_sender_task,
    .stack_bytes = APP_TASK_STACK_RECORD_WS,
    .priority    = APP_TASK_PRIO_RECORD_WS,
    .core_id     = APP_TASK_CORE_ANY,
    .caps        = MALLOC_CAP_SPIRAM,
};

static const app_task_spec_t k_play_task_spec =
{
    .name        = "wav_download",
    .fn          = play_download_task,
    .stack_bytes = APP_TASK_STACK_RECORD_DL,
    .priority    = APP_TASK_PRIO_RECORD_DL,
    .core_id     = APP_TASK_CORE_ANY,
    .caps        = MALLOC_CAP_SPIRAM,
};

/* WS 控制路由，只接受一个客户端的文本帧。 */
static const httpd_uri_t k_ws_uri =
{
    .uri                      = TEST_PATH,
    .method                   = HTTP_GET,
    .handler                  = ws_handler,
    .is_websocket             = true,
    .handle_ws_control_frames = true,
};

/* 测试状态，只由 audio_ctrl 任务推进。 */
typedef enum
{
    TEST_NORMAL = 0,                     /* 正常业务，未占用 US673 */
    TEST_ENTERING,                       /* 正在暂停云服务并申请录音资源 */
    TEST_READY,                          /* 已进入测试，可录音或播放 */
    TEST_STARTING,                       /* 正在等 US673 开始录音 */
    TEST_RECORDING,                      /* 录音数据正在上传 */
    TEST_STOPPING,                       /* 正在停止录音 */
    TEST_EXITING,                        /* 正在恢复正常业务 */
    TEST_ERROR,                          /* 清理或恢复不完整，必须再次恢复 */
} test_state_t;

/* 控制任务接收的内部消息类型。 */
typedef enum
{
    CTRL_ENABLE,                         /* AT 启停 HTTP 服务 */
    CTRL_ENABLE_ON_NET,                  /* AT 进入测试态并在网络就绪后启服 */
    CTRL_CONFIGURE,                      /* WS 设置录音通道模式 */
    CTRL_ENTER,                          /* WS 进入测试态 */
    CTRL_RECORD_START,                   /* WS 开始录音 */
    CTRL_RECORD_STOP,                    /* WS 停止录音 */
    CTRL_EXIT,                           /* WS 结束当前会话但保留测试态 */
    CTRL_PLAY_START,                     /* WS 开始 URL 播放 */
    CTRL_PLAY_STOP,                      /* WS 停止 URL 播放 */
    CTRL_DUPLEX_START,                   /* WS 同时开始录音与 URL 播放 */
    CTRL_DUPLEX_STOP,                    /* WS 同时停止播放与录音 */
    CTRL_PLAY_DONE,                      /* 下载线程报告自然完成或失败 */
    CTRL_CLIENT_CLOSED,                  /* 唯一 WS 客户端已断开 */
    CTRL_NETWORK_DOWN,                   /* Wi-Fi 失去可用 IP */
} ctrl_type_t;

/* 下载 worker 写入 ctrl_msg_t.mode 的结果码。 */
typedef enum
{
    PLAY_TASK_OK = 0,                    /* WAV 已全部送入并收到播放排空确认 */
    PLAY_TASK_FAILED,                    /* 下载、WAV 解析或普通播放步骤失败 */
    PLAY_TASK_RECOVERY_FAILED,           /* 停止恢复也失败，控制任务必须硬复位 US673 */
} play_task_result_t;

/* 所有控制来源统一投递的有界消息。 */
typedef struct
{
    ctrl_type_t type;                    /* 控制动作 */
    char request_id[REQUEST_ID_MAX + 1]; /* WS 请求关联 ID */
    char command[32];                    /* WS 命令名，用于原样响应 */
    char url[URL_MAX + 1];               /* WAV 下载地址 */
    uint8_t mode;                        /* 服务开关或录音模式；播放完成时存结果码 */
    uint8_t volume;                      /* configure 携带的 0～100 播放音量 */
    bool has_volume;                     /* configure 是否显式给了音量 */
    bool loop;                           /* WAV 是否循环播放 */
    bool mono_output;                    /* 双工 AFE 是否只输出 AEC 单声道 */
    uint32_t generation;                 /* 播放代际，用于淘汰旧完成事件 */
    uint32_t ws_generation;              /* WS 代际，用于淘汰旧连接命令 */
    bool ws_command;                     /* 是否来自 WS 连接 */
    audio_test_status_cb_t status_cb;    /* AT 异步结果回调 */
    void *status_ctx;                    /* AT 回调上下文 */
} ctrl_msg_t;

/* 下载线程持有的不可变播放参数。 */
typedef struct
{
    char url[URL_MAX + 1];               /* PC 端 WAV 地址 */
    bool loop;                           /* 是否在同一 URL 上循环下载 */
    uint32_t generation;                 /* 创建任务时的播放代际 */
} play_args_t;

/* 录音测试模块日志标签。 */
static const char *TAG = "audio_record";

/* 0x0FEE 开启请求是否正在进入测试态或等网络。 */
static atomic_bool s_enable_on_net_requested;

/* 服务唯一可变上下文：状态与任务句柄由 audio_ctrl 写，HTTPD 更新连接代际，
 * worker 更新数据统计和停止观察值，跨上下文发送由 ws_lock 协调。 */
static struct
{
    QueueHandle_t queue;                 /* 控制消息队列 */
    SemaphoreHandle_t ws_lock;           /* 串行化 WS 发送 */
    SemaphoreHandle_t record_done;       /* 录音线程退出确认 */
    SemaphoreHandle_t play_done;         /* 播放线程退出确认 */
    TaskHandle_t control_task;           /* 唯一控制任务 */
    TaskHandle_t record_task;            /* 当前录音上传任务 */
    TaskHandle_t play_task;              /* 当前 WAV 下载任务 */
    httpd_handle_t server;               /* 测试 HTTP 服务句柄 */
    int client_fd;                       /* 唯一 WS 客户端套接字 */
    volatile test_state_t state;         /* 当前测试状态 */
    uint8_t mode;                        /* 当前录音通道组合 */
    bool enabled;                        /* AT 层可见的服务启用状态 */
    bool wake_before;                    /* 进入测试前的唤醒开关 */
    audio_test_status_cb_t enable_cb;    /* 等网络就绪的单次启服结果回调 */
    void *enable_ctx;                    /* 等网络就绪的启服回调上下文 */
    volatile bool record_stop;           /* 请求录音 worker 退出 */
    volatile bool mono_output;           /* 当前是否只输出 AEC 单声道 */
    volatile bool play_stop;             /* 请求播放 worker 退出 */
    uint32_t play_generation;            /* 当前播放代际 */
    volatile uint32_t ws_generation;     /* 当前 WS 连接代际 */
    uint32_t up_frames;                  /* 已上传录音帧数 */
    uint32_t up_bytes;                   /* 已上传 PCM 字节数 */
    uint32_t ws_errors;                  /* WS 发送失败次数 */
    int64_t last_stats_us;               /* 最近统计上报时间，单位微秒 */
    uint32_t sequence_gaps;              /* 录音序号缺失总数 */
    uint32_t expected_sequence;          /* 下一帧期望序号 */
    bool sequence_valid;                 /* 期望序号是否已建立 */
} s_test =
{
    .client_fd = -1,
    .mode = DRV_US673_RECORD_RAW_REF,
};

/* 把测试状态换成网站识别的状态字符串。 */
static const char *state_name(test_state_t state)
{
    switch (state)
    {
        case TEST_ENTERING:
            return "entering";
        case TEST_READY:
            return "ready";
        case TEST_STARTING:
            return "starting";
        case TEST_RECORDING:
            return "recording";
        case TEST_STOPPING:
            return "stopping";
        case TEST_EXITING:
            return "exiting";
        case TEST_ERROR:
            return "error";
        default:
            return "normal";
    }
}

/**
 * @brief 向当前唯一客户端异步发送一帧并统计发送失败。
 * @param type WebSocket帧类型。
 * @param data 待发送的数据地址。
 * @param len 待发送的数据长度。
 * @return true表示发送成功，false表示服务未就绪或发送失败。
 */
static bool ws_send(httpd_ws_type_t type, const void *data, size_t len)
{
    /* HTTP服务未启动、客户端无效或发送锁未创建时不能发送。 */
    if (!s_test.server || s_test.client_fd < 0 || !s_test.ws_lock)
    {
        return false;
    }
    /* 本次异步发送的WebSocket帧。 */
    httpd_ws_frame_t frame =
    {
        .type = type,
        .payload = (uint8_t *)data,
        .len = len,
    };
    xSemaphoreTake(s_test.ws_lock, portMAX_DELAY);
    /* 当前帧的异步发送结果。 */
    esp_err_t err = httpd_ws_send_frame_async(s_test.server, s_test.client_fd, &frame);
    xSemaphoreGive(s_test.ws_lock);
    /* 发送失败时累计WebSocket错误次数。 */
    if (err != ESP_OK)
    {
        s_test.ws_errors++;
    }
    return err == ESP_OK;
}

/**
 * @brief 序列化并发送JSON对象，发送结束后释放对象。
 * @param root 待发送并释放的JSON根对象。
 * @return 无返回值。
 */
static void ws_send_json(cJSON *root)
{
    /* JSON对象序列化后的文本。 */
    char *text = cJSON_PrintUnformatted(root);
    /* 序列化成功时发送文本并释放文本缓冲区。 */
    if (text)
    {
        (void)ws_send(HTTPD_WS_TYPE_TEXT, text, strlen(text));
        cJSON_free(text);
    }
    cJSON_Delete(root);
}

/**
 * @brief 返回与请求关联的命令结果和当前测试状态。
 * @param request_id 请求关联标识，可为空。
 * @param command 命令名称，可为空。
 * @param ok 命令是否执行成功。
 * @param message 命令结果说明，可为空。
 * @return 无返回值。
 */
static void send_response_cmd(const char *request_id, const char *command, bool ok, const char *message)
{
    /* 命令响应的JSON根对象。 */
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "type", "response");
    cJSON_AddStringToObject(root, "request_id", request_id ? request_id : "");
    cJSON_AddStringToObject(root, "command", command ? command : "");
    cJSON_AddBoolToObject(root, "ok", ok);
    /* 命令成功时返回空错误字段。 */
    if (ok)
    {
        cJSON_AddNullToObject(root, "error");
    }
    else
    {
        cJSON_AddStringToObject(root, "error", message ? message : "error");
    }
    cJSON_AddStringToObject(root, "message", message ? message : "");
    cJSON_AddStringToObject(root, "state", state_name(s_test.state));
    ws_send_json(root);
}

/**
 * @brief 主动上报不对应具体请求的状态事件。
 * @param event 事件名称。
 * @param message 事件说明，可为空。
 * @return 无返回值。
 */
static void send_event(const char *event, const char *message)
{
    /* 状态事件的JSON根对象。 */
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "type", "event");
    cJSON_AddStringToObject(root, "event", event);
    /* 网站使用status识别播放结束；其他事件保持与event同名。 */
    cJSON_AddStringToObject(root, "status", strcmp(event, "completed") == 0 ? "playing_stopped" : event);
    cJSON_AddStringToObject(root, "message", message ? message : "");
    cJSON_AddStringToObject(root, "state", state_name(s_test.state));
    ws_send_json(root);
}

/**
 * @brief 按最多每秒一次的频率上报录音质量统计。
 * @param force true表示忽略频率限制并立即上报最终快照。
 * @return 无返回值。
 */
static void send_stats(bool force)
{
    /* 当前系统时间，单位为微秒。 */
    int64_t now = esp_timer_get_time();
    /* 非强制上报且距离上次不足一秒时跳过本次统计。 */
    if (!force && now - s_test.last_stats_us < 1000000)
    {
        return;
    }
    /* 录音质量统计的JSON根对象。 */
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "type", "event");
    cJSON_AddStringToObject(root, "event", "stats");
    cJSON_AddNumberToObject(root, "upFrames", s_test.up_frames);
    cJSON_AddNumberToObject(root, "upBytes", s_test.up_bytes);
    cJSON_AddNumberToObject(root, "sequenceGaps", s_test.sequence_gaps);
    cJSON_AddNumberToObject(root, "queueDrops", drv_us673_record_queue_drops());
    cJSON_AddNumberToObject(root, "wsErrors", s_test.ws_errors);
    cJSON_AddBoolToObject(root, "playing", s_test.play_task != NULL);
    ws_send_json(root);
    s_test.last_stats_us = now;
}

/**
 * @brief 在控制任务中限时等待worker退出确认。
 * @param sem worker退出时释放的信号量。
 * @param timeout_ms 最大等待时间，单位为毫秒。
 * @return true表示按时收到确认，false表示等待超时。
 */
static bool wait_sem(SemaphoreHandle_t sem, uint32_t timeout_ms)
{
    return xSemaphoreTake(sem, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

/**
 * @brief 从US673录音队列取帧，按配置转换为MRNN四通道或AEC单声道后通过WebSocket上传。
 * @param arg 任务参数，本任务不使用。
 * @return 无返回值。
 */
static void record_sender_task(void *arg)
{
    (void)arg;
    /* 当前从US673队列取出的双通道录音帧。 */
    drv_us673_record_frame_t frame;
    /* 网站和JOYTOOL统一接收的最大MRNN四通道裸PCM帧；唯一发送任务复用静态缓冲以节省任务栈。 */
    static EXT_RAM_BSS_ATTR uint8_t packet[RECORD_OUTPUT_BYTES];
    while (1)
    {
        /* 暂时未取到录音帧时仅更新统计并检查停止请求。 */
        if (!drv_us673_record_recv(&frame, 20))
        {
            send_stats(false);
            /* 控制任务已请求停止录音时退出发送循环。 */
            if (s_test.record_stop)
            {
                break;
            }
            continue;
        }
        /* 当前帧按普通MRNN四通道或网站AFE单通道输出后的字节数。 */
        size_t packet_len = 0;
        /* AFE双工要求只返回AEC输出声道，避免网站按单声道封装时交织错乱。 */
        if (s_test.mono_output)
        {
            /* 每组双通道输入只复制第二路AEC输出采样。 */
            for (size_t input_offset = 0;
                 input_offset < sizeof(frame.data);
                 input_offset += RECORD_INPUT_CHANNELS * RECORD_SAMPLE_BYTES)
            {
                memcpy(packet + packet_len,
                       frame.data + input_offset + RECORD_SAMPLE_BYTES,
                       RECORD_SAMPLE_BYTES);
                packet_len += RECORD_SAMPLE_BYTES;
            }
        }
        else
        {
            /* 每组输入包含MIC和参考/AEC结果；输出后两个网站保留声道固定补零。 */
            for (size_t input_offset = 0, output_offset = 0;
                 input_offset < sizeof(frame.data);
                 input_offset += RECORD_INPUT_CHANNELS * RECORD_SAMPLE_BYTES,
                 output_offset += RECORD_OUTPUT_CHANNELS * RECORD_SAMPLE_BYTES)
            {
                memcpy(packet + output_offset,
                       frame.data + input_offset,
                       RECORD_INPUT_CHANNELS * RECORD_SAMPLE_BYTES);
                memset(packet + output_offset + RECORD_INPUT_CHANNELS * RECORD_SAMPLE_BYTES,
                       0,
                       (RECORD_OUTPUT_CHANNELS - RECORD_INPUT_CHANNELS) * RECORD_SAMPLE_BYTES);
                packet_len = output_offset + RECORD_OUTPUT_CHANNELS * RECORD_SAMPLE_BYTES;
            }
        }
        /* 已建立期望序号且当前序号不连续时累计缺失帧数。 */
        if (s_test.sequence_valid && frame.sequence != s_test.expected_sequence)
        {
            s_test.sequence_gaps += frame.sequence - s_test.expected_sequence;
        }
        s_test.expected_sequence = frame.sequence + 1;
        s_test.sequence_valid = true;
        /* WebSocket发送成功时累计已上传帧数和实际PCM字节数。 */
        if (ws_send(HTTPD_WS_TYPE_BINARY, packet, packet_len))
        {
            s_test.up_frames++;
            s_test.up_bytes += packet_len;
        }
        send_stats(false);
    }
    xSemaphoreGive(s_test.record_done);
    vTaskDeleteWithCaps(NULL);
}

/**
 * @brief 从HTTP响应精确读取指定长度的数据。
 * @param client HTTP客户端句柄。
 * @param buf 接收数据的缓冲区。
 * @param len 需要读取的字节数。
 * @return true表示读取完整，false表示EOF、超时、错误或收到停止请求。
 */
static bool http_read_exact(esp_http_client_handle_t client, uint8_t *buf, size_t len)
{
    /* 当前已经读取的字节数。 */
    size_t done = 0;
    while (done < len && !s_test.play_stop)
    {
        /* 本次HTTP读取返回的字节数。 */
        int n = esp_http_client_read(client, (char *)buf + done, len - done);
        /* HTTP读取未返回有效数据时判定失败。 */
        if (n <= 0)
        {
            return false;
        }
        done += (size_t)n;
    }
    return done == len;
}

/**
 * @brief 读取WAV小端16位字段。
 * @param p 小端字段首地址。
 * @return 解码后的16位无符号值。
 */
static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

/**
 * @brief 读取WAV小端32位字段。
 * @param p 小端字段首地址。
 * @return 解码后的32位无符号值。
 */
static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/**
 * @brief 下载并校验一轮WAV，同时把PCM数据分块送入US673播放环。
 * @param url WAV文件下载地址。
 * @param playing_reported 首块PCM是否已上报播放事件的标记。
 * @return true表示WAV数据完整送入，false表示下载、格式、送入或停止失败。
 */
static bool wav_stream_once(const char *url, bool *playing_reported)
{
    /* 本轮WAV下载使用的HTTP客户端配置。 */
    esp_http_client_config_t config =
    {
        .url = url,
        .timeout_ms = HTTP_TIMEOUT_MS,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    /* 本轮WAV下载的HTTP客户端句柄。 */
    esp_http_client_handle_t client = esp_http_client_init(&config);
    /* HTTP客户端初始化失败时不能继续下载。 */
    if (!client)
    {
        joyinside_log_err(TAG, "WAV HTTP客户端初始化失败: %s", url);
        return false;
    }
    /* HTTP连接建立结果。 */
    esp_err_t open_err = esp_http_client_open(client, 0);
    /* HTTP连接建立失败时释放客户端并返回失败。 */
    if (open_err != ESP_OK)
    {
        joyinside_log_err(TAG, "WAV HTTP连接失败: %s (%s)", url, esp_err_to_name(open_err));
        esp_http_client_cleanup(client);
        return false;
    }

    /* HTTP响应头长度，负值表示读取失败。 */
    int64_t header_len = esp_http_client_fetch_headers(client);
    /* HTTP响应状态码。 */
    int status = esp_http_client_get_status_code(client);
    /* RIFF文件头缓冲区。 */
    uint8_t head[12];
    /* 当前WAV下载与解析是否仍有效。 */
    bool ok = header_len >= 0;
    /* HTTP响应头读取失败时终止后续解析。 */
    if (!ok)
    {
        joyinside_log_err(TAG, "WAV HTTP响应头读取失败: %s", url);
    }
    /* HTTP状态码低于200或达到300时视为请求失败。 */
    else if (status < 200 || status >= 300)
    {
        joyinside_log_err(TAG, "WAV HTTP状态码异常: %d", status);
        ok = false;
    }
    /* HTTP响应体不足完整RIFF头时视为格式失败。 */
    else if (!http_read_exact(client, head, sizeof(head)))
    {
        joyinside_log_err(TAG, "WAV RIFF头读取失败: 需要%u字节", (unsigned)sizeof(head));
        ok = false;
    }
    /* RIFF标识错误或WAVE类型错误时拒绝该文件。 */
    else if (memcmp(head, "RIFF", 4) != 0 || memcmp(head + 8, "WAVE", 4) != 0)
    {
        joyinside_log_err(TAG, "WAV RIFF/WAVE标识无效");
        ok = false;
    }

    /* 是否已经解析到受支持的fmt块。 */
    bool fmt_ok = false;
    /* 是否已经处理到data块。 */
    bool data_seen = false;
    /* RIFF头有效时通知客户端进入缓冲阶段。 */
    if (ok)
    {
        send_event("buffering", "WAV header accepted");
    }
    /* HTTP块数据和PCM数据的复用缓冲区。 */
    uint8_t buf[HTTP_READ_BYTES];
    while (ok && !s_test.play_stop)
    {
        /* 当前WAV块的类型和长度头。 */
        uint8_t chunk[8];
        /* 块头读取失败时结束解析。 */
        if (!http_read_exact(client, chunk, sizeof(chunk)))
        {
            joyinside_log_err(TAG, "WAV块头读取失败");
            ok = false;
            break;
        }
        /* 当前WAV块的负载长度。 */
        uint32_t size = le32(chunk + 4);
        /* 当前块为音频格式描述块时校验PCM参数。 */
        if (memcmp(chunk, "fmt ", 4) == 0)
        {
            /* fmt块短于标准字段或超过临时缓冲区时拒绝。 */
            if (size < 16 || size > sizeof(buf))
            {
                joyinside_log_err(TAG, "WAV fmt块长度非法: %u", (unsigned)size);
                ok = false;
                break;
            }
            /* fmt块数据读取不完整时结束解析。 */
            if (!http_read_exact(client, buf, size))
            {
                joyinside_log_err(TAG, "WAV fmt块读取失败: %u字节", (unsigned)size);
                ok = false;
                break;
            }
            fmt_ok = le16(buf) == 1 && le16(buf + 2) == 1 && le32(buf + 4) == 16000 &&
                     le32(buf + 8) == 32000 && le16(buf + 12) == 2 && le16(buf + 14) == 16;
            /* 格式不是PCM、非单声道、非16kHz、字节率非32000、块对齐非2或非16位时拒绝。 */
            if (!fmt_ok)
            {
                joyinside_log_err(TAG,
                    "WAV fmt不支持: format=%u channels=%u rate=%u byte_rate=%u align=%u bits=%u",
                    (unsigned)le16(buf), (unsigned)le16(buf + 2), (unsigned)le32(buf + 4),
                    (unsigned)le32(buf + 8), (unsigned)le16(buf + 12), (unsigned)le16(buf + 14));
            }
        }
        /* 当前块为PCM数据块时开始向US673送入音频。 */
        else if (memcmp(chunk, "data", 4) == 0)
        {
            /* data块前尚未出现有效fmt块时拒绝播放。 */
            if (!fmt_ok)
            {
                joyinside_log_err(TAG, "WAV data块出现前没有有效fmt块");
                ok = false;
                break;
            }
            /* PCM数据长度为奇数时不满足16位采样对齐。 */
            if (size & 1U)
            {
                joyinside_log_err(TAG, "WAV PCM数据长度不是16位采样对齐: %u", (unsigned)size);
                ok = false;
                break;
            }
            data_seen = true;
            /* 当前data块尚未处理的字节数。 */
            uint32_t remain = size;
            while (remain && !s_test.play_stop)
            {
                /* 本次读取和送入的PCM字节数。 */
                size_t take = remain > sizeof(buf) ? sizeof(buf) : remain;
                /* PCM数据读取不完整时结束播放。 */
                if (!http_read_exact(client, buf, take))
                {
                    joyinside_log_err(TAG, "WAV PCM读取失败: 剩余%u字节", (unsigned)remain);
                    ok = false;
                    break;
                }
                while (!s_test.play_stop && drv_us673_pending_bytes() >= DRV_US673_PLAY_RING_HIGH_WATER_BYTES)
                {
                    vTaskDelay(pdMS_TO_TICKS(20));
                }
                /* 未请求停止但PCM块无法送入播放环时结束播放。 */
                if (!s_test.play_stop && !drv_us673_test_play_feed(buf, (int)take))
                {
                    joyinside_log_err(TAG, "WAV PCM送入US673失败: 本块%u字节", (unsigned)take);
                    ok = false;
                    break;
                }
                /* 首块PCM成功送入后只上报一次开始播放事件。 */
                if (!*playing_reported)
                {
                    *playing_reported = true;
                    send_event("playing", "PCM playback started");
                }
                remain -= (uint32_t)take;
            }
        }
        else
        {
            /* 当前扩展块尚未跳过的字节数。 */
            uint32_t remain = size;
            while (remain && !s_test.play_stop)
            {
                /* 本次读取并丢弃的扩展块字节数。 */
                size_t take = remain > sizeof(buf) ? sizeof(buf) : remain;
                /* 扩展块读取不完整时结束解析。 */
                if (!http_read_exact(client, buf, take))
                {
                    joyinside_log_err(TAG, "WAV扩展块读取失败: 类型=%.4s 剩余%u字节",
                                      (const char *)chunk, (unsigned)remain);
                    ok = false;
                    break;
                }
                remain -= (uint32_t)take;
            }
        }
        /* 块长为奇数、解析仍有效且填充字节读取失败时终止解析。 */
        if ((size & 1U) && ok && !http_read_exact(client, buf, 1))
        {
            joyinside_log_err(TAG, "WAV块填充字节读取失败");
            ok = false;
        }
        /* data块处理结束后不再继续扫描后续块。 */
        if (data_seen)
        {
            break;
        }
    }
    /* 解析仍有效、未收到停止请求但没有data块时记录格式错误。 */
    if (ok && !s_test.play_stop && !data_seen)
    {
        joyinside_log_err(TAG, "WAV未找到data块");
    }
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return ok && data_seen && !s_test.play_stop;
}

/**
 * @brief 按“启动US673、拉取WAV、排空播放”的顺序执行下载播放。
 * @param arg 指向本轮不可变播放参数，任务结束时释放。
 * @return 无返回值。
 */
static void play_download_task(void *arg)
{
    /* 本轮下载播放的不可变参数。 */
    play_args_t *args = (play_args_t *)arg;
    /* 是否已经向客户端上报开始播放事件。 */
    bool playing_reported = false;
    send_event("downloading", args->url);
    /* 云连接刚暂停时，旧提示音或云播放可能仍在等待自己的0x020D。
     * 测试播放不抢占该所有者，而是在有界时间内等待PLAY_IDLE后重试。 */
    /* 等待测试播放启动的起始时刻。 */
    TickType_t start_wait = xTaskGetTickCount();
    /* 最近一次测试播放启动结果。 */
    esp_err_t start_err;
    do
    {
        start_err = drv_us673_test_play_start();
        /* 启动结果不是资源忙或已请求停止时结束重试。 */
        if (start_err != ESP_ERR_INVALID_STATE || s_test.play_stop)
        {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    while (xTaskGetTickCount() - start_wait < pdMS_TO_TICKS(PLAY_START_WAIT_MS));
    /* 本轮下载和播放流程是否仍成功。 */
    bool ok = start_err == ESP_OK;
    /* 测试播放启动失败时记录具体错误。 */
    if (!ok)
    {
        joyinside_log_err(TAG, "US673测试播放启动失败: %s", esp_err_to_name(start_err));
    }
    do
    {
        /* 前序步骤成功时下载并送入一轮WAV。 */
        if (ok)
        {
            ok = wav_stream_once(args->url, &playing_reported);
        }
        /* 本轮成功、启用循环且未请求停止时上报下一轮下载。 */
        if (ok && args->loop && !s_test.play_stop)
        {
            send_event("downloading", args->url);
        }
    }
    while (ok && args->loop && !s_test.play_stop);
    /* 数据送入成功且未请求停止时等待US673排空。 */
    if (ok && !s_test.play_stop)
    {
        /* US673测试播放排空结果。 */
        esp_err_t finish_err = drv_us673_test_play_finish(PLAY_DRAIN_MS);
        ok = finish_err == ESP_OK;
        /* US673未能按时排空时记录错误。 */
        if (!ok)
        {
            joyinside_log_err(TAG, "US673测试播放排空失败: %s", esp_err_to_name(finish_err));
        }
    }
    /* 下载任务返回给控制任务的结果码。 */
    play_task_result_t result = ok ? PLAY_TASK_OK : PLAY_TASK_FAILED;
    /* 流程失败且不是主动停止时执行播放恢复。 */
    if (!ok && !s_test.play_stop)
    {
        /* 失败后停止US673测试播放的结果。 */
        esp_err_t cleanup = drv_us673_test_play_stop(RECORD_ACK_MS);
        /* 停止恢复失败时升级为驱动恢复失败。 */
        if (cleanup != ESP_OK)
        {
            joyinside_log_err(TAG, "US673测试播放失败后的停止恢复失败: %s", esp_err_to_name(cleanup));
            result = PLAY_TASK_RECOVERY_FAILED; /* 由 audio_ctrl 统一复位并停掉另一个 worker。 */
        }
    }
    xSemaphoreGive(s_test.play_done);
    /* 未收到主动停止请求时向控制任务报告自然完成结果。 */
    if (!s_test.play_stop)
    {
        /* 携带播放代际和结果的完成消息。 */
        ctrl_msg_t done =
        {
            .type = CTRL_PLAY_DONE,
            .generation = args->generation,
            .mode = result,
        };
        (void)xQueueSend(s_test.queue, &done, portMAX_DELAY);
        xTaskNotify(s_test.control_task, CTRL_NOTIFY_QUEUE, eSetBits);
    }
    heap_caps_free(args);
    vTaskDeleteWithCaps(NULL);
}

/**
 * @brief 强制复位驱动并统一等待录音和播放worker退出。
 * @return true 表示驱动复位且两个 worker 都已退出，false 表示任一步失败。
 */
static bool recover_driver_and_workers(void)
{
    /* US673驱动硬复位是否成功。 */
    bool reset_ok = drv_us673_record_force_reset() == ESP_OK;
    s_test.record_stop = true;
    s_test.play_stop = true;
    s_test.play_generation++;
    /* 录音worker是否已经退出。 */
    bool record_ok = true;
    /* 播放worker是否已经退出。 */
    bool play_ok = true;
    /* 录音worker仍存在时等待其退出确认。 */
    if (s_test.record_task)
    {
        record_ok = wait_sem(s_test.record_done, WORKER_STOP_MS);
        /* 收到退出确认后清除录音任务句柄。 */
        if (record_ok)
        {
            s_test.record_task = NULL;
        }
    }
    /* 播放worker仍存在时等待其退出确认。 */
    if (s_test.play_task)
    {
        play_ok = wait_sem(s_test.play_done, PLAY_WORKER_STOP_MS);
        /* 收到退出确认后清除播放任务句柄。 */
        if (play_ok)
        {
            s_test.play_task = NULL;
        }
    }
    /* 录音worker已安全退出时关闭录音会话资源。 */
    if (record_ok)
    {
        drv_us673_record_close();
    }
    s_test.state = TEST_ERROR;
    return reset_ok && record_ok && play_ok;
}

/**
 * @brief 幂等停止录音，失败时复位驱动并保留错误态。
 * @return true 表示无需停止或录音已完整停止，false 表示停止失败。
 */
static bool stop_recording(void)
{
    /* 当前不在录音态时无需重复停止。 */
    if (s_test.state != TEST_RECORDING)
    {
        return true;
    }
    s_test.state = TEST_STOPPING;
    /* US673停止录音命令的执行结果。 */
    esp_err_t err = drv_us673_record_stop(RECORD_ACK_MS);
    /* US673停止录音失败时执行统一驱动恢复。 */
    if (err != ESP_OK)
    {
        (void)recover_driver_and_workers();
        return false;
    }
    s_test.record_stop = true;
    /* 录音worker是否在限定时间内退出。 */
    bool task_ok = wait_sem(s_test.record_done, WORKER_STOP_MS);
    /* 录音worker退出后清除任务句柄。 */
    if (task_ok)
    {
        s_test.record_task = NULL;
    }
    /* 录音worker未按时退出时进入错误态。 */
    if (!task_ok)
    {
        s_test.state = TEST_ERROR;
        return false;
    }
    drv_us673_record_close();
    s_test.state = TEST_READY;
    return true;
}

/**
 * @brief 幂等停止播放并等待下载worker退出。
 * @return true 表示无需停止或播放已完整停止，false 表示停止失败。
 */
static bool stop_playback(void)
{
    /* 当前没有播放worker时无需重复停止。 */
    if (!s_test.play_task)
    {
        return true;
    }
    s_test.play_stop = true;
    s_test.play_generation++; /* 使已排队的自然完成事件失效。 */
    /* US673停止测试播放的执行结果。 */
    esp_err_t err = drv_us673_test_play_stop(RECORD_ACK_MS);
    /* US673停止播放失败时执行统一驱动恢复。 */
    if (err != ESP_OK)
    {
        (void)recover_driver_and_workers();
        return false;
    }
    /* 播放worker是否在限定时间内退出。 */
    bool task_ok = wait_sem(s_test.play_done, PLAY_WORKER_STOP_MS);
    /* 播放worker退出后清除任务句柄。 */
    if (task_ok)
    {
        s_test.play_task = NULL;
    }
    /* 播放worker未按时退出时进入错误态。 */
    if (!task_ok)
    {
        s_test.state = TEST_ERROR;
        return false;
    }
    return true;
}

/**
 * @brief 停止当前WebSocket会话的数据面，但保留测试互斥态和HTTP服务。
 * @return true表示录音与播放均已停止且仍处于测试就绪态，false表示会话清理失败。
 */
static bool stop_client_session(void)
{
    bool record_ok = stop_recording(); /* 当前客户端录音是否已完整停止。 */
    bool play_ok = stop_playback();    /* 当前客户端播放是否已完整停止。 */
    /* 任一数据面未完成清理时保留错误状态并拒绝新客户端。 */
    if (!record_ok || !play_ok)
    {
        return false;
    }
    return s_test.state == TEST_READY;
}

/**
 * @brief 申请US673并暂停云服务，失败时按实际结果回滚。
 * @return true表示成功进入测试态，false表示准入、占用或云暂停失败。
 */
static bool enter_mode(void)
{
    /* 当前不是正常业务态时禁止重复进入测试模式。 */
    if (s_test.state != TEST_NORMAL)
    {
        return false;
    }
    s_test.state = TEST_ENTERING;
    /* 首次云侧准入失败、US673占用失败或占用后的二次准入失败时回滚占用。 */
    if (!iot_service_allows_audio_test() || drv_us673_record_reserve() != ESP_OK ||
        !iot_service_allows_audio_test())
    {
        drv_us673_record_release();
        s_test.state = TEST_NORMAL;
        return false;
    }
    s_test.wake_before = drv_us673_get_wake_enable();
    drv_us673_set_wake_enable(false);
    /* AI云暂停失败或IoT云暂停失败时恢复全部正常业务资源。 */
    if (ai_cloud_set_suspended(true) != ESP_OK || iot_service_set_suspended(true) != ESP_OK)
    {
        /* IoT云恢复结果。 */
        esp_err_t iot_restore = iot_service_set_suspended(false);
        /* AI云恢复结果。 */
        esp_err_t ai_restore = ai_cloud_set_suspended(false);
        drv_us673_set_wake_enable(s_test.wake_before);
        drv_us673_record_release();
        /* IoT云与AI云均恢复成功时回到正常业务态。 */
        if (iot_restore == ESP_OK && ai_restore == ESP_OK)
        {
            s_test.state = TEST_NORMAL;
        }
        else
        {
            joyinside_log_err(TAG, "进入录音回滚失败: iot=%s ai=%s",
                              esp_err_to_name(iot_restore), esp_err_to_name(ai_restore));
            s_test.state = TEST_ERROR;
        }
        return false;
    }
    s_test.state = TEST_READY;
    return true;
}

/**
 * @brief 确保当前会话已进入可配置和录音的测试态。
 * @return true表示原本已就绪或已成功自动进入，false表示当前状态不可进入。
 */
static bool ensure_ready(void)
{
    /* 正常业务态收到网站configure时自动申请录音资源。 */
    if (s_test.state == TEST_NORMAL)
    {
        return enter_mode();
    }
    return s_test.state == TEST_READY;
}

/**
 * @brief 停止数据面并恢复唤醒和云服务。
 * @return true表示已经恢复正常业务态，false表示停止或恢复不完整。
 */
static bool exit_mode(void)
{
    /* 当前正在录音且停止录音失败时终止退出。 */
    if (s_test.state == TEST_RECORDING && !stop_recording())
    {
        return false;
    }
    /* 测试播放未能完整停止时终止退出。 */
    if (!stop_playback())
    {
        return false;
    }
    /* 已处于错误态时先执行驱动和worker恢复。 */
    if (s_test.state == TEST_ERROR)
    {
        /* 驱动或任一worker恢复失败时保留错误态。 */
        if (!recover_driver_and_workers())
        {
            return false;
        }
        s_test.state = TEST_READY;
    }
    /* 已处于正常业务态时无需重复恢复。 */
    if (s_test.state == TEST_NORMAL)
    {
        return true;
    }
    /* 不是可退出的就绪态时拒绝推进状态。 */
    if (s_test.state != TEST_READY)
    {
        return false;
    }
    s_test.state = TEST_EXITING;
    drv_us673_set_wake_enable(s_test.wake_before);
    /* IoT云恢复结果。 */
    esp_err_t iot = iot_service_set_suspended(false);
    /* AI云恢复结果。 */
    esp_err_t ai = ai_cloud_set_suspended(false);
    /* IoT云和AI云都恢复成功时释放US673占用。 */
    if (iot == ESP_OK && ai == ESP_OK)
    {
        drv_us673_record_release();
        s_test.state = TEST_NORMAL;
    }
    else
    {
        /* 任一云链恢复失败都回滚到完整测试隔离态，避免一侧云已恢复而US673仍被测试占用。 */
        (void)iot_service_set_suspended(true);
        (void)ai_cloud_set_suspended(true);
        drv_us673_set_wake_enable(false);
        s_test.state = TEST_ERROR;
    }
    return s_test.state == TEST_NORMAL;
}

/**
 * @brief 启动仅允许一个客户端的WebSocket控制服务。
 * @return true表示服务和路由均启动成功，false表示清理、启动或注册失败。
 */
static bool server_start(void)
{
    /* 存在残留服务且无法停止时禁止创建新服务。 */
    if (s_test.server && !server_stop())
    {
        return false;
    }
    /* HTTP服务启动配置。 */
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = TEST_PORT;
    config.ctrl_port = TEST_PORT + 1;
    config.max_open_sockets = 2;
    config.stack_size = 6144;
    config.close_fn = ws_close;
    /* HTTP服务启动结果。 */
    esp_err_t start_err = httpd_start(&s_test.server, &config);
    /* HTTP服务启动失败时返回错误。 */
    if (start_err != ESP_OK)
    {
        joyinside_log_err(TAG, "录音HTTP服务启动失败: %s", esp_err_to_name(start_err));
        return false;
    }
    /* WebSocket路由注册失败时停止刚启动的HTTP服务。 */
    if (httpd_register_uri_handler(s_test.server, &k_ws_uri) != ESP_OK)
    {
        joyinside_log_err(TAG, "录音WebSocket路由注册失败");
        /* 路由注册失败后的HTTP服务也无法停止时记录清理错误。 */
        if (!server_stop())
        {
            joyinside_log_err(TAG, "路由注册失败后的HTTP服务清理失败");
        }
        return false;
    }
    return true;
}

/**
 * @brief 停止HTTP服务并在成功后清除句柄和会话代际。
 * @return true表示服务未启动或已停止，false表示底层停止失败。
 */
static bool server_stop(void)
{
    /* HTTP服务未启动时无需重复停止。 */
    if (!s_test.server)
    {
        return true;
    }
    /* 待停止的HTTP服务句柄。 */
    httpd_handle_t server = s_test.server;
    /* HTTP服务停止结果。 */
    esp_err_t err = httpd_stop(server);
    /* 底层停止失败时保留当前服务句柄供后续重试。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "录音HTTP服务停止失败: %s", esp_err_to_name(err));
        return false;
    }
    s_test.server = NULL;
    s_test.ws_generation++;
    s_test.client_fd = -1;
    return true;
}

/**
 * @brief 生成AT响应状态快照。
 * @param result 本次控制命令的结果码。
 * @return 当前服务启用状态、地址和端口快照。
 */
static audio_test_server_status_t make_status(audio_test_result_t result)
{
    /* 返回给AT层的服务状态快照。 */
    audio_test_server_status_t status =
    {
        .result = result,
        .enabled = s_test.enabled,
        .port = s_test.enabled ? TEST_PORT : 0,
    };
    /* 服务已启用时才填写当前IPv4地址。 */
    if (s_test.enabled)
    {
        /* Wi-Fi管理器当前IPv4地址字符串。 */
        const char *ip = wifi_manager_get_ip();
        /* 已取得IPv4地址时转换为网络字节序。 */
        if (ip)
        {
            (void)inet_pton(AF_INET, ip, &status.ipv4);
        }
    }
    return status;
}

/**
 * @brief 在当前就绪态启动US673录音与四通道WS发送任务。
 * @param error 返回失败原因字符串的地址，成功时写入NULL。
 * @return true表示录音与发送任务均已启动，false表示已完成必要回滚。
 */
static bool start_recording_data(const char **error)
{
    *error = NULL;
    /* 非就绪状态不允许开始录音。 */
    if (s_test.state != TEST_READY)
    {
        *error = "record start failed";
        return false;
    }
    s_test.state = TEST_STARTING;
    /* US673录音通道的打开结果。 */
    esp_err_t open_err = drv_us673_record_open();
    /* 录音通道打开失败时关闭通道并恢复就绪状态。 */
    if (open_err != ESP_OK)
    {
        drv_us673_record_close();
        s_test.state = TEST_READY;
        *error = "record open failed";
        return false;
    }
    /* US673录音启动命令的执行结果。 */
    esp_err_t start_err = drv_us673_record_start((drv_us673_record_mode_t)s_test.mode, RECORD_ACK_MS);
    /* 录音启动失败时停止并清理已打开的录音资源。 */
    if (start_err != ESP_OK)
    {
        /* 录音启动失败后的停止清理结果。 */
        esp_err_t cleanup = drv_us673_record_stop(RECORD_ACK_MS);
        /* 停止清理成功时关闭录音通道并恢复就绪状态。 */
        if (cleanup == ESP_OK)
        {
            drv_us673_record_close();
            s_test.state = TEST_READY;
        }
        else
        {
            (void)recover_driver_and_workers();
        }
        *error = "record start failed";
        return false;
    }
    s_test.record_stop = false;
    s_test.up_frames = s_test.up_bytes = s_test.sequence_gaps = 0;
    s_test.ws_errors = 0;
    s_test.last_stats_us = esp_timer_get_time();
    s_test.sequence_valid = false;
    s_test.state = TEST_RECORDING;
    /* 发送任务创建失败时停止录音并恢复相关资源。 */
    if (app_task_create(&k_record_task_spec, NULL, &s_test.record_task) != ESP_OK)
    {
        /* 发送任务创建失败后的录音停止结果。 */
        esp_err_t cleanup = drv_us673_record_stop(RECORD_ACK_MS);
        /* 录音停止成功时关闭录音通道并恢复就绪状态。 */
        if (cleanup == ESP_OK)
        {
            drv_us673_record_close();
            s_test.state = TEST_READY;
        }
        else
        {
            (void)recover_driver_and_workers();
        }
        *error = "sender start failed";
        return false;
    }
    return true;
}

/**
 * @brief 在就绪或录音态启动当前URL对应的WAV下载播放任务。
 * @param msg 携带URL、循环标记及命令上下文的控制消息。
 * @param error 返回失败原因字符串的地址，成功时写入NULL。
 * @return true表示播放任务已创建，false表示参数状态或资源不足。
 */
static bool start_playback_data(const ctrl_msg_t *msg, const char **error)
{
    *error = NULL;
    /* 状态既非就绪也非录音，或已有播放任务时拒绝新播放。 */
    if ((s_test.state != TEST_READY && s_test.state != TEST_RECORDING) || s_test.play_task)
    {
        *error = "busy";
        return false;
    }
    /* 播放参数仅供下载任务使用，固定从PSRAM分配。 */
    play_args_t *args = heap_caps_calloc(1, sizeof(*args), MALLOC_CAP_SPIRAM);
    /* 播放参数内存分配失败时返回内存不足。 */
    if (!args)
    {
        *error = "no memory";
        return false;
    }
    memcpy(args->url, msg->url, sizeof(args->url));
    args->loop = msg->loop;
    args->generation = ++s_test.play_generation;
    s_test.play_stop = false;
    while (xSemaphoreTake(s_test.play_done, 0) == pdTRUE)
    {
    }
    /* 下载任务创建失败时释放参数并返回失败。 */
    if (app_task_create(&k_play_task_spec, args, &s_test.play_task) != ESP_OK)
    {
        heap_caps_free(args);
        *error = "download start failed";
        return false;
    }
    return true;
}

/**
 * @brief 串行处理录音测试控制消息，并按消息类型推进服务、录音与播放状态。
 * @param msg 待处理的控制消息，携带命令类型、参数、请求标识及状态回调信息。
 * @return 无返回值。
 */
static void handle_control(const ctrl_msg_t *msg)
{
    switch (msg->type)
    {
        case CTRL_ENABLE_ON_NET:
        {
            /* 已有等待网络的启服请求时拒绝重复请求，保持单一结果回调。 */
            if (s_test.enable_cb)
            {
                audio_test_server_status_t status = make_status(AUDIO_TEST_RESULT_BUSY); /* 重复启服请求的忙状态。 */
                msg->status_cb(&status, msg->status_ctx);
                break;
            }
            /* 正常业务态收到0x0FEE时立即进入测试互斥态。 */
            if (s_test.state == TEST_NORMAL && !enter_mode())
            {
                audio_test_server_status_t status = make_status(AUDIO_TEST_RESULT_START_FAIL); /* 进入测试互斥态失败的最终状态。 */
                atomic_store(&s_enable_on_net_requested, false);
                msg->status_cb(&status, msg->status_ctx);
                break;
            }
            /* 当前状态不是可等待网络的就绪态时拒绝启服。 */
            if (s_test.state != TEST_READY)
            {
                audio_test_server_status_t status = make_status(AUDIO_TEST_RESULT_BUSY); /* 非就绪状态下的最终忙状态。 */
                atomic_store(&s_enable_on_net_requested, false);
                msg->status_cb(&status, msg->status_ctx);
                break;
            }
            /* Wi-Fi连接已经失败时恢复正常业务并返回最终失败。 */
            if (wifi_manager_is_failed())
            {
                bool restored = exit_mode(); /* 连接失败后的正常业务恢复结果。 */
                audio_test_server_status_t status = make_status(
                    restored ? AUDIO_TEST_RESULT_START_FAIL : AUDIO_TEST_RESULT_CLEANUP_FAIL); /* 联网失败对应的最终状态。 */
                atomic_store(&s_enable_on_net_requested, false);
                msg->status_cb(&status, msg->status_ctx);
                break;
            }
            /* 网络已经取得IP时启动服务，并在失败时恢复正常业务。 */
            if (wifi_manager_is_connected())
            {
                audio_test_result_t result = AUDIO_TEST_RESULT_OK; /* 单次启服流程的最终结果。 */
                /* 服务尚未启用时启动HTTP服务，并复核启动期间网络没有断开。 */
                if (!s_test.enabled)
                {
                    bool started = server_start(); /* 本次HTTP服务启动结果。 */
                    /* HTTP服务启动失败时恢复正常业务。 */
                    if (!started)
                    {
                        bool restored = exit_mode(); /* HTTP启动失败后的正常业务恢复结果。 */
                        result = restored ? AUDIO_TEST_RESULT_START_FAIL : AUDIO_TEST_RESULT_CLEANUP_FAIL;
                    }
                    /* HTTP启动期间网络已断开时清理服务和测试互斥态。 */
                    else if (!wifi_manager_is_connected())
                    {
                        bool restored = exit_mode();             /* 网络竞态下的正常业务恢复结果。 */
                        bool server_stopped = restored && server_stop(); /* 网络竞态下的HTTP服务停止结果。 */
                        result = (restored && server_stopped) ?
                            AUDIO_TEST_RESULT_START_FAIL : AUDIO_TEST_RESULT_CLEANUP_FAIL;
                    }
                    /* HTTP服务启动完成且网络仍可用时确认服务启用。 */
                    else
                    {
                        s_test.enabled = true;
                    }
                }
                audio_test_server_status_t status = make_status(result); /* 返回给0x0FEE的唯一最终状态。 */
                atomic_store(&s_enable_on_net_requested, false);
                msg->status_cb(&status, msg->status_ctx);
                break;
            }
            s_test.enable_cb = msg->status_cb;
            s_test.enable_ctx = msg->status_ctx;
            break;
        }
        case CTRL_ENABLE:
        {
            /* 启停命令的处理结果。 */
            audio_test_result_t result = AUDIO_TEST_RESULT_OK;
            /* 模式值超出关闭和启用范围时判定参数非法。 */
            if (msg->mode > 1)
            {
                result = AUDIO_TEST_RESULT_BAD_ARG;
            }
            /* 请求启用且服务已经启用时直接返回成功。 */
            else if (msg->mode == 1 && s_test.enabled)
            {
                result = AUDIO_TEST_RESULT_OK;
            }
            /* 请求关闭、服务未启用、HTTP句柄为空且状态已恢复正常时直接返回成功。 */
            else if (msg->mode == 0 && !s_test.enabled && !s_test.server &&
                     s_test.state == TEST_NORMAL)
            {
                result = AUDIO_TEST_RESULT_OK;
            }
            /* 请求启用且尚未启用时启动HTTP服务。 */
            else if (msg->mode == 1)
            {
                /* Wi-Fi尚未连接时不能启动录音测试服务。 */
                if (!wifi_manager_is_connected())
                {
                    result = AUDIO_TEST_RESULT_NO_NETWORK;
                }
                /* 网络可用但HTTP服务启动失败时返回启动失败。 */
                else if (!server_start())
                {
                    result = AUDIO_TEST_RESULT_START_FAIL;
                }
                else
                {
                    s_test.enabled = true;
                }
            }
            else
            {
                /* 先恢复录音资源，再停止HTTP服务；任一步失败都保留enabled供AT重试清理。 */
                /* 录音测试模式的退出结果。 */
                bool mode_ok = exit_mode();
                /* 模式退出成功后HTTP服务的停止结果。 */
                bool server_ok = mode_ok && server_stop();
                /* 模式退出失败或HTTP服务停止失败时返回清理失败。 */
                if (!mode_ok || !server_ok)
                {
                    result = AUDIO_TEST_RESULT_CLEANUP_FAIL;
                }
                else
                {
                    s_test.enabled = false;
                }
            }
            /* 返回给启停请求方的最终状态快照。 */
            audio_test_server_status_t final_status = make_status(result);
            /* 消息携带状态回调时回传最终状态。 */
            if (msg->status_cb)
            {
                msg->status_cb(&final_status, msg->status_ctx);
            }
            break;
        }
        case CTRL_CONFIGURE:
            /* 正常业务态由首条configure自动进入；就绪后更新录音模式。 */
            if (ensure_ready())
            {
                s_test.mode = msg->mode;
                s_test.mono_output = false;
                /* 网站显式给出0～100音量时应用同量纲的US673播放音量。 */
                if (msg->has_volume)
                {
                    drv_us673_set_volume(msg->volume);
                }
                send_response_cmd(msg->request_id, msg->command, true, "configured");
                send_event("entered", "cloud suspended");
            }
            else
            {
                send_response_cmd(msg->request_id, msg->command, false, "busy");
            }
            break;
        case CTRL_ENTER:
            send_response_cmd(msg->request_id, msg->command, enter_mode(), s_test.state == TEST_READY ? "entered" : "enter failed");
            /* 进入流程结束后处于就绪状态时通知云端已暂停。 */
            if (s_test.state == TEST_READY)
            {
                send_event("entered", "cloud suspended");
            }
            break;
        case CTRL_RECORD_START:
        {
            /* 普通录音始终恢复网站MRNN四通道输出，避免继承上一轮AFE单声道。 */
            s_test.mono_output = false;
            /* 录音启动失败时返回给客户端的稳定原因。 */
            const char *error;
            /* 录音和发送任务任一步启动失败时返回错误。 */
            if (!start_recording_data(&error))
            {
                send_response_cmd(msg->request_id, msg->command, false, error);
                break;
            }
            send_response_cmd(msg->request_id, msg->command, true, "recording");
            send_event("recording_started", "raw MRNN stream started");
            break;
        }
        case CTRL_RECORD_STOP:
        {
            /* 录音停止及资源清理结果。 */
            bool ok = stop_recording();
            /* 录音成功停止时发送最终统计数据。 */
            if (ok)
            {
                send_stats(true);
            }
            send_response_cmd(msg->request_id, msg->command, ok, ok ? "stopped" : "cleanup failed");
            send_event(ok ? "recording_stopped" : "error", ok ? "recording resources released" : "US673 recovery failed");
            break;
        }
        case CTRL_PLAY_START:
        {
            /* 播放任务创建失败时返回给客户端的稳定原因。 */
            const char *error;
            /* 当前状态或资源不允许播放时拒绝启动。 */
            bool ok = start_playback_data(msg, &error);
            send_response_cmd(msg->request_id, msg->command, ok, ok ? "playback accepted" : error);
            break;
        }
        case CTRL_PLAY_STOP:
        {
            /* 播放停止及资源清理结果。 */
            bool ok = stop_playback();
            send_response_cmd(msg->request_id, msg->command, ok, ok ? "playback stopped" : "cleanup failed");
            send_event(ok ? "stopped" : "error", ok ? "stopped" : "US673 recovery failed");
            break;
        }
        case CTRL_DUPLEX_START:
        {
            /* 双工录音启动失败时返回给客户端的稳定原因。 */
            const char *record_error = NULL;
            /* 双工播放启动失败时返回给客户端的稳定原因。 */
            const char *play_error = NULL;
            /* 网站未先configure时仍尝试进入测试态；进入成功后按AFE选择录音来源。 */
            bool ready = ensure_ready();
            if (ready)
            {
                s_test.mode = msg->mode;
                s_test.mono_output = msg->mono_output;
            }
            /* 测试态未就绪或录音启动失败时不启动播放。 */
            bool record_ok = ready && start_recording_data(&record_error);
            /* 录音已经启动时才启动同一轮URL播放。 */
            bool play_ok = record_ok && start_playback_data(msg, &play_error);
            /* 播放任务创建失败时立即停止已经启动的录音，避免留下半套双工流程。 */
            if (record_ok && !play_ok)
            {
                (void)stop_recording();
            }
            /* 录音和播放均启动成功时返回统一双工响应及录音状态事件。 */
            if (play_ok)
            {
                send_response_cmd(msg->request_id, msg->command, true, "duplex accepted");
                send_event("recording_started", "raw MRNN stream started");
            }
            else
            {
                send_response_cmd(msg->request_id, msg->command, false,
                                  record_error ? record_error : (play_error ? play_error : "enter failed"));
            }
            break;
        }
        case CTRL_DUPLEX_STOP:
        {
            /* 双工停止先结束播放，避免录音资源先释放影响播放收尾。 */
            bool play_ok = stop_playback();
            /* 先停稳播放，再停止录音并发送最终统计。 */
            bool record_ok = play_ok && stop_recording();
            /* 双工录音成功停止时立即发送最终质量统计。 */
            if (record_ok)
            {
                send_stats(true);
            }
            send_response_cmd(msg->request_id, msg->command, record_ok,
                              record_ok ? "duplex stopped" : "cleanup failed");
            send_event(record_ok ? "recording_stopped" : "error",
                       record_ok ? "duplex resources released" : "US673 recovery failed");
            break;
        }
        case CTRL_PLAY_DONE:
            /* 完成消息属于当前播放代际时才处理任务结果。 */
            if (msg->generation == s_test.play_generation)
            {
                /* 播放任务报告恢复失败时重置驱动及工作任务。 */
                if (msg->mode == PLAY_TASK_RECOVERY_FAILED)
                {
                    (void)recover_driver_and_workers();
                }
                else
                {
                    s_test.play_task = NULL;
                }
                send_event(msg->mode == PLAY_TASK_OK ? "completed" : "error",
                           msg->mode == PLAY_TASK_OK ? "WAV drained" : "download or WAV failed");
            }
            break;
        case CTRL_EXIT:
        {
            /* WS退出只结束本客户端的数据面，测试互斥态由0x0FEE/00统一结束。 */
            bool session_ok = stop_client_session(); /* 当前客户端会话的清理结果。 */
            send_response_cmd(msg->request_id, msg->command, session_ok,
                              session_ok ? "session stopped" : "cleanup failed");
            /* 会话清理成功时告知客户端测试隔离和HTTP服务仍保留。 */
            if (session_ok)
            {
                send_event("exited", "session stopped; test isolation retained");
            }
            break;
        }
        case CTRL_NETWORK_DOWN:
        {
            audio_test_status_cb_t enable_cb = s_test.enable_cb; /* 等待网络的单次启服结果回调。 */
            void *enable_ctx = s_test.enable_ctx;                /* 等待网络的启服回调上下文。 */
            bool cleanup_ok = true;                              /* 断网后的测试资源是否完整恢复。 */
            s_test.enable_cb = NULL;
            s_test.enable_ctx = NULL;
            atomic_store(&s_enable_on_net_requested, false);
            /* 服务仍启用或状态尚未恢复正常时执行断网清理。 */
            if (s_test.enabled || s_test.state != TEST_NORMAL)
            {
                /* 断网后的测试模式退出结果。 */
                bool mode_ok = exit_mode();
                /* 模式退出成功后HTTP服务的停止结果。 */
                bool server_ok = mode_ok && server_stop();
                cleanup_ok = mode_ok && server_ok;
                /* 测试模式退出且HTTP服务停止均成功时清除启用标记。 */
                if (cleanup_ok)
                {
                    s_test.enabled = false;
                }
                else
                {
                    joyinside_log_err(TAG, "网络断开后的录音服务清理失败: mode=%d server=%d",
                                       mode_ok, server_ok);
                    /* 测试模式退出失败时将服务状态标记为错误。 */
                    if (!mode_ok)
                    {
                        s_test.state = TEST_ERROR;
                    }
                }
            }
            /* 单次启服仍在等待网络时返回唯一的最终失败响应。 */
            if (enable_cb)
            {
                audio_test_server_status_t status = make_status(
                    cleanup_ok ? AUDIO_TEST_RESULT_START_FAIL : AUDIO_TEST_RESULT_CLEANUP_FAIL); /* 联网失败及清理结果。 */
                enable_cb(&status, enable_ctx);
            }
            break;
        }
        case CTRL_CLIENT_CLOSED:
        {
            /* 客户端关闭后仅清理数据面，继续屏蔽唤醒和云业务直到0x0FEE/00。 */
            bool session_ok = stop_client_session(); /* 断开客户端的数据面清理结果。 */
            /* 本次会话清理成功时重新开放单客户端连接槽位。 */
            if (session_ok)
            {
                s_test.client_fd = -1;
            }
            else
            {
                joyinside_log_err(TAG, "客户端断开后的录音会话清理失败");
                s_test.state = TEST_ERROR;
                /* 保留-2占位，避免恢复不完整时新客户端进入。 */
            }
            break;
        }
    }
}

/* 网络中断时执行断网清理。 */
static void control_task_handle_network_down(void)
{
    ctrl_msg_t down =
    {
        .type = CTRL_NETWORK_DOWN,
    }; /* 网络中断控制消息。 */

    handle_control(&down);
}

/* 客户端关闭时清理当前会话的数据面。 */
static void control_task_handle_client_closed(void)
{
    ctrl_msg_t closed =
    {
        .type = CTRL_CLIENT_CLOSED,
    }; /* 客户端关闭控制消息。 */

    handle_control(&closed);
}

/* 消息是否为带回调的启服请求：普通启停或等待网络的单次启服。 */
static bool is_enable_request_with_cb(const ctrl_msg_t *msg)
{
    return (msg->type == CTRL_ENABLE || msg->type == CTRL_ENABLE_ON_NET) && msg->status_cb;
}

/* 终止通知丢弃启服请求时回给 AT 的最终结果。 */
static audio_test_result_t dropped_enable_result(ctrl_type_t type)
{
    return type == CTRL_ENABLE_ON_NET ? AUDIO_TEST_RESULT_START_FAIL : AUDIO_TEST_RESULT_BUSY;
}

/* 丢弃终止通知到达后队列里的旧命令；带回调的启服请求必须回最终状态。 */
static void control_task_drop_queued(void)
{
    ctrl_msg_t msg; /* 当前从控制队列取出的消息。 */

    while (xQueueReceive(s_test.queue, &msg, 0) == pdTRUE)
    {
        /* 不带回调的命令直接丢弃，AT 层不需要回复。 */
        if (!is_enable_request_with_cb(&msg))
        {
            continue;
        }
        audio_test_server_status_t status = make_status(dropped_enable_result(msg.type)); /* 被丢弃请求的最终状态。 */
        atomic_store(&s_enable_on_net_requested, false);
        msg.status_cb(&status, msg.status_ctx);
    }
}

/* 通知位里带网络中断或客户端关闭时返回 true。 */
static bool control_task_is_terminal(uint32_t bits)
{
    return (bits & (CTRL_NOTIFY_NETWORK | CTRL_NOTIFY_CLOSE)) != 0;
}

/* 按通知位先处理网络中断，再处理客户端关闭。 */
static void control_task_handle_terminal(uint32_t bits)
{
    /* 收到网络中断通知时先做网络清理。 */
    if (bits & CTRL_NOTIFY_NETWORK)
    {
        control_task_handle_network_down();
    }
    /* 收到客户端关闭通知时再做连接清理。 */
    if (bits & CTRL_NOTIFY_CLOSE)
    {
        control_task_handle_client_closed();
    }
}

/* 网络就绪时复用控制消息补完等待中的单次启服请求。 */
static void control_task_handle_net_ready(uint32_t bits)
{
    /* 没收到就绪通知或没有等待中的回调时无事可做。 */
    if (!(bits & CTRL_NOTIFY_NET_READY) || !s_test.enable_cb)
    {
        return;
    }
    ctrl_msg_t enable =
    {
        .type = CTRL_ENABLE_ON_NET,
        .status_cb = s_test.enable_cb,
        .status_ctx = s_test.enable_ctx,
    }; /* 网络就绪后携带原始 0x0FEE 结果回调的控制消息。 */

    s_test.enable_cb = NULL;
    s_test.enable_ctx = NULL;
    handle_control(&enable);
}

/* 消费队列里的控制命令，旧连接代际的 WS 命令直接丢弃。 */
static void control_task_handle_queue(void)
{
    ctrl_msg_t msg; /* 当前从控制队列取出的消息。 */

    while (xQueueReceive(s_test.queue, &msg, 0) == pdTRUE)
    {
        /* WebSocket 命令来自旧连接代际时直接丢弃。 */
        if (msg.ws_command && msg.ws_generation != s_test.ws_generation)
        {
            continue;
        }
        handle_control(&msg);
    }
}

/* 控制任务：先处理终止通知，再补完启服请求，最后消费普通命令。 */
static void control_task(void *arg)
{
    (void)arg;

    for (;;)
    {
        uint32_t bits = 0; /* 本轮收到的任务通知位。 */
        (void)xTaskNotifyWait(0, UINT32_MAX, &bits, portMAX_DELAY);

        /* 第 1 步：网络中断与客户端关闭先处理。 */
        control_task_handle_terminal(bits);
        /* 第 2 步：终止通知到达后丢掉队列里的旧命令，本轮不再消费。 */
        if (control_task_is_terminal(bits))
        {
            control_task_drop_queued();
            continue;
        }
        /* 第 3 步：网络就绪时补完等待中的单次启服。 */
        control_task_handle_net_ready(bits);
        /* 第 4 步：消费普通控制命令。 */
        control_task_handle_queue();
    }
}

/**
 * @brief 非阻塞投递控制消息，并唤醒唯一控制任务处理队列。
 * @param msg 待投递的控制消息。
 * @return true表示消息已成功入队；false表示队列不可用或已满。
 */
static bool queue_command(ctrl_msg_t *msg)
{
    /* 控制消息是否已成功进入队列。 */
    bool queued = s_test.queue && xQueueSend(s_test.queue, msg, 0) == pdTRUE;
    /* 消息已入队且控制任务已创建时，通知控制任务取队列。 */
    if (queued && s_test.control_task)
    {
        xTaskNotify(s_test.control_task, CTRL_NOTIFY_QUEUE, eSetBits);
    }
    return queued;
}

/**
 * @brief 处理WebSocket握手和JSON命令，仅负责校验、组包并投递控制消息。
 * @param req HTTP服务器传入的WebSocket请求。
 * @return ESP_OK表示请求已处理；ESP_FAIL表示连接或帧无效；其他错误表示接收或内存分配失败。
 */
static esp_err_t ws_handler(httpd_req_t *req)
{
    /* 当前请求对应的客户端套接字。 */
    int fd = httpd_req_to_sockfd(req);
    /* 当前请求是WebSocket握手请求时，建立或确认唯一客户端。 */
    if (req->method == HTTP_GET)
    {
        /* 已有其他客户端连接且其套接字不同于当前客户端时，拒绝新连接。 */
        if (s_test.client_fd != -1 && s_test.client_fd != fd)
        {
            httpd_resp_set_status(req, "503 Service Unavailable");
            httpd_resp_sendstr(req, "one client only");
            return ESP_FAIL;
        }
        /* 当前没有已登记客户端时，推进连接代际以隔离旧命令。 */
        if (s_test.client_fd == -1)
        {
            s_test.ws_generation++;
        }
        s_test.client_fd = fd;
        send_event("connected", "acoustic test ready");
        return ESP_OK;
    }
    /* 接收当前命令时对应的连接代际。 */
    uint32_t request_generation = s_test.ws_generation;
    /* WebSocket帧的接收描述。 */
    httpd_ws_frame_t frame =
    {
        0
    };
    /* 帧头接收失败、负载超过上限或帧类型不是文本时，拒绝该帧。 */
    if (httpd_ws_recv_frame(req, &frame, 0) != ESP_OK ||
        frame.len > 1024 ||
        frame.type != HTTPD_WS_TYPE_TEXT)
    {
        return ESP_FAIL;
    }
    /* 用于接收JSON文本及结尾空字符的PSRAM缓冲区。 */
    char *payload = heap_caps_malloc(frame.len + 1, MALLOC_CAP_SPIRAM);
    /* 内存分配失败时返回内存不足。 */
    if (!payload)
    {
        return ESP_ERR_NO_MEM;
    }
    frame.payload = (uint8_t *)payload;
    /* 帧负载的接收结果。 */
    esp_err_t err = httpd_ws_recv_frame(req, &frame, frame.len);
    /* 帧负载接收失败时释放缓冲区并透传错误。 */
    if (err != ESP_OK)
    {
        heap_caps_free(payload);
        return err;
    }
    payload[frame.len] = 0;
    /* JSON命令的根对象。 */
    cJSON *root = cJSON_Parse(payload);
    heap_caps_free(payload);
    /* 请求标识字段。 */
    cJSON *id = root ? cJSON_GetObjectItem(root, "request_id") : NULL;
    /* 命令名称字段。 */
    cJSON *cmd = root ? cJSON_GetObjectItem(root, "command") : NULL;
    /* 命令参数对象。 */
    cJSON *params = root ? cJSON_GetObjectItem(root, "params") : NULL;
    /* 根据JSON命令构造的控制消息。 */
    ctrl_msg_t msg =
    {
        0
    };
    /* 命令字段不是字符串，或可选请求标识类型非法时返回请求错误。 */
    if (!cJSON_IsString(cmd) || (id && !cJSON_IsString(id) && !cJSON_IsNumber(id)))
    {
        cJSON_Delete(root);
        send_response_cmd("", "", false, "bad request");
        return ESP_OK;
    }
    /* 请求标识是字符串时，按原字符串写入控制消息。 */
    if (cJSON_IsString(id))
    {
        snprintf(msg.request_id, sizeof(msg.request_id), "%s", id->valuestring);
    }
    /* 请求标识是数字时，按整数文本写入控制消息。 */
    else if (cJSON_IsNumber(id))
    {
        snprintf(msg.request_id, sizeof(msg.request_id), "%.0f", id->valuedouble);
    }
    snprintf(msg.command, sizeof(msg.command), "%s", cmd->valuestring);
    /* 命令为configure时，按网站四通道参数校验并读取JOYTOOL可选模式。 */
    if (!strcmp(cmd->valuestring, "configure"))
    {
        /* 网站配置中的固定采样率。 */
        cJSON *sample_rate = cJSON_IsObject(params) ? cJSON_GetObjectItem(params, "sample_rate") : NULL;
        /* 网站配置中的固定位深。 */
        cJSON *bits = cJSON_IsObject(params) ? cJSON_GetObjectItem(params, "bits_per_sample") : NULL;
        /* 网站配置中的固定输出通道数。 */
        cJSON *channels = cJSON_IsObject(params) ? cJSON_GetObjectItem(params, "channels") : NULL;
        /* 网站配置中的通道排列名称。 */
        cJSON *channel_type = cJSON_IsObject(params) ? cJSON_GetObjectItem(params, "channel_type") : NULL;
        /* 网站配置中的0～100播放音量，可省略以保留设备当前值。 */
        cJSON *volume = cJSON_IsObject(params) ? cJSON_GetObjectItem(params, "volume") : NULL;
        /* JOYTOOL扩展的底层双通道来源；网站不传时默认原声加AEC参考。 */
        cJSON *joytool_mode = cJSON_IsObject(params) ? cJSON_GetObjectItem(params, "joytool_mode") : NULL;
        /* MRMN要求第二个物理麦克风，本设备不存在该数据源。 */
        if (cJSON_IsString(channel_type) && strcmp(channel_type->valuestring, "MRMN") == 0)
        {
            cJSON_Delete(root);
            send_response_cmd(msg.request_id, msg.command, false, "second microphone unsupported");
            return ESP_OK;
        }
        /* 采样率、位深、通道数或排列不符合网站统一格式时拒绝配置。 */
        if (!cJSON_IsNumber(sample_rate) || sample_rate->valueint != 16000 ||
            !cJSON_IsNumber(bits) || bits->valueint != 16 ||
            !cJSON_IsNumber(channels) || channels->valueint != RECORD_OUTPUT_CHANNELS ||
            !cJSON_IsString(channel_type) || strcmp(channel_type->valuestring, "MRNN") != 0)
        {
            cJSON_Delete(root);
            send_response_cmd(msg.request_id, msg.command, false, "only 16000/16bit/4ch MRNN supported");
            return ESP_OK;
        }
        /* 网站音量存在但不是0～100整数时拒绝配置。 */
        if (volume &&
            (!cJSON_IsNumber(volume) || volume->valuedouble != volume->valueint ||
             volume->valueint < 0 || volume->valueint > 100))
        {
            cJSON_Delete(root);
            send_response_cmd(msg.request_id, msg.command, false, "volume must be 0..100");
            return ESP_OK;
        }
        /* 可选JOYTOOL模式存在但不是1或2时拒绝配置。 */
        if (joytool_mode &&
            (!cJSON_IsNumber(joytool_mode) ||
             (joytool_mode->valueint != 1 && joytool_mode->valueint != 2)))
        {
            cJSON_Delete(root);
            send_response_cmd(msg.request_id, msg.command, false, "joytool_mode must be 1 or 2");
            return ESP_OK;
        }
        msg.type = CTRL_CONFIGURE;
        msg.mode = cJSON_IsNumber(joytool_mode) ? (uint8_t)joytool_mode->valueint : DRV_US673_RECORD_RAW_REF;
        msg.has_volume = cJSON_IsNumber(volume);
        msg.volume = msg.has_volume ? (uint8_t)volume->valueint : 0;
    }
    /* 命令为enter_recording时，投递进入录音控制消息。 */
    else if (!strcmp(cmd->valuestring, "enter_recording"))
    {
        msg.type = CTRL_ENTER;
    }
    /* 命令为start_recording时，投递开始录音控制消息。 */
    else if (!strcmp(cmd->valuestring, "start_recording"))
    {
        msg.type = CTRL_RECORD_START;
    }
    /* 命令为stop_recording时，投递停止录音控制消息。 */
    else if (!strcmp(cmd->valuestring, "stop_recording"))
    {
        msg.type = CTRL_RECORD_STOP;
    }
    /* 命令为exit_recording时，投递退出录音控制消息。 */
    else if (!strcmp(cmd->valuestring, "exit_recording"))
    {
        msg.type = CTRL_EXIT;
    }
    /* 命令为stop_playback时，投递停止播放控制消息。 */
    else if (!strcmp(cmd->valuestring, "stop_playback"))
    {
        msg.type = CTRL_PLAY_STOP;
    }
    /* 命令为start_duplex时，读取播放地址并按AFE开关选择录音来源。 */
    else if (!strcmp(cmd->valuestring, "start_duplex"))
    {
        /* 双工命令中的WAV下载地址。 */
        cJSON *play_url = cJSON_IsObject(params) ? cJSON_GetObjectItem(params, "play_url") : NULL;
        /* 双工命令中的AEC输出选择开关。 */
        cJSON *enable_afe = cJSON_IsObject(params) ? cJSON_GetObjectItem(params, "enable_afe") : NULL;
        /* 地址不是HTTP字符串或长度超过上限时拒绝双工启动。 */
        if (!cJSON_IsString(play_url) ||
            strncmp(play_url->valuestring, "http://", 7) != 0 ||
            strlen(play_url->valuestring) > URL_MAX)
        {
            cJSON_Delete(root);
            send_response_cmd(msg.request_id, msg.command, false, "bad url");
            return ESP_OK;
        }
        msg.type = CTRL_DUPLEX_START;
        msg.mono_output = cJSON_IsTrue(enable_afe);
        msg.mode = msg.mono_output ? DRV_US673_RECORD_RAW_AEC : DRV_US673_RECORD_RAW_REF;
        snprintf(msg.url, sizeof(msg.url), "%s", play_url->valuestring);
        /* 网站1kHz单音需要循环，阶梯扫频播放一轮后自然完成。 */
        msg.loop = strstr(play_url->valuestring, "Stepped_sweep") == NULL;
    }
    /* 命令为stop_duplex时，投递统一的播放和录音停止动作。 */
    else if (!strcmp(cmd->valuestring, "stop_duplex"))
    {
        msg.type = CTRL_DUPLEX_STOP;
    }
    /* 命令为start_playback时，校验并写入播放参数。 */
    else if (!strcmp(cmd->valuestring, "start_playback"))
    {
        /* start_playback命令中的音频地址参数。 */
        cJSON *url = cJSON_IsObject(params) ? cJSON_GetObjectItem(params, "url") : NULL;
        /* start_playback命令中的循环播放参数。 */
        cJSON *loop = cJSON_IsObject(params) ? cJSON_GetObjectItem(params, "loop") : NULL;
        /* 地址不是字符串、不使用HTTP协议或长度超过上限时，返回地址错误。 */
        if (!cJSON_IsString(url) ||
            strncmp(url->valuestring, "http://", 7) != 0 ||
            strlen(url->valuestring) > URL_MAX)
        {
            cJSON_Delete(root);
            send_response_cmd(msg.request_id, msg.command, false, "bad url");
            return ESP_OK;
        }
        msg.type = CTRL_PLAY_START;
        snprintf(msg.url, sizeof(msg.url), "%s", url->valuestring);
        msg.loop = cJSON_IsTrue(loop);
    }
    else
    {
        cJSON_Delete(root);
        send_response_cmd(msg.request_id, msg.command, false, "unsupported command");
        return ESP_OK;
    }
    cJSON_Delete(root);
    /* 当前套接字已不再是已登记客户端时，拒绝投递其命令。 */
    if (s_test.client_fd != fd)
    {
        return ESP_FAIL;
    }
    msg.ws_command = true;
    msg.ws_generation = request_generation;
    /* 控制队列不可用或已满时，向客户端返回忙状态。 */
    if (!queue_command(&msg))
    {
        send_response_cmd(msg.request_id, msg.command, false, "busy");
    }
    return ESP_OK;
}

/**
 * @brief 关闭WebSocket套接字，并在当前客户端断开时通知控制任务恢复资源。
 * @param server HTTP服务器句柄，本函数不使用该参数。
 * @param fd 待关闭的客户端套接字。
 */
static void ws_close(httpd_handle_t server, int fd)
{
    (void)server;
    /* 关闭的是当前已登记客户端时，使连接失效并触发异步清理。 */
    if (s_test.client_fd == fd)
    {
        s_test.ws_generation++;
        s_test.client_fd = -2; /* 清理完成前拒绝新会话。 */
        /* 控制任务已创建时，通知其处理客户端关闭。 */
        if (s_test.control_task)
        {
            xTaskNotify(s_test.control_task, CTRL_NOTIFY_CLOSE, eSetBits);
        }
    }
    close(fd);
}

/**
 * @brief 查询录音测试是否正在占用正常业务资源。
 * @return true表示当前处于录音测试相关状态；false表示当前处于正常业务状态。
 */
bool audio_record_mode_active(void)
{
    /* 当前状态不是正常业务状态时，表示录音测试仍占用业务资源。 */
    return s_test.state != TEST_NORMAL;
}

/**
 * @brief 网络取得IP时通知控制任务完成待处理的单次启服请求。
 * @param evt 网络就绪事件对象，本函数不使用该参数。
 * @param ctx 事件订阅上下文，本函数不使用该参数。
 * @return 无返回值。
 */
static void on_network_ready(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;
    /* 控制任务已创建且存在单次启服请求时才处理网络就绪事件。 */
    if (s_test.control_task && atomic_load(&s_enable_on_net_requested))
    {
        xTaskNotify(s_test.control_task, CTRL_NOTIFY_NET_READY, eSetBits);
    }
}

/**
 * @brief 在网络不可用时通知控制任务异步执行资源清理。
 * @param evt 网络事件对象，本函数不使用该参数。
 * @param ctx 事件订阅上下文，本函数不使用该参数。
 */
static void on_network_down(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;
    /* 单次启服请求正在连接固定热点时，连接中事件不属于失败或业务断网。 */
    if (atomic_load(&s_enable_on_net_requested) && wifi_manager_is_connecting())
    {
        return;
    }
    /* 控制任务已创建时，通知其处理网络中断。 */
    if (s_test.control_task)
    {
        xTaskNotify(s_test.control_task, CTRL_NOTIFY_NETWORK, eSetBits);
    }
}

/**
 * @brief 立即进入测试互斥态，并在下一次网络就绪后异步启动HTTP服务。
 * @param cb 接收唯一最终启服状态的回调函数。
 * @param ctx 透传给状态回调的调用方上下文。
 * @return true表示请求已进入控制队列；false表示请求无效、重复或队列繁忙且已回调失败。
 */
bool audio_record_enable_after_network_async(audio_test_status_cb_t cb, void *ctx)
{
    /* 未提供状态回调时无法返回最终0x8FEE结果。 */
    if (!cb)
    {
        return false;
    }
    /* 已有单次启服请求等待处理时同步返回忙状态。 */
    if (atomic_exchange(&s_enable_on_net_requested, true))
    {
        audio_test_server_status_t status = make_status(AUDIO_TEST_RESULT_BUSY); /* 重复启服请求的同步忙状态。 */
        cb(&status, ctx);
        return false;
    }
    ctrl_msg_t msg =
    {
        .type = CTRL_ENABLE_ON_NET,
        .status_cb = cb,
        .status_ctx = ctx,
    }; /* 进入互斥态并等待网络的控制消息。 */
    /* 控制消息无法入队时撤销请求并同步返回忙状态。 */
    if (!queue_command(&msg))
    {
        audio_test_server_status_t status = make_status(AUDIO_TEST_RESULT_BUSY); /* 队列繁忙时的同步结果。 */
        atomic_store(&s_enable_on_net_requested, false);
        cb(&status, ctx);
        return false;
    }
    return true;
}

/**
 * @brief 校验录音测试开关请求并异步投递，结果通过回调返回。
 * @param mode 开关模式，0表示关闭，1表示开启。
 * @param cb 接收异步处理状态的回调函数。
 * @param ctx 透传给状态回调的调用方上下文。
 * @return true表示请求已接收并已同步回调或等待异步回调；false表示回调参数无效。
 */
bool audio_record_set_enabled_async(uint8_t mode, audio_test_status_cb_t cb, void *ctx)
{
    /* 未提供状态回调时，无法返回处理结果并拒绝请求。 */
    if (!cb)
    {
        return false;
    }
    /* 开关模式超出0和1的有效范围时，同步回调参数错误。 */
    if (mode > 1)
    {
        /* 返回给调用方的参数错误状态。 */
        audio_test_server_status_t status = make_status(AUDIO_TEST_RESULT_BAD_ARG);
        cb(&status, ctx);
        return true;
    }
    /* 待投递的录音测试启停控制消息。 */
    ctrl_msg_t msg =
    {
        .type = CTRL_ENABLE,
        .mode = mode,
        .status_cb = cb,
        .status_ctx = ctx,
    };
    /* 控制队列不可用或已满时，同步回调忙状态。 */
    if (!queue_command(&msg))
    {
        /* 返回给调用方的忙状态。 */
        audio_test_server_status_t status = make_status(AUDIO_TEST_RESULT_BUSY);
        cb(&status, ctx);
    }
    return true;
}

/**
 * @brief 创建录音测试控制资源并订阅网络事件。
 * @param ctx 服务初始化上下文，本服务不使用该参数。
 * @return ESP_OK表示初始化成功；ESP_ERR_NO_MEM表示资源或任务创建失败；其他值表示事件订阅失败。
 */
static esp_err_t audio_record_init(void *ctx)
{
    (void)ctx;
    /* 控制队列及同步对象仅保存录音测试数据，统一从PSRAM分配。 */
    s_test.queue = xQueueCreateWithCaps(CTRL_QUEUE_LEN,
                                       sizeof(ctrl_msg_t),
                                       MALLOC_CAP_SPIRAM);
    s_test.ws_lock = xSemaphoreCreateMutexWithCaps(MALLOC_CAP_SPIRAM);
    s_test.record_done = xSemaphoreCreateBinaryWithCaps(MALLOC_CAP_SPIRAM);
    s_test.play_done = xSemaphoreCreateBinaryWithCaps(MALLOC_CAP_SPIRAM);
    /* 控制队列、发送锁、录音完成信号量或播放完成信号量任一创建失败时终止初始化。 */
    if (!s_test.queue || !s_test.ws_lock || !s_test.record_done || !s_test.play_done)
    {
        return ESP_ERR_NO_MEM;
    }
    /* 控制任务创建失败时不能继续注册测试入口。 */
    if (app_task_create(&k_ctrl_task_spec, NULL, &s_test.control_task) != ESP_OK)
    {
        return ESP_ERR_NO_MEM;
    }
    iot_service_set_audio_test_guard(audio_record_mode_active);
    /* 网络事件订阅结果，用于向调用方返回准确错误。 */
    esp_err_t err = app_event_subscribe(APP_EVT_WIFI_NOT_READY, on_network_down, NULL);
    /* 网络未就绪事件订阅失败时返回原始错误码。 */
    if (err != ESP_OK)
    {
        return err;
    }
    err = app_event_subscribe(APP_EVT_NET_READY, on_network_ready, NULL);
    /* 网络就绪事件订阅失败时无法完成单次命令自动启服。 */
    if (err != ESP_OK)
    {
        return err;
    }
    joyinside_log_info(TAG, "Acoustic test initialized; server disabled");
    return ESP_OK;
}

/* 录音测试服务的静态注册描述。 */
static const app_service_t s_service =
{
    .name = "audio_record",
    .init = audio_record_init,
};

/**
 * @brief 返回录音测试服务描述供应用注册。
 * @return 录音测试服务的静态描述指针。
 */
const app_service_t *audio_record_service(void)
{
    return &s_service;
}
