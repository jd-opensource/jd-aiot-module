#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "driver/uart.h"

#include "cias_uart_codec.h"
#include "joyinside_log.h"

#include "esp_spiffs.h"
#include "sys/stat.h"

// UART2配置
#define CIAS_UART_NUM       UART_NUM_2
#define CIAS_UART_TX_PIN    17
#define CIAS_UART_RX_PIN    18
#define CIAS_UART_BAUD      1000000
#define CIAS_UART_BUF_SIZE  2048

// 编码数据队列(US673->ESP32的opus包)
#define ENCODE_DATA_QUEUE_LEN   50

// 下行播放数据队列(ESP32->US673的opus包)
#define PLAY_DATA_QUEUE_LEN     50

// 协议解析状态
enum {
    PARSE_STATE_MAGIC = 0,
    PARSE_STATE_HEADER,
    PARSE_STATE_DATA,
};

// ---- 播放状态机 ----
#define AUDIO_CODING_PCM      0x00000100
#define AUDIO_CODING_OPUS     0x00100000
#define FADE_MS               40      // 淡入淡出时长(ms)
#define FADE_SAMPLES          (FADE_MS * 16000 / 1000)  // 16kHz: 640个采样


typedef enum {
    PLAY_IDLE = 0,        // 无播放
    PLAY_OPUS,            // opus解码播放中
    PLAY_PCM,             // PCM提示音播放中
    PLAY_OPUS_DRAINING,   // opus等待播完(已发PLAY_DATA_END, 等PLAY_TTS_END)
} play_state_t;

// 播放上下文(统一管理)
static struct {
    play_state_t state;
    SemaphoreHandle_t state_mutex;  // 保护状态转换的原子性

    // opus播放相关
    bool opus_queue_empty;  // opus队列曾空过(US673可能超时停止拉取)

    // PCM/WAV播放相关
    uint8_t *pcm_data;
    int pcm_len;
    int pcm_sent_offset;
    bool pcm_data_end;      // PCM数据已全部发给US673
    bool pcm_tts_end;       // US673播完PCM(收到PLAY_TTS_END)
    SemaphoreHandle_t pcm_done_sem;  // PCM播放完成信号量

    // WAV异步播放任务
    TaskHandle_t wav_task_handle;        // WAV播放常驻任务句柄
    QueueHandle_t wav_queue;             // WAV播放请求队列
} _play;

// WAV播放请求(存入queue)
typedef struct {
    char *uri;                       // strdup的uri, 任务中释放
    cias_wav_prompt_cb_t cb;         // 完成回调
} wav_request_t;

#define WAV_QUEUE_LEN 4

// 前向声明(init中引用, 定义在后面)
static void cias_wav_prompt_task(void *arg);

// 全局上下文
static struct {
    bool running;
    uint8_t frame_buf[CIAS_FRAME_BUF_LEN];
    uint16_t frame_index;
    uint8_t parse_state;
    cias_standard_head_t current_header;
    QueueHandle_t encode_data_queue;   // 存放US673上传的opus编码包
    QueueHandle_t play_data_queue;     // 存放待下发给US673的opus解码包
    TaskHandle_t rx_task_handle;
    SemaphoreHandle_t tx_mutex;
    SemaphoreHandle_t audio_ready_sem; // US673 AUDIO_SYS_READY事件信号量
    uint8_t *play_send_buf;            // PSRAM分配的下行合并发送缓冲
} _g_cias;

// 编码数据包(变长, 存入queue)
typedef struct {
    int len;
    uint8_t data[ENCODE_DATA_MAX_LEN];
} encode_packet_t;

// 下行播放数据包(变长, 存入queue)
typedef struct {
    int len;
    uint8_t data[ENCODE_DATA_MAX_LEN];
} play_packet_t;

// 校验和计算: 数据部分所有字节累加取低16位
static uint16_t cias_calculate_checksum(const uint8_t *data, uint16_t data_len)
{
    uint32_t sum = 0;
    for (int i = 0; i < data_len; i++) {
        sum += data[i];
    }
    return (uint16_t)(sum & 0xFFFF);
}

// 构造并发送一帧CIAS协议数据(使用栈上固定缓冲, 避免频繁malloc/free)
void cias_message_send(uint16_t cmd, cias_fill_type_t type, int len, const uint8_t *buf)
{
    if (!_g_cias.running) return;

    int total_len = sizeof(cias_standard_head_t) + len;
    if (total_len > CIAS_FRAME_BUF_LEN) {
        joyinside_log_err("<CIAS> send frame too large: %d", total_len);
        return;
    }

    uint8_t send_buf[CIAS_FRAME_BUF_LEN];

    cias_standard_head_t *head = (cias_standard_head_t *)send_buf;
    head->magic = CIAS_STANDARD_MAGIC;
    head->type = cmd;
    head->len = len;
    head->version = 0x01;
    head->fill_data = type;
    head->checksum = 0;

    if (len > 0 && buf) {
        memcpy(send_buf + sizeof(cias_standard_head_t), buf, len);
        head->checksum = cias_calculate_checksum(buf, len);
    }

    xSemaphoreTake(_g_cias.tx_mutex, portMAX_DELAY);
    uart_write_bytes(CIAS_UART_NUM, send_buf, total_len);
    xSemaphoreGive(_g_cias.tx_mutex);

    // 只打印控制命令, 音频数据命令(0x0201/0x020B)不打印
    if (cmd != BYLE_CODEC_PLAY_DATA_RECV && cmd != BYLE_CODEC_NET_PLAY_START_CODEC) {
        if (len > 0 && buf) {
            char hex[128] = {0};
            int hex_len = len > 16 ? 16 : len;
            for (int i = 0; i < hex_len; i++) sprintf(hex + i*3, "%02X ", buf[i]);
            joyinside_log_info("<CIAS> TX cmd=0x%04X, len=%d, data: %s", cmd, len, hex);
        } else {
            joyinside_log_info("<CIAS> TX cmd=0x%04X, len=%d", cmd, len);
        }
    }
}

