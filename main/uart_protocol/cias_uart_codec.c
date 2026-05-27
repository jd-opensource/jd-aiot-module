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
#include "joyinside_event.h"

// UART2配置
#define CIAS_UART_NUM       UART_NUM_2
#define CIAS_UART_TX_PIN    17
#define CIAS_UART_RX_PIN    18
#define CIAS_UART_BAUD      1000000
#define CIAS_UART_BUF_SIZE  2048

#define ENCODE_DATA_QUEUE_LEN   50
#define PLAY_DATA_QUEUE_LEN     50

enum { PARSE_STATE_MAGIC = 0, PARSE_STATE_HEADER, PARSE_STATE_DATA };

// ---- 播放: 无状态机, US673拉取模式 ----
// 只跟踪是否已发过NET_PLAY_START_CODEC(避免重复发)
static bool _play_started;

static struct {
    bool running;
    uint8_t frame_buf[CIAS_FRAME_BUF_LEN];
    uint16_t frame_index;
    uint8_t parse_state;
    cias_standard_head_t current_header;
    QueueHandle_t encode_data_queue;
    QueueHandle_t play_data_queue;
    TaskHandle_t rx_task_handle;
    SemaphoreHandle_t tx_mutex;
    SemaphoreHandle_t audio_ready_sem;
    uint8_t *play_send_buf;
} _g_cias;

typedef struct { int len; uint8_t data[ENCODE_DATA_MAX_LEN]; } encode_packet_t;
typedef struct { int len; uint8_t data[ENCODE_DATA_MAX_LEN]; } play_packet_t;

static uint16_t cias_calculate_checksum(const uint8_t *data, uint16_t data_len)
{
    uint32_t sum = 0;
    for (int i = 0; i < data_len; i++) sum += data[i];
    return (uint16_t)(sum & 0xFFFF);
}

void cias_message_send(uint16_t cmd, cias_fill_type_t type, int len, const uint8_t *buf)
{
    if (!_g_cias.running) return;
    int total_len = sizeof(cias_standard_head_t) + len;
    if (total_len > CIAS_FRAME_BUF_LEN) return;

    uint8_t send_buf[CIAS_FRAME_BUF_LEN];
    cias_standard_head_t *head = (cias_standard_head_t *)send_buf;
    head->magic = CIAS_STANDARD_MAGIC;
    head->type = cmd; head->len = len; head->version = 0x01;
    head->fill_data = type; head->checksum = 0;
    if (len > 0 && buf) {
        memcpy(send_buf + sizeof(cias_standard_head_t), buf, len);
        head->checksum = cias_calculate_checksum(buf, len);
    }
    xSemaphoreTake(_g_cias.tx_mutex, portMAX_DELAY);
    uart_write_bytes(CIAS_UART_NUM, send_buf, total_len);
    xSemaphoreGive(_g_cias.tx_mutex);

    if (cmd != BYLE_CODEC_PLAY_DATA_RECV) {
        joyinside_log_info("<CIAS> TX cmd=0x%04X len=%d", cmd, len);
    }
}

static void play_data_queue_reset(void)
{
    if (!_g_cias.play_data_queue) return;
    play_packet_t pkt;
    while (xQueueReceive(_g_cias.play_data_queue, &pkt, 0) == pdPASS);
}

// ---- 播放API(纯opus, 无状态机) ----

void cias_send_play_data(const uint8_t *opus_data, int len)
{
    if (!_g_cias.play_data_queue) return;
    if (len > ENCODE_DATA_MAX_LEN) return;

    if (!_play_started) {
        _play_started = true;
        cias_message_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL);
    }

    play_packet_t pkt;
    pkt.len = len;
    memcpy(pkt.data, opus_data, len);
    if (xQueueSend(_g_cias.play_data_queue, &pkt, 0) != pdPASS) {
        play_data_queue_reset();
        xQueueSend(_g_cias.play_data_queue, &pkt, 0);
    }
}

void cias_send_play_data_end(void)
{
    _play_started = false;
    cias_message_send(BYLE_CODEC_PLAY_DATA_END, DEF_FILL, 0, NULL);
}

void cias_play_data_reset(void) { play_data_queue_reset(); }

int cias_recv_encode_data(uint8_t *buf, int buf_len, int timeout_ms)
{
    encode_packet_t pkt;
    if (xQueueReceive(_g_cias.encode_data_queue, &pkt, pdMS_TO_TICKS(timeout_ms)) != pdPASS) return 0;
    int copy_len = pkt.len > buf_len ? buf_len : pkt.len;
    memcpy(buf, pkt.data, copy_len);
    return copy_len;
}

void cias_encode_data_reset(void)
{
    if (!_g_cias.encode_data_queue) return;
    encode_packet_t pkt;
    while (xQueueReceive(_g_cias.encode_data_queue, &pkt, 0) == pdPASS);
}

