#include <string.h>
#include <stdlib.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "driver/uart.h"
#include "driver/gpio.h"

#include "cias_uart_codec.h"
#include "cias_ota.h"
#include "joyinside_log.h"
#include "joyinside_event.h"

// ---- UART配置 ----
#define CIAS_UART_NUM       UART_NUM_2
#define CIAS_UART_TX_PIN    17
#define CIAS_UART_RX_PIN    18
#define CIAS_UART_BAUD      1000000
#define CIAS_UART_BUF_SIZE  2048

#define ENCODE_DATA_QUEUE_LEN   50
#define PLAY_RING_BUF_SIZE      (500 * 1024)

enum { PARSE_STATE_MAGIC = 0, PARSE_STATE_HEADER, PARSE_STATE_DATA };

// ---- 全局状态 ----
static struct {
    bool running;
    bool play_started;              // 是否已发NET_PLAY_START(控制首轮发送)
    uint8_t frame_buf[CIAS_FRAME_BUF_LEN];
    uint16_t frame_index;
    uint8_t parse_state;
    cias_standard_head_t current_header;
    QueueHandle_t encode_data_queue;
    // 下行mp3播放: PSRAM环形缓冲, US673拉取模式
    uint8_t *play_ring_buf;
    int play_ring_head;             // 写位置
    int play_ring_tail;             // 读位置
    int play_ring_used;             // 已用字节数
    // 播放统计(调试用, 每轮play_started=true时重置)
    int stat_in_bytes, stat_out_bytes, stat_drops;
    TaskHandle_t rx_task_handle;
    SemaphoreHandle_t tx_mutex;
    SemaphoreHandle_t audio_ready_sem;
    uint8_t *play_send_buf;
    uint8_t send_buf[CIAS_FRAME_BUF_LEN];
} _g;

typedef struct { int len; uint8_t data[ENCODE_DATA_MAX_LEN]; } encode_packet_t;

// ---- 校验和 ----
static uint16_t cias_calculate_checksum(const uint8_t *data, uint16_t data_len)
{
    uint32_t sum = 0;
    for (int i = 0; i < data_len; i++) sum += data[i];
    return (uint16_t)(sum & 0xFFFF);
}

// ---- CIAS帧发送 ----
void cias_message_send(uint16_t cmd, cias_fill_type_t type, int len, const uint8_t *buf)
{
    if (!_g.running) return;
    int total_len = sizeof(cias_standard_head_t) + len;
    if (total_len > CIAS_FRAME_BUF_LEN) return;

    xSemaphoreTake(_g.tx_mutex, portMAX_DELAY);
    cias_standard_head_t *head = (cias_standard_head_t *)_g.send_buf;
    head->magic = CIAS_STANDARD_MAGIC;
    head->type = cmd; head->len = len; head->version = 0x01;
    head->fill_data = type; head->checksum = 0;
    if (len > 0 && buf) {
        memcpy(_g.send_buf + sizeof(cias_standard_head_t), buf, len);
        head->checksum = cias_calculate_checksum(buf, len);
    }
    uart_write_bytes(CIAS_UART_NUM, _g.send_buf, total_len);
    xSemaphoreGive(_g.tx_mutex);

    if (cmd != BYLE_CODEC_PLAY_DATA_RECV) {
        if (len > 0) {
            char hex_str[128] = {0};
            int copy = len < 32 ? len : 32;
            for (int i = 0; i < copy; i++) {
                snprintf(hex_str + i * 3, sizeof(hex_str) - i * 3, "%02X ", buf[i]);
            }
            joyinside_log_info("<CIAS> TX cmd=0x%04X len=%d data=%s", cmd, len, hex_str);
        } else {
            joyinside_log_info("<CIAS> TX cmd=0x%04X len=%d", cmd, len);
        }
    }
}

// ---- 音量设置: 0~100映射到US673 0~15 ----

#define US673_VOLUME_MAX 15
#define US673_VOLUME_INPUT_MAX 100