// ---- 播放状态机辅助函数 ----

static const char* play_state_str(play_state_t s)
{
    switch (s) {
    case PLAY_IDLE:         return "IDLE";
    case PLAY_OPUS:         return "OPUS";
    case PLAY_PCM:          return "PCM";
    case PLAY_OPUS_DRAINING: return "OPUS_DRAIN";
    default:                return "?";
    }
}

// 切换播放状态(带日志) — 必须在state_mutex持锁状态下调用
static void play_set_state(play_state_t new_state)
{
    joyinside_log_info("<CIAS> play state: %s -> %s", play_state_str(_play.state), play_state_str(new_state));
    _play.state = new_state;
}

// 清空opus播放数据队列
static void play_data_queue_reset(void)
{
    if (!_g_cias.play_data_queue) return;
    play_packet_t pkt;
    while (xQueueReceive(_g_cias.play_data_queue, &pkt, 0) == pdPASS) {
        // drop
    }
}

// ---- 播放API ----

void cias_send_play_data(const uint8_t *opus_data, int len)
{
    if (!_g_cias.play_data_queue) return;

    xSemaphoreTake(_play.state_mutex, portMAX_DELAY);

    if (_play.state == PLAY_PCM || _play.state == PLAY_OPUS_DRAINING) {
        // PCM播放期间或opus等待播完期间, 丢弃opus数据
        xSemaphoreGive(_play.state_mutex);
        return;
    }

    if (len > ENCODE_DATA_MAX_LEN) {
        joyinside_log_warn("<CIAS> play packet too large: %d", len);
        xSemaphoreGive(_play.state_mutex);
        return;
    }

    // IDLE -> OPUS: 首帧opus数据, 启动opus播放
    if (_play.state == PLAY_IDLE) {
        play_set_state(PLAY_OPUS);
        _play.opus_queue_empty = false;
        cias_message_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL);
    }

    // 如果之前队列空过(US673可能已超时停止拉取), 重新触发
    if (_play.opus_queue_empty) {
        cias_message_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL);
        _play.opus_queue_empty = false;
    }

    // 入队列 - 队列满时批量清空旧包再入新包, 保证播放最新内容且数据连续
    play_packet_t pkt;
    pkt.len = len;
    memcpy(pkt.data, opus_data, len);
    if (xQueueSend(_g_cias.play_data_queue, &pkt, 0) != pdPASS) {
        // 队列满: 批量清空旧包, 然后入新包(原子性, 无竞争窗口)
        play_data_queue_reset();
        xQueueSend(_g_cias.play_data_queue, &pkt, 0);
    }

    xSemaphoreGive(_play.state_mutex);
}

// 通知US673播放数据结束
void cias_send_play_data_end(void)
{
    xSemaphoreTake(_play.state_mutex, portMAX_DELAY);
    if (_play.state == PLAY_OPUS) {
        // 切到DRAINING等US673播完回PLAY_TTS_END, 而非直接IDLE
        // 避免窗口期新数据触发NET_PLAY_START导致状态混乱
        play_set_state(PLAY_OPUS_DRAINING);
    }
    xSemaphoreGive(_play.state_mutex);
    cias_message_send(BYLE_CODEC_PLAY_DATA_END, DEF_FILL, 0, NULL);
}

// 重置下行播放数据缓冲
void cias_play_data_reset(void)
{
    play_data_queue_reset();
}

// 获取opus编码数据(US673录音上传的), 阻塞读取
int cias_recv_encode_data(uint8_t *buf, int buf_len, int timeout_ms)
{
    encode_packet_t pkt;
    if (xQueueReceive(_g_cias.encode_data_queue, &pkt, pdMS_TO_TICKS(timeout_ms)) != pdPASS) {
        return 0;
    }
    int copy_len = pkt.len > buf_len ? buf_len : pkt.len;
    memcpy(buf, pkt.data, copy_len);
    return copy_len;
}

// 重置编码数据缓冲
void cias_encode_data_reset(void)
{
    if (!_g_cias.encode_data_queue) return;
    encode_packet_t pkt;
    while (xQueueReceive(_g_cias.encode_data_queue, &pkt, 0) == pdPASS) {
        // drop
    }
}

// 命令处理(从串口收到的US673指令)
extern void joyinside_cloud_audio_send_start(void);
extern void joyinside_cloud_audio_send_stop(void);
extern void set_talk_status(uint16_t talk);