// ---- WAV提示音: 通过0x0218命令发文件名给US673 ----

bool cias_play_wav_prompt(const char *uri, cias_wav_prompt_cb_t cb)
{
    if (!uri) return false;

    const char *name_start = strrchr(uri, '/');
    name_start = name_start ? name_start + 1 : uri;

    char name[64] = {0};
    int name_len = strlen(name_start);
    if (name_len > 4 && strcasecmp(name_start + name_len - 4, ".wav") == 0) name_len -= 4;
    if (name_len >= (int)sizeof(name)) name_len = sizeof(name) - 1;
    memcpy(name, name_start, name_len);

    joyinside_log_info("<CIAS> wav prompt: %s -> send 0x0218 name=%s", uri, name);
    cias_message_send(BYLE_CODEC_PLAY_LOCAL_VOICE, DEF_FILL, name_len, (const uint8_t *)name);
    return true;
}

// ---- 命令处理 ----

extern void joyinside_cloud_audio_send_start(void);
extern void joyinside_cloud_audio_send_stop(void);
extern void set_talk_status(uint16_t talk);

static void cias_command_handler(uint16_t cmd, const uint8_t *data, uint16_t len)
{
    if (cmd != BYLE_CODEC_PCM_MIDDLE && cmd != BYLE_CODEC_PLAY_DATA_GET) {
        joyinside_log_info("<CIAS> RX cmd=0x%04X len=%d", cmd, len);
    }

    switch (cmd) {
    case BYLE_CODEC_WAKE_UP:
        set_talk_status(1);
        joyinside_set_event(0x10000);
        break;
    case BYLE_CODEC_VAD_START:
        cias_encode_data_reset();
        break;
    case BYLE_CODEC_PCM_MIDDLE: {
        if (len > ENCODE_DATA_MAX_LEN) break;
        encode_packet_t pkt;
        pkt.len = len; memcpy(pkt.data, data, len);
        if (xQueueSend(_g_cias.encode_data_queue, &pkt, 0) == pdPASS)
            joyinside_cloud_audio_send_start();
        break;
    }
    case BYLE_CODEC_PCM_FINISH:
        joyinside_cloud_audio_send_stop();
        break;
    case BYLE_CODEC_VAD_END:
    case BYLE_CODEC_EXIT_WAKE_UP:
        set_talk_status(0);
        break;
    case BYLE_CODEC_PLAY_DATA_GET: {
        // US673来拉数据, 无条件从队列取
        int send_len = 0;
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
        }
        if (send_len > 0)
            cias_message_send(BYLE_CODEC_PLAY_DATA_RECV, DEF_FILL, send_len, _g_cias.play_send_buf);
        break;
    }
    case BYLE_CODEC_PLAY_TTS_END:
        // US673通知播放结束, 清状态
        _play_started = false;
        play_data_queue_reset();
        break;
    case BYLE_CODEC_CIAS_AUDIO_SYS_READY:
        if (_g_cias.audio_ready_sem) xSemaphoreGive(_g_cias.audio_ready_sem);
        break;
    default:
        break;
    }
}

// ---- 帧解析 + RX任务 + init/deinit ----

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
                bool found = false;
                for (int i = 1; i < 4; i++) {
                    if (_g_cias.frame_buf[i] == 0xA5 || _g_cias.frame_buf[i] == 0x5A) {
                        int new_len = 4 - i;
                        memmove(_g_cias.frame_buf, &_g_cias.frame_buf[i], new_len);
                        _g_cias.frame_index = new_len;
                        found = true; break;
                    }
                }
                if (!found) _g_cias.frame_index = 0;
            }
        }
        break;
    case PARSE_STATE_HEADER:
        _g_cias.frame_buf[_g_cias.frame_index++] = byte;
        if (_g_cias.frame_index == sizeof(cias_standard_head_t)) {
            memcpy(&_g_cias.current_header, _g_cias.frame_buf, sizeof(cias_standard_head_t));
            if (_g_cias.current_header.len > 0) {
                if (_g_cias.current_header.len > CIAS_MAX_DATA_LEN) {
                    _g_cias.parse_state = PARSE_STATE_MAGIC; _g_cias.frame_index = 0; break;
                }
                _g_cias.parse_state = PARSE_STATE_DATA;
            } else {
                cias_command_handler(_g_cias.current_header.type, NULL, 0);
                _g_cias.parse_state = PARSE_STATE_MAGIC; _g_cias.frame_index = 0;
            }
        }
        break;
    case PARSE_STATE_DATA:
        _g_cias.frame_buf[_g_cias.frame_index++] = byte;
        if (_g_cias.frame_index >= sizeof(cias_standard_head_t) + _g_cias.current_header.len) {
            uint8_t *data_ptr = _g_cias.frame_buf + sizeof(cias_standard_head_t);
            uint16_t calc = cias_calculate_checksum(data_ptr, _g_cias.current_header.len);
            if (calc == _g_cias.current_header.checksum)
                cias_command_handler(_g_cias.current_header.type, data_ptr, _g_cias.current_header.len);
            _g_cias.parse_state = PARSE_STATE_MAGIC; _g_cias.frame_index = 0;
        }
        break;
    }
}