void cias_set_volume(uint8_t volume_100)
{
    if (volume_100 > US673_VOLUME_INPUT_MAX) {
        joyinside_log_warn("cias_set_volume: invalid volume %d, max %d", volume_100, US673_VOLUME_INPUT_MAX);
        return;
    }
    uint8_t v = (uint8_t)((volume_100 * US673_VOLUME_MAX) / US673_VOLUME_INPUT_MAX);
    cias_message_send(BYLE_CODEC_SET_AUDIO_VOLUME, DEF_FILL, 1, &v);
}

// ---- Ring buffer辅助 ----

static void play_ring_reset(void)
{
    _g.play_ring_head = 0;
    _g.play_ring_tail = 0;
    _g.play_ring_used = 0;
}

// 向ring buf写入len字节, 空间不足时丢弃旧数据
static void play_ring_write(const uint8_t *data, int len)
{
    if (_g.play_ring_used + len > PLAY_RING_BUF_SIZE) {
        int discard = _g.play_ring_used + len - PLAY_RING_BUF_SIZE;
        _g.play_ring_tail = (_g.play_ring_tail + discard) % PLAY_RING_BUF_SIZE;
        _g.play_ring_used -= discard;
        _g.stat_drops++;
        joyinside_log_warn("<CIAS> play ring overflow, discard %dB", discard);
    }
    int first = PLAY_RING_BUF_SIZE - _g.play_ring_head;
    if (first >= len) {
        memcpy(_g.play_ring_buf + _g.play_ring_head, data, len);
    } else {
        memcpy(_g.play_ring_buf + _g.play_ring_head, data, first);
        memcpy(_g.play_ring_buf, data + first, len - first);
    }
    _g.play_ring_head = (_g.play_ring_head + len) % PLAY_RING_BUF_SIZE;
    _g.play_ring_used += len;
}

// 从ring buf读取最多max_len字节到buf, 返回实际读取长度
static int play_ring_read(uint8_t *buf, int max_len)
{
    if (_g.play_ring_used == 0) return 0;
    int read_len = _g.play_ring_used > max_len ? max_len : _g.play_ring_used;
    int first = PLAY_RING_BUF_SIZE - _g.play_ring_tail;
    if (first >= read_len) {
        memcpy(buf, _g.play_ring_buf + _g.play_ring_tail, read_len);
    } else {
        memcpy(buf, _g.play_ring_buf + _g.play_ring_tail, first);
        memcpy(buf + first, _g.play_ring_buf, read_len - first);
    }
    _g.play_ring_tail = (_g.play_ring_tail + read_len) % PLAY_RING_BUF_SIZE;
    _g.play_ring_used -= read_len;
    return read_len;
}

// ---- 下行mp3播放API ----

void cias_send_play_data(const uint8_t *data, int len)
{
    if (!_g.play_ring_buf || len <= 0 || len > PLAY_DATA_MAX_LEN) return;

    if (!_g.play_started) {
        _g.play_started = true;
        _g.stat_in_bytes = _g.stat_out_bytes = _g.stat_drops = 0;
        cias_message_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL);
    }

    play_ring_write(data, len);
    _g.stat_in_bytes += len;
}

void cias_send_play_data_end(void)
{
    joyinside_log_info("<CIAS> play stats: in=%dB out=%dB drops=%d",
        _g.stat_in_bytes, _g.stat_out_bytes, _g.stat_drops);
    _g.play_started = false;
    cias_message_send(BYLE_CODEC_NET_PLAY_STOP, DEF_FILL, 0, NULL);
    cias_message_send(BYLE_CODEC_PLAY_DATA_END, DEF_FILL, 0, NULL);
}

void cias_play_data_reset(void) { play_ring_reset(); }

bool cias_play_is_active(void) { return _g.play_ring_used > 0; }

// ---- 上行opus编码API ----

int cias_recv_encode_data(uint8_t *buf, int buf_len, int timeout_ms)
{
    encode_packet_t pkt;
    if (xQueueReceive(_g.encode_data_queue, &pkt, pdMS_TO_TICKS(timeout_ms)) != pdPASS) return 0;
    int copy_len = pkt.len > buf_len ? buf_len : pkt.len;
    memcpy(buf, pkt.data, copy_len);
    return copy_len;
}