// 唤醒事件回调 - 由上层main.c注册
static void (*_wake_up_callback)(int, void *) = NULL;
static bool _waked_up = false;  // 防止WAKE_UP和VAD_START重复触发

void cias_register_wake_up_callback(void (*cb)(int, void *))
{
    _wake_up_callback = cb;
}

static void trigger_wake_up(void)
{
    if (_waked_up) return;  // 已唤醒, 不重复触发
    _waked_up = true;
    set_talk_status(1);
    if (_wake_up_callback) _wake_up_callback(0, NULL);
}

static void clear_wake_up(void)
{
    _waked_up = false;
}

static void cias_command_handler(uint16_t cmd, const uint8_t *data, uint16_t len)
{
    // 控制命令打印, 音频数据命令(PCM_MIDDLE/PLAY_DATA_GET)不打印
    if (cmd != BYLE_CODEC_PCM_MIDDLE && cmd != BYLE_CODEC_PLAY_DATA_GET) {
        if (len > 0 && data) {
            char hex[128] = {0};
            int hex_len = len > 16 ? 16 : len;
            for (int i = 0; i < hex_len; i++) sprintf(hex + i*3, "%02X ", data[i]);
            joyinside_log_info("<CIAS> RX cmd=0x%04X, len=%d, data: %s", cmd, len, hex);
        } else {
            joyinside_log_info("<CIAS> RX cmd=0x%04X, len=%d", cmd, len);
        }
    }

    switch (cmd) {
    case BYLE_CODEC_WAKE_UP:
        // US673唤醒通知 -> 通知上层开始对话
        joyinside_log_info("<CIAS> wake up");
        _waked_up = false;  // 新唤醒, 清除上次的标记
        trigger_wake_up();
        break;

    case BYLE_CODEC_VAD_START:
        joyinside_log_info("<CIAS> VAD start");
        // 重置编码队列, 准备接收新的录音数据
        cias_encode_data_reset();
        // VAD_START也触发唤醒(有些场景WAKE_UP先于VAD_START,有些只有VAD_START)
        trigger_wake_up();
        break;

    case BYLE_CODEC_PCM_MIDDLE: {
        // US673上传的opus编码数据, 放入队列供上层读取发送
        if (len > ENCODE_DATA_MAX_LEN) {
            joyinside_log_warn("<CIAS> encode packet too large: %d", len);
            break;
        }
        encode_packet_t pkt;
        pkt.len = len;
        memcpy(pkt.data, data, len);
        if (xQueueSend(_g_cias.encode_data_queue, &pkt, 0) != pdPASS) {
            // queue满(WebSocket未连接时无人消费), 静默丢弃
        } else {
            // 通知cloud_send_task有编码数据可发送
            joyinside_cloud_audio_send_start();
        }
        break;
    }

    case BYLE_CODEC_PCM_FINISH:
        joyinside_log_info("<CIAS> PCM finish");
        // 通知上层录音上传结束, 停止云端音频发送
        joyinside_cloud_audio_send_stop();
        break;

    case BYLE_CODEC_VAD_END:
        joyinside_log_info("<CIAS> VAD end");
        set_talk_status(0);
        clear_wake_up();
        break;

    case BYLE_CODEC_EXIT_WAKE_UP:
        joyinside_log_info("<CIAS> exit wake up");
        set_talk_status(0);
        clear_wake_up();
        break;

    case BYLE_CODEC_SKIP_INVAILD_SPEAK:
        joyinside_log_info("<CIAS> skip invalid speak");
        break;

    case BYLE_CODEC_PLAY_DATA_GET: {
        // US673请求播放数据(拉取模式)
        // 在临界区内读取状态和字段、构造发送数据, 在锁外发送(避免tx_mutex嵌套)
        xSemaphoreTake(_play.state_mutex, portMAX_DELAY);

        uint8_t send_fill = DEF_FILL;
        int send_len = 0;
        bool pcm_data_ended = false;
        bool opus_queue_empty = false;

        if (_play.state == PLAY_PCM && !_play.pcm_data_end) {
            // PCM模式: 从WAV缓冲取PCM数据
            if (_g_cias.play_send_buf && _play.pcm_data) {
                int remain = _play.pcm_len - _play.pcm_sent_offset;
                if (remain > 0) {
                    int chunk = remain > CIAS_MAX_DATA_LEN ? CIAS_MAX_DATA_LEN : remain;
                    memcpy(_g_cias.play_send_buf, _play.pcm_data + _play.pcm_sent_offset, chunk);
                    _play.pcm_sent_offset += chunk;
                    send_len = chunk;
                    send_fill = WAV_FILL;
                } else {
                    // PCM数据发完
                    _play.pcm_data_end = true;
                    pcm_data_ended = true;
                }
            }
        } else if (_play.state == PLAY_OPUS || _play.state == PLAY_OPUS_DRAINING) {
            // OPUS/DRAINING模式: 从opus队列取数据
            if (_g_cias.play_data_queue && _g_cias.play_send_buf) {
                play_packet_t pkt;
                while (xQueueReceive(_g_cias.play_data_queue, &pkt, 0) == pdPASS) {
                    if (send_len + pkt.len > CIAS_MAX_DATA_LEN) {
                        xQueueSendToFront(_g_cias.play_data_queue, &pkt, 0);
                        break;
                    }
                    memcpy(_g_cias.play_send_buf + send_len, pkt.data, pkt.len);
                    send_len += pkt.len;
                }
                opus_queue_empty = (send_len == 0);
                _play.opus_queue_empty = opus_queue_empty;
            }
        }

        xSemaphoreGive(_play.state_mutex);

        // 在锁外发送
        if (send_len > 0) {
            cias_message_send(BYLE_CODEC_PLAY_DATA_RECV, send_fill, send_len, _g_cias.play_send_buf);
        } else if (pcm_data_ended) {
            cias_message_send(BYLE_CODEC_PLAY_DATA_END, DEF_FILL, 0, NULL);
            if (_play.pcm_done_sem) {
                xSemaphoreGive(_play.pcm_done_sem);
            }
        } else if (opus_queue_empty) {
            cias_message_send(BYLE_CODEC_PLAY_EMPTY, DEF_FILL, 0, NULL);
        }
        break;
    }

    case BYLE_CODEC_PLAY_TTS_END:
        joyinside_log_info("<CIAS> TTS play end");
        xSemaphoreTake(_play.state_mutex, portMAX_DELAY);
        if (_play.state == PLAY_PCM) {
            // PCM播完, 通知 cias_play_wav_prompt()
            _play.pcm_tts_end = true;
            if (_play.pcm_done_sem) {
                xSemaphoreGive(_play.pcm_done_sem);
            }
        } else if (_play.state == PLAY_OPUS_DRAINING) {
            // opus等待播完, 通知 cias_play_wav_prompt() 可以继续
            play_set_state(PLAY_IDLE);
            if (_play.pcm_done_sem) {
                xSemaphoreGive(_play.pcm_done_sem);
            }
        } else if (_play.state == PLAY_OPUS) {
            // opus正常播完, 回到IDLE
            play_set_state(PLAY_IDLE);
        }
        xSemaphoreGive(_play.state_mutex);
        break;

    case BYLE_CODEC_SET_AUDIO_VOLUME:
        if (len >= 1) {
            joyinside_log_info("<CIAS> set volume: %d", data[0]);
        }
        break;

    case BYLE_CODEC_CIAS_AUDIO_SYS_READY:
        joyinside_log_info("<CIAS> audio system ready");
        if (_g_cias.audio_ready_sem) {
            xSemaphoreGive(_g_cias.audio_ready_sem);
        }
        break;

    default:
        break;
    }
}