static void cias_uart_rx_task(void *arg)
{
    uint8_t *rx_buf = malloc(CIAS_UART_BUF_SIZE);
    if (!rx_buf) { vTaskDelete(NULL); return; }
    while (_g_cias.running) {
        int len = uart_read_bytes(CIAS_UART_NUM, rx_buf, CIAS_UART_BUF_SIZE, pdMS_TO_TICKS(10));
        if (len > 0) for (int i = 0; i < len; i++) cias_frame_parse(rx_buf[i]);
    }
    free(rx_buf); vTaskDelete(NULL);
}

void cias_uart_codec_init(void)
{
    if (_g_cias.running) return;
    memset(&_g_cias, 0, sizeof(_g_cias));
    _play_started = false;

    uart_config_t cfg = {
        .baud_rate = CIAS_UART_BAUD, .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE, .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE, .source_clk = UART_SCLK_DEFAULT,
    };
    if (uart_driver_install(CIAS_UART_NUM, CIAS_UART_BUF_SIZE*2, 0, 0, NULL, 0) != ESP_OK ||
        uart_param_config(CIAS_UART_NUM, &cfg) != ESP_OK ||
        uart_set_pin(CIAS_UART_NUM, CIAS_UART_TX_PIN, CIAS_UART_RX_PIN, -1, -1) != ESP_OK) goto fail;

    _g_cias.encode_data_queue = xQueueCreate(ENCODE_DATA_QUEUE_LEN, sizeof(encode_packet_t));
    _g_cias.play_data_queue = xQueueCreate(PLAY_DATA_QUEUE_LEN, sizeof(play_packet_t));
    _g_cias.tx_mutex = xSemaphoreCreateMutex();
    _g_cias.audio_ready_sem = xSemaphoreCreateBinary();
    _g_cias.play_send_buf = heap_caps_malloc(CIAS_MAX_DATA_LEN, MALLOC_CAP_SPIRAM);
    if (!_g_cias.encode_data_queue || !_g_cias.play_data_queue || !_g_cias.tx_mutex ||
        !_g_cias.audio_ready_sem || !_g_cias.play_send_buf) goto fail;

    _g_cias.running = true;
    xTaskCreatePinnedToCore(cias_uart_rx_task, "cias_rx", 6144, NULL, 8, &_g_cias.rx_task_handle, 1);

    joyinside_log_info("<CIAS> init OK (UART2, 1Mbps)");
    xSemaphoreTake(_g_cias.audio_ready_sem, pdMS_TO_TICKS(3000));

    uint32_t dec = 0x00100000;
    cias_message_send(BYLE_CODEC_SET_DEC_TYPE, DEF_FILL, 4, (uint8_t *)&dec);
    uint32_t enc = 0x00100000;
    cias_message_send(BYLE_CODEC_SET_ENC_TYPE, DEF_FILL, 4, (uint8_t *)&enc);
    return;

fail:
    joyinside_log_err("<CIAS> init failed");
    _g_cias.running = false;
    if (_g_cias.play_send_buf) heap_caps_free(_g_cias.play_send_buf);
    if (_g_cias.audio_ready_sem) vSemaphoreDelete(_g_cias.audio_ready_sem);
    if (_g_cias.tx_mutex) vSemaphoreDelete(_g_cias.tx_mutex);
    if (_g_cias.play_data_queue) vQueueDelete(_g_cias.play_data_queue);
    if (_g_cias.encode_data_queue) vQueueDelete(_g_cias.encode_data_queue);
    uart_driver_delete(CIAS_UART_NUM);
}

void cias_uart_codec_deinit(void)
{
    if (!_g_cias.running) return;
    _g_cias.running = false;
    vTaskDelay(pdMS_TO_TICKS(50));
    if (_g_cias.rx_task_handle) vTaskDelete(_g_cias.rx_task_handle);
    if (_g_cias.encode_data_queue) vQueueDelete(_g_cias.encode_data_queue);
    if (_g_cias.play_data_queue) vQueueDelete(_g_cias.play_data_queue);
    if (_g_cias.tx_mutex) vSemaphoreDelete(_g_cias.tx_mutex);
    if (_g_cias.audio_ready_sem) vSemaphoreDelete(_g_cias.audio_ready_sem);
    if (_g_cias.play_send_buf) heap_caps_free(_g_cias.play_send_buf);
    uart_driver_delete(CIAS_UART_NUM);
}