void cias_encode_data_reset(void)
{
    if (!_g.encode_data_queue) return;
    encode_packet_t pkt;
    while (xQueueReceive(_g.encode_data_queue, &pkt, 0) == pdPASS);
}

// ---- WAV提示音: 0x0218命令让US673本地播放 ----

bool cias_play_wav_prompt(const char *uri, cias_wav_prompt_cb_t cb)
{
    if (!uri) return false;

    const char *name_start = strrchr(uri, '/');
    name_start = name_start ? name_start + 1 : uri;

    char name[64] = {0};
    int name_len = strlen(name_start);
    if (name_len > 4 && strcasecmp(name_start + name_len - 4, ".wav") == 0) name_len -= 4;
    // US673 端会自动追加 .mp3 后缀，且完整文件名(含.mp3)硬限制 15 字节，
    // 所以我们发出去的 name 必须 ≤ 11 字节
    if (name_len > 11) name_len = 11;
    if (name_len >= (int)sizeof(name)) name_len = sizeof(name) - 1;
    memcpy(name, name_start, name_len);

    joyinside_log_info("<CIAS> wav prompt: %s -> 0x0218 name=%s", uri, name);
    cias_message_send(BYLE_CODEC_PLAY_LOCAL_VOICE, DEF_FILL, name_len, (const uint8_t *)name);
    return true;
}

// ---- US673命令处理 ----

extern void joyinside_cloud_audio_send_start(void);
extern void joyinside_cloud_audio_send_stop(void);

static void cias_command_handler(uint16_t cmd, const uint8_t *data, uint16_t len)
{
    if (cmd != BYLE_CODEC_PCM_MIDDLE && cmd != BYLE_CODEC_PLAY_DATA_GET) {
        if (len > 0) {
            char hex_str[128] = {0};
            int copy = len < 32 ? len : 32;
            for (int i = 0; i < copy; i++) {
                snprintf(hex_str + i * 3, sizeof(hex_str) - i * 3, "%02X ", data[i]);
            }
            joyinside_log_info("<CIAS> RX cmd=0x%04X len=%d data=%s", cmd, len, hex_str);
        } else {
            joyinside_log_info("<CIAS> RX cmd=0x%04X len=%d", cmd, len);
        }
    }

    switch (cmd) {
    case BYLE_CODEC_WAKE_UP: {
        extern bool get_audio_enable(void);
        if (!get_audio_enable()) {
            // 语音已关闭，直接通知 US673 退出唤醒
            cias_message_send(BYLE_CODEC_EXIT_WAKE_UP, DEF_FILL, 0, NULL);
            break;
        }
        joyinside_set_event(0x10000);  // JOYINSIDE_WAKEUP_EVENT
        break;
    }
    case BYLE_CODEC_VAD_START:
        cias_encode_data_reset();
        break;
    case BYLE_CODEC_PCM_MIDDLE: {
        if (len > ENCODE_DATA_MAX_LEN) break;
        encode_packet_t pkt;
        pkt.len = len; memcpy(pkt.data, data, len);
        if (xQueueSend(_g.encode_data_queue, &pkt, 0) == pdPASS)
            joyinside_cloud_audio_send_start();
        break;
    }
    case BYLE_CODEC_PCM_FINISH:
        joyinside_cloud_audio_send_stop();
        break;
    case BYLE_CODEC_VAD_END:
    case BYLE_CODEC_EXIT_WAKE_UP:
        break;
    case BYLE_CODEC_PLAY_DATA_GET: {
        int send_len = play_ring_read(_g.play_send_buf, CIAS_MAX_DATA_LEN);
        if (send_len > 0) {
            _g.stat_out_bytes += send_len;
            cias_message_send(BYLE_CODEC_PLAY_DATA_RECV, MP3_FILL, send_len, _g.play_send_buf);
        }
        break;
    }
    case BYLE_CODEC_PLAY_TTS_END:
        _g.play_started = false;
        play_ring_reset();
        break;
    case BYLE_CODEC_CIAS_AUDIO_SYS_READY:
        if (_g.audio_ready_sem) xSemaphoreGive(_g.audio_ready_sem);
        break;
    case BYLE_CODEC_CIAS_GET_VERSION:
        // US673版本号响应, 打印ASCII字符串
        if (len > 0) {
            char ver[64] = {0};
            int copy = len < (int)sizeof(ver) - 1 ? len : (int)sizeof(ver) - 1;
            memcpy(ver, data, copy);
            joyinside_log_info("<CIAS> US673 version: %s", ver);
        }
        break;
    default:
        // OTA相关帧(0x0501~0x0516)转发给cias_ota模块
        if ((cmd & 0xFF00) == 0x0500) {
            cias_ota_on_rx_frame(cmd, data, len);
            break;
        }
        break;
    }
}