// 协议帧解析, 处理原始字节流
static void cias_frame_parse(uint8_t byte)
{
    switch (_g_cias.parse_state) {
    case PARSE_STATE_MAGIC:
        _g_cias.frame_buf[_g_cias.frame_index++] = byte;
        if (_g_cias.frame_index == 4) {
            uint32_t magic = *(uint32_t *)_g_cias.frame_buf;
            if (magic == CIAS_STANDARD_MAGIC) {
                _g_cias.parse_state = PARSE_STATE_HEADER;
                memcpy(&_g_cias.current_header, _g_cias.frame_buf, 4);
            } else {
                // 滑动窗口查找magic: 同时搜索0xA5和0x5A(Magic小端序A5 A5 5A 5A的组成部分)
                bool found = false;
                for (int i = 1; i < 4; i++) {
                    if (_g_cias.frame_buf[i] == 0xA5 || _g_cias.frame_buf[i] == 0x5A) {
                        int new_len = 4 - i;
                        memmove(_g_cias.frame_buf, &_g_cias.frame_buf[i], new_len);
                        _g_cias.frame_index = new_len;
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    _g_cias.frame_index = 0;
                }
            }
        }
        break;

    case PARSE_STATE_HEADER:
        _g_cias.frame_buf[_g_cias.frame_index++] = byte;
        if (_g_cias.frame_index == sizeof(cias_standard_head_t)) {
            memcpy(&_g_cias.current_header, _g_cias.frame_buf, sizeof(cias_standard_head_t));
            if (_g_cias.current_header.len > 0) {
                if (_g_cias.current_header.len > CIAS_MAX_DATA_LEN) {
                    joyinside_log_warn("<CIAS> frame data too large: %d", _g_cias.current_header.len);
                    _g_cias.parse_state = PARSE_STATE_MAGIC;
                    _g_cias.frame_index = 0;
                    break;
                }
                _g_cias.parse_state = PARSE_STATE_DATA;
            } else {
                // 无数据帧, 直接处理
                cias_command_handler(_g_cias.current_header.type, NULL, 0);
                _g_cias.parse_state = PARSE_STATE_MAGIC;
                _g_cias.frame_index = 0;
            }
        }
        break;

    case PARSE_STATE_DATA:
        _g_cias.frame_buf[_g_cias.frame_index++] = byte;
        if (_g_cias.frame_index >= sizeof(cias_standard_head_t) + _g_cias.current_header.len) {
            // 帧接收完成, 校验checksum
            uint8_t *data_ptr = _g_cias.frame_buf + sizeof(cias_standard_head_t);
            uint16_t calc_checksum = cias_calculate_checksum(data_ptr, _g_cias.current_header.len);
            if (calc_checksum != _g_cias.current_header.checksum) {
                joyinside_log_warn("<CIAS> checksum mismatch: calc=0x%04X, recv=0x%04X, cmd=0x%04X",
                    calc_checksum, _g_cias.current_header.checksum, _g_cias.current_header.type);
            } else {
                cias_command_handler(
                    _g_cias.current_header.type,
                    data_ptr,
                    _g_cias.current_header.len
                );
            }
            _g_cias.parse_state = PARSE_STATE_MAGIC;
            _g_cias.frame_index = 0;
        }
        break;
    }
}

// UART接收任务
static void cias_uart_rx_task(void *arg)
{
    uint8_t *rx_buf = malloc(CIAS_UART_BUF_SIZE);
    if (!rx_buf) {
        joyinside_log_err("<CIAS> rx buf malloc failed");
        vTaskDelete(NULL);
        return;
    }

    joyinside_log_info("<CIAS> uart rx task start");

    while (_g_cias.running) {
        int len = uart_read_bytes(CIAS_UART_NUM, rx_buf, CIAS_UART_BUF_SIZE, pdMS_TO_TICKS(10));
        if (len > 0) {
            for (int i = 0; i < len; i++) {
                cias_frame_parse(rx_buf[i]);
            }
        }
    }

    free(rx_buf);
    vTaskDelete(NULL);
}

void cias_uart_codec_init(void)
{
    if (_g_cias.running) return;

    memset(&_g_cias, 0, sizeof(_g_cias));
    memset(&_play, 0, sizeof(_play));

    // UART2初始化
    uart_config_t uart_config = {
        .baud_rate = CIAS_UART_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    if (uart_driver_install(CIAS_UART_NUM, CIAS_UART_BUF_SIZE * 2, 0, 0, NULL, 0) != ESP_OK ||
        uart_param_config(CIAS_UART_NUM, &uart_config) != ESP_OK ||
        uart_set_pin(CIAS_UART_NUM, CIAS_UART_TX_PIN, CIAS_UART_RX_PIN, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) != ESP_OK) {
        joyinside_log_err("<CIAS> uart init failed");
        goto fail;
    }

    // 编码数据队列
    _g_cias.encode_data_queue = xQueueCreate(ENCODE_DATA_QUEUE_LEN, sizeof(encode_packet_t));
    if (!_g_cias.encode_data_queue) {
        joyinside_log_err("<CIAS> create encode queue failed");
        goto fail;
    }

    // 下行播放数据队列
    _g_cias.play_data_queue = xQueueCreate(PLAY_DATA_QUEUE_LEN, sizeof(play_packet_t));
    if (!_g_cias.play_data_queue) {
        joyinside_log_err("<CIAS> create play data queue failed");
        goto fail;
    }

    // 发送互斥锁
    _g_cias.tx_mutex = xSemaphoreCreateMutex();
    if (!_g_cias.tx_mutex) {
        joyinside_log_err("<CIAS> create tx mutex failed");
        goto fail;
    }

    // 播放状态机互斥锁
    _play.state_mutex = xSemaphoreCreateMutex();
    if (!_play.state_mutex) {
        joyinside_log_err("<CIAS> create state mutex failed");
        goto fail;
    }

    // PCM播放完成信号量(计数型, 支持多次Give)
    _play.pcm_done_sem = xSemaphoreCreateCounting(2, 0);
    if (!_play.pcm_done_sem) {
        joyinside_log_err("<CIAS> create pcm done sem failed");
        goto fail;
    }

    // US673就绪事件信号量(二值, 等待AUDIO_SYS_READY)
    _g_cias.audio_ready_sem = xSemaphoreCreateBinary();
    if (!_g_cias.audio_ready_sem) {
        joyinside_log_err("<CIAS> create audio ready sem failed");
        goto fail;
    }

    // 下行合并发送缓冲(从PSRAM分配)
    _g_cias.play_send_buf = heap_caps_malloc(CIAS_MAX_DATA_LEN, MALLOC_CAP_SPIRAM);
    if (!_g_cias.play_send_buf) {
        joyinside_log_err("<CIAS> alloc play_send_buf failed");
        goto fail;
    }

    // WAV播放请求队列
    _play.wav_queue = xQueueCreate(WAV_QUEUE_LEN, sizeof(wav_request_t));
    if (!_play.wav_queue) {
        joyinside_log_err("<CIAS> create wav queue failed");
        goto fail;
    }

    _g_cias.running = true;
    _g_cias.parse_state = PARSE_STATE_MAGIC;
    _g_cias.frame_index = 0;
    _play.state = PLAY_IDLE;

    // 创建接收任务
    BaseType_t ret = xTaskCreatePinnedToCore(cias_uart_rx_task, "cias_rx",
        6144, NULL, 8, &_g_cias.rx_task_handle, 1);
    if (ret != pdPASS) {
        joyinside_log_err("<CIAS> create cias rx task failed");
        _g_cias.running = false;
        goto fail;
    }

    // 创建WAV播放常驻任务
    ret = xTaskCreatePinnedToCore(cias_wav_prompt_task, "cias_wav",
        6144, NULL, 6, &_play.wav_task_handle, 1);
    if (ret != pdPASS) {
        joyinside_log_err("<CIAS> create wav task failed");
        _g_cias.running = false;
        goto fail;
    }

    joyinside_log_info("<CIAS> uart codec init success (UART2, TX=17, RX=18, 1Mbps)");

    // 等待US673音频系统就绪(收AUDIO_SYS_READY), 超时3秒后仍尝试配置
    if (xSemaphoreTake(_g_cias.audio_ready_sem, pdMS_TO_TICKS(3000)) == pdPASS) {
        joyinside_log_info("<CIAS> US673 audio system ready, configuring codec type");
    } else {
        joyinside_log_warn("<CIAS> US673 audio ready timeout, try configure anyway");
    }
    // SET_DEC_TYPE: 解码类型 = opus (0x00100000, 小端4字节)
    uint32_t dec_type = 0x00100000; // AUDIO_CODING_OPUS
    cias_message_send(BYLE_CODEC_SET_DEC_TYPE, DEF_FILL, 4, (uint8_t *)&dec_type);
    // SET_ENC_TYPE: 编码类型 = opus
    uint32_t enc_type = 0x00100000; // AUDIO_CODING_OPUS
    cias_message_send(BYLE_CODEC_SET_ENC_TYPE, DEF_FILL, 4, (uint8_t *)&enc_type);
    joyinside_log_info("<CIAS> set dec/enc type to opus(0x00100000)");
    return;

fail:
    // 清理已分配的资源
    if (_play.wav_queue) { vQueueDelete(_play.wav_queue); _play.wav_queue = NULL; }
    if (_g_cias.audio_ready_sem) { vSemaphoreDelete(_g_cias.audio_ready_sem); _g_cias.audio_ready_sem = NULL; }
    if (_g_cias.play_send_buf) { heap_caps_free(_g_cias.play_send_buf); _g_cias.play_send_buf = NULL; }
    if (_play.pcm_done_sem) { vSemaphoreDelete(_play.pcm_done_sem); _play.pcm_done_sem = NULL; }
    if (_play.state_mutex) { vSemaphoreDelete(_play.state_mutex); _play.state_mutex = NULL; }
    if (_g_cias.tx_mutex) { vSemaphoreDelete(_g_cias.tx_mutex); _g_cias.tx_mutex = NULL; }
    if (_g_cias.play_data_queue) { vQueueDelete(_g_cias.play_data_queue); _g_cias.play_data_queue = NULL; }
    if (_g_cias.encode_data_queue) { vQueueDelete(_g_cias.encode_data_queue); _g_cias.encode_data_queue = NULL; }
    uart_driver_delete(CIAS_UART_NUM);
}

void cias_uart_codec_deinit(void)
{
    if (!_g_cias.running) return;

    _g_cias.running = false;

    // 等RX任务退出循环(running=false后, uart_read_bytes最多10ms超时即退出)
    vTaskDelay(pdMS_TO_TICKS(50));

    // 删除RX任务后再释放资源, 避免任务还在操作共享字段时释放锁/队列
    if (_g_cias.rx_task_handle) {
        vTaskDelete(_g_cias.rx_task_handle);
        _g_cias.rx_task_handle = NULL;
    }

    // WAV常驻任务: running=false后, 任务会在当前播放完成或队列等待超时后退出
    // 最多等5秒(一个WAV播放最长可能几秒)
    {
        int wait_ms = 0;
        while (_play.wav_task_handle && wait_ms < 5000) {
            vTaskDelay(pdMS_TO_TICKS(100));
            wait_ms += 100;
        }
        if (_play.wav_task_handle) {
            vTaskDelete(_play.wav_task_handle);
            _play.wav_task_handle = NULL;
        }
    }

    // 清空wav队列中残留的请求(释放strdup的uri)
    if (_play.wav_queue) {
        wav_request_t req;
        while (xQueueReceive(_play.wav_queue, &req, 0) == pdPASS) {
            free(req.uri);
        }
        vQueueDelete(_play.wav_queue);
        _play.wav_queue = NULL;
    }

    // 任务删除后需让scheduler回收, 再短暂等待
    vTaskDelay(pdMS_TO_TICKS(10));

    if (_g_cias.encode_data_queue) {
        vQueueDelete(_g_cias.encode_data_queue);
        _g_cias.encode_data_queue = NULL;
    }

    if (_g_cias.play_data_queue) {
        vQueueDelete(_g_cias.play_data_queue);
        _g_cias.play_data_queue = NULL;
    }

    if (_g_cias.tx_mutex) {
        vSemaphoreDelete(_g_cias.tx_mutex);
        _g_cias.tx_mutex = NULL;
    }

    if (_play.state_mutex) {
        vSemaphoreDelete(_play.state_mutex);
        _play.state_mutex = NULL;
    }

    if (_play.pcm_done_sem) {
        vSemaphoreDelete(_play.pcm_done_sem);
        _play.pcm_done_sem = NULL;
    }

    if (_g_cias.audio_ready_sem) {
        vSemaphoreDelete(_g_cias.audio_ready_sem);
        _g_cias.audio_ready_sem = NULL;
    }

    if (_g_cias.play_send_buf) {
        heap_caps_free(_g_cias.play_send_buf);
        _g_cias.play_send_buf = NULL;
    }

    if (_play.pcm_data) {
        heap_caps_free(_play.pcm_data);
        _play.pcm_data = NULL;
    }

    uart_driver_delete(CIAS_UART_NUM);
}

// WAV异步播放任务(常驻, 从队列取请求顺序执行)
static void cias_wav_prompt_task(void *arg)
{
    joyinside_log_info("<CIAS> wav task started");

    while (_g_cias.running) {
        wav_request_t req;
        if (xQueueReceive(_play.wav_queue, &req, pdMS_TO_TICKS(500)) != pdPASS) {
            continue;  // 超时, 重新检查running
        }

        bool success = false;

        // 解析file://前缀, file://v/d/... -> /v/d/...
        const char *filepath = req.uri;
        if (strncmp(req.uri, "file://", 7) == 0) {
            filepath = req.uri + 6; // 保留第二个/作为绝对路径开头
        }

        // 打开WAV文件
        FILE *fp = fopen(filepath, "rb");
        if (!fp) {
            joyinside_log_err("<CIAS> wav open failed: %s", filepath);
            goto done;
        }

        // 获取文件大小
        struct stat st;
        if (stat(filepath, &st) != 0 || st.st_size <= 44) {
            joyinside_log_err("<CIAS> wav file too small or stat failed: %s", filepath);
            fclose(fp);
            goto done;
        }

        // 搜索WAV的"data"chunk, 而非硬编码偏移44字节
        // WAV文件可能包含LIST/fact等额外chunk, data偏移不固定
        int pcm_offset = -1;
        int pcm_len = 0;
        {
            uint8_t chunk_hdr[8];  // 4字节chunk_id + 4字节chunk_size(小端)
            int pos = 12;  // 跳过RIFF头(12字节)
            while (pos + 8 <= st.st_size) {
                fseek(fp, pos, SEEK_SET);
                if (fread(chunk_hdr, 1, 8, fp) != 8) break;
                if (memcmp(chunk_hdr, "data", 4) == 0) {
                    pcm_len = chunk_hdr[4] | (chunk_hdr[5] << 8) | (chunk_hdr[6] << 16) | (chunk_hdr[7] << 24);
                    pcm_offset = pos + 8;
                    break;
                }
                // 跳过当前chunk: 8字节头 + chunk_size(向上对齐到偶数)
                int chunk_size = chunk_hdr[4] | (chunk_hdr[5] << 8) | (chunk_hdr[6] << 16) | (chunk_hdr[7] << 24);
                pos += 8 + ((chunk_size + 1) & ~1);
            }
        }
        if (pcm_offset < 0 || pcm_len <= 0) {
            joyinside_log_err("<CIAS> wav no data chunk found: %s", filepath);
            fclose(fp);
            goto done;
        }
        fseek(fp, pcm_offset, SEEK_SET);

        uint8_t *pcm_buf = (uint8_t *)heap_caps_malloc(pcm_len, MALLOC_CAP_SPIRAM);
        if (!pcm_buf) {
            joyinside_log_err("<CIAS> wav pcm malloc failed, size=%d", pcm_len);
            fclose(fp);
            goto done;
        }

        int read_len = fread(pcm_buf, 1, pcm_len, fp);
        fclose(fp);

        if (read_len <= 0) {
            joyinside_log_err("<CIAS> wav read failed");
            heap_caps_free(pcm_buf);
            goto done;
        }

        joyinside_log_info("<CIAS> wav prompt: %s, pcm_size=%d", filepath, read_len);

        // 清空PCM完成信号量(防止上次残留)
        xSemaphoreTake(_play.pcm_done_sem, 0);

        // ---- 状态转换: 任意 -> PCM ----
        xSemaphoreTake(_play.state_mutex, portMAX_DELAY);

        // OPUS或OPUS_DRAINING状态都需要等US673停止播放后才能切PCM
        bool need_stop_opus = (_play.state == PLAY_OPUS || _play.state == PLAY_OPUS_DRAINING);
        if (need_stop_opus) {
            play_set_state(PLAY_OPUS_DRAINING);
        }
        xSemaphoreGive(_play.state_mutex);

        // opus打断: 发INTERRUPT_TTS_PLAY, US673会内部淡出并回PLAY_TTS_END
        if (need_stop_opus) {
            play_data_queue_reset();
            cias_message_send(BYLE_CODEC_INTERRUPT_TTS_PLAY, DEF_FILL, 0, NULL);
            // 等US673回PLAY_TTS_END(US673内部淡出后自动发), 最多等3秒
            if (xSemaphoreTake(_play.pcm_done_sem, pdMS_TO_TICKS(3000)) != pdPASS) {
                // 超时: 强制停止
                joyinside_log_warn("<CIAS> opus interrupt timeout, force stop");
                cias_message_send(BYLE_CODEC_NET_PLAY_STOP, DEF_FILL, 0, NULL);
                vTaskDelay(pdMS_TO_TICKS(100));
                xSemaphoreTake(_play.state_mutex, portMAX_DELAY);
                if (_play.state == PLAY_OPUS_DRAINING) {
                    play_set_state(PLAY_IDLE);
                }
                xSemaphoreGive(_play.state_mutex);
            }
        }

        xSemaphoreTake(_play.state_mutex, portMAX_DELAY);

        // 释放旧的PCM数据(如果有的话, 理论上不会有)
        if (_play.pcm_data) {
            heap_caps_free(_play.pcm_data);
            _play.pcm_data = NULL;
        }

        // PCM数据淡入淡出处理, 防止解码器切换时DAC瞬态产生pop声
        // 淡入: 前640个采样从0渐增到原始值
        // 淡出: 最后640个采样从原始值渐减到0
        int total_samples = read_len / 2;
        int fade_n = (total_samples < FADE_SAMPLES) ? total_samples : FADE_SAMPLES;
        int16_t *pcm16 = (int16_t *)pcm_buf;
        for (int i = 0; i < fade_n; i++) {
            // 淡入: 前fade_n个采样
            pcm16[i] = (int16_t)((int32_t)pcm16[i] * i / fade_n);
            // 淡出: 最后fade_n个采样
            int out_idx = total_samples - fade_n + i;
            pcm16[out_idx] = (int16_t)((int32_t)pcm16[out_idx] * (fade_n - i) / fade_n);
        }

        // 设置PCM播放上下文
        _play.pcm_data = pcm_buf;
        _play.pcm_len = read_len;
        _play.pcm_sent_offset = 0;
        _play.pcm_data_end = false;
        _play.pcm_tts_end = false;

        // 切换解码类型为PCM
        uint32_t dec_type = AUDIO_CODING_PCM;
        cias_message_send(BYLE_CODEC_SET_DEC_TYPE, DEF_FILL, 4, (uint8_t *)&dec_type);
        // 等待US673完成解码器切换, 避免opus解码器解PCM数据产生杂音
        vTaskDelay(pdMS_TO_TICKS(50));

        // 通知US673开始播放
        cias_message_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL);

        play_set_state(PLAY_PCM);
        xSemaphoreGive(_play.state_mutex);

        // ---- 等待PCM播放完成 ----
        // pcm_done_sem 会在两种情况下被Give:
        //   1. PLAY_DATA_GET 中 PCM数据发完时
        //   2. PLAY_TTS_END 中 US673播完PCM时
        // 等两次Give(数据发完 + TTS播完), 或者超时
        int play_ms = (read_len * 1000) / 32000 + 3000;
        if (play_ms < 3000) play_ms = 3000;

        // 第一次Take: 等PCM数据发完
        if (xSemaphoreTake(_play.pcm_done_sem, pdMS_TO_TICKS(play_ms)) != pdPASS) {
            joyinside_log_warn("<CIAS> wav prompt: wait data end timeout");
        }

        // 如果US673还没播完PCM(TTS_END没来), 等待
        {
            bool tts_end;
            xSemaphoreTake(_play.state_mutex, portMAX_DELAY);
            tts_end = _play.pcm_tts_end;
            xSemaphoreGive(_play.state_mutex);
            if (!tts_end) {
                // 按PCM时长估算等待, 加余量
                int pcm_ms = (read_len * 1000) / 32000 + 500;
                if (xSemaphoreTake(_play.pcm_done_sem, pdMS_TO_TICKS(pcm_ms)) != pdPASS) {
                    joyinside_log_warn("<CIAS> wav prompt: wait TTS end timeout");
                }
            }
        }

        // ---- PCM播放完成, 恢复Opus ----
        xSemaphoreTake(_play.state_mutex, portMAX_DELAY);

        // 恢复解码类型为Opus
        dec_type = AUDIO_CODING_OPUS;
        cias_message_send(BYLE_CODEC_SET_DEC_TYPE, DEF_FILL, 4, (uint8_t *)&dec_type);
        // 等待US673完成解码器切换
        vTaskDelay(pdMS_TO_TICKS(50));

        play_set_state(PLAY_IDLE);

        // 清理PCM缓冲
        if (_play.pcm_data) {
            heap_caps_free(_play.pcm_data);
            _play.pcm_data = NULL;
        }

        xSemaphoreGive(_play.state_mutex);

        joyinside_log_info("<CIAS> wav prompt done, dec_type restored to opus");
        success = true;

    done:
        // 回调通知
        if (req.cb) {
            req.cb(req.uri, success);
        }
        free(req.uri);
    }

    joyinside_log_info("<CIAS> wav task exit");
    _play.wav_task_handle = NULL;
    vTaskDelete(NULL);
}

bool cias_play_wav_prompt(const char *uri, cias_wav_prompt_cb_t cb)
{
    if (!uri || !_play.wav_queue) return false;

    wav_request_t req = {
        .uri = strdup(uri),
        .cb = cb,
    };
    if (!req.uri) return false;

    if (xQueueSend(_play.wav_queue, &req, 0) != pdPASS) {
        joyinside_log_warn("<CIAS> wav queue full, drop: %s", uri);
        free(req.uri);
        return false;
    }
    return true;
}