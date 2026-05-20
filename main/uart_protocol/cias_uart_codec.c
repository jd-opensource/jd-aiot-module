#include <string.h>
#include <stdlib.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/event_groups.h"
#include "esp_log.h"
#include "driver/uart.h"

#include "cias_uart_codec.h"
#include "joyinside_log.h"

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

static const char *TAG = "cias_uart";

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

// 构造并发送一帧CIAS协议数据
void cias_message_send(uint16_t cmd, cias_fill_type_t type, int len, const uint8_t *buf)
{
    if (!_g_cias.running) return;

    int total_len = sizeof(cias_standard_head_t) + len;
    uint8_t *send_buf = malloc(total_len);
    if (!send_buf) {
        joyinside_log_err("<CIAS> send malloc failed, size=%d", total_len);
        return;
    }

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

    // 0x020B是高频音频数据, 只打首帧; 其他命令正常打印
    if (cmd != BYLE_CODEC_PLAY_DATA_RECV) {
        joyinside_log_info("<CIAS> TX cmd=0x%04X, len=%d", cmd, len);
    }

    free(send_buf);
}

// 缓存opus解码数据(云端下发), 等US673通过PLAY_DATA_GET拉取时再发送
static bool _play_first_frame = true;
static bool _encode_first_frame = true;
static bool _play_queue_empty_logged = false;
static bool _play_active = false;  // US673是否在播放中
void cias_send_play_data(const uint8_t *opus_data, int len)
{
    if (!_g_cias.play_data_queue) return;
    if (len > ENCODE_DATA_MAX_LEN) {
        joyinside_log_warn("<CIAS> play packet too large: %d", len);
        return;
    }
    // 如果上一次TTS已播放完(不活跃), 新TTS来了需要重新发NET_PLAY_START
    if (!_play_active) {
        cias_send_play_start();
        joyinside_log_info("<CIAS> new TTS session, send NET_PLAY_START");
        _play_active = true;
    }
    // 如果之前queue空过(US673可能已超时停止拉取), 重新触发拉取
    if (_play_queue_empty_logged) {
        cias_message_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL);
        joyinside_log_info("<CIAS> re-send NET_PLAY_START (US673 may have stopped pulling)");
        _play_queue_empty_logged = false;
    }
    if (_play_first_frame) {
        joyinside_log_info("<CIAS> first play data, len=%d, bytes: %02X %02X %02X %02X %02X %02X %02X %02X",
            len, opus_data[0], opus_data[1], opus_data[2], opus_data[3],
            opus_data[4], opus_data[5], opus_data[6], opus_data[7]);
        _play_first_frame = false;
    }
    _play_queue_empty_logged = false;
    play_packet_t pkt;
    pkt.len = len;
    memcpy(pkt.data, opus_data, len);
    if (xQueueSend(_g_cias.play_data_queue, &pkt, 0) != pdPASS) {
        // 队列满, 丢弃最旧的帧腾位置, 保证最新帧不丢失
        play_packet_t old;
        if (xQueueReceive(_g_cias.play_data_queue, &old, 0) == pdPASS) {
            xQueueSend(_g_cias.play_data_queue, &pkt, 0);
        }
    }
}

// 通知US673开始播放
void cias_send_play_start(void)
{
    _play_first_frame = true;
    _play_active = true;
    cias_message_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL);
}

// 通知US673播放数据结束
void cias_send_play_data_end(void)
{
    _play_active = false;
    cias_message_send(BYLE_CODEC_PLAY_DATA_END, DEF_FILL, 0, NULL);
}