// ---- 帧解析 ----

static void cias_frame_parse(uint8_t byte)
{
    switch (_g.parse_state) {
    case PARSE_STATE_MAGIC:
        _g.frame_buf[_g.frame_index++] = byte;
        if (_g.frame_index == 4) {
            uint32_t magic = *(uint32_t *)_g.frame_buf;
            if (magic == CIAS_STANDARD_MAGIC) {
                _g.parse_state = PARSE_STATE_HEADER;
                memcpy(&_g.current_header, _g.frame_buf, 4);
            } else {
                bool found = false;
                for (int i = 1; i < 4; i++) {
                    if (_g.frame_buf[i] == 0xA5 || _g.frame_buf[i] == 0x5A) {
                        int new_len = 4 - i;
                        memmove(_g.frame_buf, &_g.frame_buf[i], new_len);
                        _g.frame_index = new_len;
                        found = true; break;
                    }
                }
                if (!found) _g.frame_index = 0;
            }
        }
        break;
    case PARSE_STATE_HEADER:
        _g.frame_buf[_g.frame_index++] = byte;
        if (_g.frame_index == sizeof(cias_standard_head_t)) {
            memcpy(&_g.current_header, _g.frame_buf, sizeof(cias_standard_head_t));
            if (_g.current_header.len > 0) {
                if (_g.current_header.len > CIAS_MAX_DATA_LEN) {
                    _g.parse_state = PARSE_STATE_MAGIC; _g.frame_index = 0; break;
                }
                _g.parse_state = PARSE_STATE_DATA;
            } else {
                cias_command_handler(_g.current_header.type, NULL, 0);
                _g.parse_state = PARSE_STATE_MAGIC; _g.frame_index = 0;
            }
        }
        break;
    case PARSE_STATE_DATA:
        _g.frame_buf[_g.frame_index++] = byte;
        if (_g.frame_index >= sizeof(cias_standard_head_t) + _g.current_header.len) {
            uint8_t *data_ptr = _g.frame_buf + sizeof(cias_standard_head_t);
            uint16_t calc = cias_calculate_checksum(data_ptr, _g.current_header.len);
            if (calc == _g.current_header.checksum)
                cias_command_handler(_g.current_header.type, data_ptr, _g.current_header.len);
            _g.parse_state = PARSE_STATE_MAGIC; _g.frame_index = 0;
        }
        break;
    }
}

// ---- RX任务 + init/deinit ----

static void cias_uart_rx_task(void *arg)
{
    uint8_t *rx_buf = malloc(CIAS_UART_BUF_SIZE);
    if (!rx_buf) { vTaskDelete(NULL); return; }
    while (_g.running) {
        int len = uart_read_bytes(CIAS_UART_NUM, rx_buf, CIAS_UART_BUF_SIZE, pdMS_TO_TICKS(10));
        if (len > 0) for (int i = 0; i < len; i++) cias_frame_parse(rx_buf[i]);
    }
    free(rx_buf); vTaskDelete(NULL);
}

void cias_uart_codec_init(void)
{
    if (_g.running) return;
    memset(&_g, 0, sizeof(_g));

    uart_config_t cfg = {
        .baud_rate = CIAS_UART_BAUD, .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE, .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE, .source_clk = UART_SCLK_DEFAULT,
    };
    if (uart_driver_install(CIAS_UART_NUM, CIAS_UART_BUF_SIZE*2, 0, 0, NULL, 0) != ESP_OK ||
        uart_param_config(CIAS_UART_NUM, &cfg) != ESP_OK ||
        uart_set_pin(CIAS_UART_NUM, CIAS_UART_TX_PIN, CIAS_UART_RX_PIN, -1, -1) != ESP_OK) goto fail;

    _g.encode_data_queue = xQueueCreate(ENCODE_DATA_QUEUE_LEN, sizeof(encode_packet_t));
    _g.play_ring_buf = heap_caps_malloc(PLAY_RING_BUF_SIZE, MALLOC_CAP_SPIRAM);
    _g.tx_mutex = xSemaphoreCreateMutex();
    _g.audio_ready_sem = xSemaphoreCreateBinary();
    _g.play_send_buf = heap_caps_malloc(CIAS_MAX_DATA_LEN, MALLOC_CAP_SPIRAM);
    if (!_g.encode_data_queue || !_g.play_ring_buf || !_g.tx_mutex ||
        !_g.audio_ready_sem || !_g.play_send_buf) goto fail;

    _g.running = true;
    xTaskCreatePinnedToCore(cias_uart_rx_task, "cias_rx", 6144, NULL, 8, &_g.rx_task_handle, 1);

    joyinside_log_info("<CIAS> init OK (UART2, 1Mbps)");
    xSemaphoreTake(_g.audio_ready_sem, pdMS_TO_TICKS(3000));

    uint32_t dec = 0x00000001;  // mp3
    cias_message_send(BYLE_CODEC_SET_DEC_TYPE, DEF_FILL, 4, (uint8_t *)&dec);
    uint32_t enc = 0x00100000;  // opus
    cias_message_send(BYLE_CODEC_SET_ENC_TYPE, DEF_FILL, 4, (uint8_t *)&enc);
    // 查询US673版本号(响应在cias_command_handler中打印)
    cias_message_send(BYLE_CODEC_CIAS_GET_VERSION, DEF_FILL, 0, NULL);
    return;

fail:
    joyinside_log_err("<CIAS> init failed");
    _g.running = false;
    if (_g.play_send_buf) heap_caps_free(_g.play_send_buf);
    if (_g.audio_ready_sem) vSemaphoreDelete(_g.audio_ready_sem);
    if (_g.tx_mutex) vSemaphoreDelete(_g.tx_mutex);
    if (_g.play_ring_buf) heap_caps_free(_g.play_ring_buf);
    if (_g.encode_data_queue) vQueueDelete(_g.encode_data_queue);
    uart_driver_delete(CIAS_UART_NUM);
}

void cias_uart_codec_deinit(void)
{
    if (!_g.running) return;
    _g.running = false;
    vTaskDelay(pdMS_TO_TICKS(50));
    if (_g.rx_task_handle) vTaskDelete(_g.rx_task_handle);
    if (_g.encode_data_queue) vQueueDelete(_g.encode_data_queue);
    if (_g.tx_mutex) vSemaphoreDelete(_g.tx_mutex);
    if (_g.audio_ready_sem) vSemaphoreDelete(_g.audio_ready_sem);
    if (_g.play_send_buf) heap_caps_free(_g.play_send_buf);
    if (_g.play_ring_buf) heap_caps_free(_g.play_ring_buf);
    uart_driver_delete(CIAS_UART_NUM);
}

#define US673_POWER_PIN  GPIO_NUM_9

void cias_us673_power_on(void)
{
    gpio_config_t io_conf = {
        .pin_bit_mask = 1ULL << US673_POWER_PIN,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io_conf);
    gpio_set_level(US673_POWER_PIN, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(US673_POWER_PIN, 1);
}

void cias_us673_power_off(void)
{
    gpio_config_t io_conf = {
        .pin_bit_mask = 1ULL << US673_POWER_PIN,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io_conf);
    gpio_set_level(US673_POWER_PIN, 0);
    vTaskDelay(pdMS_TO_TICKS(5000));
    gpio_set_level(US673_POWER_PIN, 1);
}