// 重置下行播放数据缓冲
void cias_play_data_reset(void)
{
    if (!_g_cias.play_data_queue) return;
    play_packet_t pkt;
    while (xQueueReceive(_g_cias.play_data_queue, &pkt, 0) == pdPASS) {
        // drop
    }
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

// 查询是否有编码数据可读
bool cias_has_encode_data(void)
{
    return _g_cias.encode_data_queue && uxQueueMessagesWaiting(_g_cias.encode_data_queue) > 0;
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
    // 控制命令全打印, 高频数据命令只打首帧
    static bool _pcm_middle_logged = false;
    static bool _play_data_get_logged = false;
    if (cmd == BYLE_CODEC_PCM_MIDDLE) {
        if (!_pcm_middle_logged) {
            joyinside_log_info("<CIAS> RX PCM_MIDDLE (audio stream started), len=%d", len);
            _pcm_middle_logged = true;
        }
    } else if (cmd == BYLE_CODEC_PLAY_DATA_GET) {
        if (!_play_data_get_logged) {
            joyinside_log_info("<CIAS> RX PLAY_DATA_GET (playback pull started)");
            _play_data_get_logged = true;
        }
    } else {
        joyinside_log_info("<CIAS> RX cmd=0x%04X, len=%d", cmd, len);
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
        _encode_first_frame = true;
        _pcm_middle_logged = false;
        // VAD_START也触发唤醒(有些场景WAKE_UP先于VAD_START,有些只有VAD_START)
        trigger_wake_up();
        break;

    case BYLE_CODEC_PCM_MIDDLE: {
        // US673上传的opus编码数据, 放入队列供上层读取发送
        if (len > ENCODE_DATA_MAX_LEN) {
            joyinside_log_warn("<CIAS> encode packet too large: %d", len);
            break;
        }
        if (_encode_first_frame) {
            joyinside_log_info("<CIAS> first PCM_MIDDLE, len=%d, bytes: %02X %02X %02X %02X %02X %02X %02X %02X", 
                len, data[0], data[1], data[2], data[3], data[4], data[5], data[6], data[7]);
            _encode_first_frame = false;
        }
        encode_packet_t pkt;
        pkt.len = len;
        memcpy(pkt.data, data, len);
        if (xQueueSend(_g_cias.encode_data_queue, &pkt, 0) != pdPASS) {
            // queue满(WebSocket未连接时无人消费), 静默丢弃
        } else {
#ifdef CONFIG_USE_US673_UART_CODEC
            // 通知cloud_send_task有编码数据可发送
            extern void joyinside_cloud_audio_send_start(void);
            joyinside_cloud_audio_send_start();
#else
            // 通知opus_task有编码数据可消费
            extern int opus_encode_start(void);
            opus_encode_start();
#endif
        }
        break;
    }

    case BYLE_CODEC_PCM_FINISH:
        joyinside_log_info("<CIAS> PCM finish");
        // 通知上层录音上传结束, 停止云端音频发送
        extern void joyinside_cloud_audio_send_stop(void);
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

    case BYLE_CODEC_PLAY_DATA_GET:
        // US673请求播放数据(拉取模式), 尽可能多地从队列取出帧合并发送(不超过1024字节)
        if (_g_cias.play_data_queue && _g_cias.play_send_buf) {
            int total_len = 0;
            play_packet_t pkt;
            while (xQueueReceive(_g_cias.play_data_queue, &pkt, 0) == pdPASS) {
                if (total_len + pkt.len > CIAS_MAX_DATA_LEN) {
                    // 超过1024, 这帧放回去下次发
                    xQueueSendToFront(_g_cias.play_data_queue, &pkt, 0);
                    break;
                }
                memcpy(_g_cias.play_send_buf + total_len, pkt.data, pkt.len);
                total_len += pkt.len;
            }
            if (total_len > 0) {
                cias_message_send(BYLE_CODEC_PLAY_DATA_RECV, DEF_FILL, total_len, _g_cias.play_send_buf);
            } else {
                // queue为空, US673会重试
                if (!_play_queue_empty_logged) {
                    joyinside_log_info("<CIAS> PLAY_DATA_GET but queue empty (waiting for cloud data)");
                    _play_queue_empty_logged = true;
                }
            }
        }
        break;

    case BYLE_CODEC_PLAY_TTS_END:
        joyinside_log_info("<CIAS> TTS play end");
        _play_active = false;
#ifndef CONFIG_USE_US673_UART_CODEC
        // 重置下行播放首帧标记
        extern void opus_decodec_reset(void);
        opus_decodec_reset();
#endif
        _play_data_get_logged = false;
        break;

    case BYLE_CODEC_SET_AUDIO_VOLUME:
        if (len >= 1) {
            joyinside_log_info("<CIAS> set volume: %d", data[0]);
        }
        break;

    case BYLE_CODEC_CIAS_AUDIO_SYS_READY:
        joyinside_log_info("<CIAS> audio system ready");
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
                // 滑动窗口查找magic
                bool found = false;
                for (int i = 1; i < 4; i++) {
                    if (_g_cias.frame_buf[i] == 0xA5) {
                        int new_len = 4 - i;
                        memmove(_g_cias.frame_buf, &_g_cias.frame_buf[i], new_len);
                        _g_cias.frame_index = new_len;
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    _g_cias.frame_index = 0;
                    if (byte == 0xA5) {
                        _g_cias.frame_buf[0] = byte;
                        _g_cias.frame_index = 1;
                    }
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
            // 帧接收完成, 处理
            cias_command_handler(
                _g_cias.current_header.type,
                _g_cias.frame_buf + sizeof(cias_standard_head_t),
                _g_cias.current_header.len
            );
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

    // UART2初始化
    uart_config_t uart_config = {
        .baud_rate = CIAS_UART_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    ESP_ERROR_CHECK(uart_driver_install(CIAS_UART_NUM, CIAS_UART_BUF_SIZE * 2, 0, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(CIAS_UART_NUM, &uart_config));
    ESP_ERROR_CHECK(uart_set_pin(CIAS_UART_NUM, CIAS_UART_TX_PIN, CIAS_UART_RX_PIN, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));

    // 编码数据队列
    _g_cias.encode_data_queue = xQueueCreate(ENCODE_DATA_QUEUE_LEN, sizeof(encode_packet_t));
    if (!_g_cias.encode_data_queue) {
        joyinside_log_err("<CIAS> create encode queue failed");
        return;
    }

    // 下行播放数据队列
    _g_cias.play_data_queue = xQueueCreate(PLAY_DATA_QUEUE_LEN, sizeof(play_packet_t));
    if (!_g_cias.play_data_queue) {
        joyinside_log_err("<CIAS> create play data queue failed");
        return;
    }

    // 发送互斥锁
    _g_cias.tx_mutex = xSemaphoreCreateMutex();
    if (!_g_cias.tx_mutex) {
        joyinside_log_err("<CIAS> create tx mutex failed");
        return;
    }

    // 下行合并发送缓冲(从PSRAM分配)
    _g_cias.play_send_buf = heap_caps_malloc(CIAS_MAX_DATA_LEN, MALLOC_CAP_SPIRAM);
    if (!_g_cias.play_send_buf) {
        joyinside_log_err("<CIAS> alloc play_send_buf failed");
        return;
    }

    _g_cias.running = true;
    _g_cias.parse_state = PARSE_STATE_MAGIC;
    _g_cias.frame_index = 0;

    // 创建接收任务
    BaseType_t ret = xTaskCreatePinnedToCore(cias_uart_rx_task, "cias_rx",
        6144, NULL, 8, &_g_cias.rx_task_handle, 1);
    if (ret != pdPASS) {
        joyinside_log_err("<CIAS> create cias rx task failed");
        _g_cias.running = false;
        return;
    }

    joyinside_log_info("<CIAS> uart codec init success (UART2, TX=17, RX=18, 1Mbps)");

    // 等待US673音频系统就绪后配置编解码类型为opus
    vTaskDelay(pdMS_TO_TICKS(500));
    // SET_DEC_TYPE: 解码类型 = opus (0x00100000, 小端4字节)
    uint32_t dec_type = 0x00100000; // AUDIO_CODING_OPUS
    cias_message_send(BYLE_CODEC_SET_DEC_TYPE, DEF_FILL, 4, (uint8_t *)&dec_type);
    // SET_ENC_TYPE: 编码类型 = opus
    uint32_t enc_type = 0x00100000; // AUDIO_CODING_OPUS
    cias_message_send(BYLE_CODEC_SET_ENC_TYPE, DEF_FILL, 4, (uint8_t *)&enc_type);
    joyinside_log_info("<CIAS> set dec/enc type to opus(0x00100000)");
}

void cias_uart_codec_deinit(void)
{
    if (!_g_cias.running) return;

    _g_cias.running = false;
    vTaskDelay(pdMS_TO_TICKS(100));

    if (_g_cias.rx_task_handle) {
        vTaskDelete(_g_cias.rx_task_handle);
        _g_cias.rx_task_handle = NULL;
    }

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

    if (_g_cias.play_send_buf) {
        heap_caps_free(_g_cias.play_send_buf);
        _g_cias.play_send_buf = NULL;
    }

    uart_driver_delete(CIAS_UART_NUM);
}