#include <string.h>
#include <stdlib.h>
#include <sys/time.h>
#include "esp_system.h"

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "wifi_manager.h"
#include "global.h"

#include "hal_log.h"
#include "cloud.h"
#include "ac_protocol.h"


#include "uart_factory.h"

#define PROTOCOL_PAYLOAD_LEN_MAX        64
#define DELAY_SEND_TIMEOUT_MS           200  // 200ms延迟
#define PROTOCOL_OEM_ID_SIZE            4

static uart_send_cb_t uart_send_callback = NULL;

// 延迟发送机制相关变量
static esp_timer_handle_t delayed_send_timer = NULL;
static SemaphoreHandle_t send_mutex = NULL;
static bool timer_initialized = false;

static const uint8_t XFID[4] = {0x58, 0x46, 0x00, 0x01};
// static const uint8_t KJID[4] = {0x4B, 0x4A, 0x00, 0x01};

static void ac_control_send_internal(void);
static void delayed_send_timer_callback(void* arg);
static esp_err_t init_delayed_send_timer(void);

uint8_t calculate_checksum(const uint8_t *data, uint16_t length)
{
    uint8_t sum = 0;
    for (int i = 0; i < length; i++) {
        sum += data[i];
    }
    return sum & 0xFF;
}

static error_code_t validata_frame(const protocol_frame_t *frame)
{
    if (frame->header != PROTOCOL_HEADER) {
        hal_log_err("Invalid frame header: 0x%04X", frame->header);
        return ERROR_INVALID_FRAME;
    }
    if (frame->version != PROTOCOL_VERSION) {
        hal_log_err("Unsupported protocol version: 0x%04X", frame->version);
        return ERROR_INVALID_FRAME;
    }
    return ERROR_NONE;
}

error_code_t ac_process_data(uint8_t *data, uint16_t length)
{
    hal_log_hex_warn(data, length);

    protocol_frame_t frame = {0};
    if (data == NULL) {
        return ERROR_INVALID_DATA;
    }

    if (length < 9) {
        hal_log_err("Frame too short %d bytes", length);
        return ERROR_INVALID_FRAME;
    }

    frame.header = (data[0] << 8) | data[1];
    frame.version = (data[2] << 8) | data[3];
    frame.action_id = (data[4] << 8) | data[5];
    frame.length = (data[6] << 8) | data[7];

    uint16_t expected_frame_len = 9 + frame.length;
    if (length != expected_frame_len) {
        hal_log_err("Frame length mismatch: expected %d bytes, got %d bytes", expected_frame_len, length);
        return ERROR_INVALID_FRAME;
    }

    uint8_t payload[PROTOCOL_PAYLOAD_LEN_MAX];
    if (frame.length > PROTOCOL_PAYLOAD_LEN_MAX) {
        hal_log_err("Payload length too long: %d bytes", frame.length);
        return ERROR_INVALID_FRAME;
    }
    if ((frame.length > 0) && (frame.length <= PROTOCOL_PAYLOAD_LEN_MAX)) {
        memcpy(payload, &data[8], frame.length);
        frame.payload = payload;
    }
    frame.checksum = data[8 + frame.length];
    
    uint8_t checksum = calculate_checksum(data, length - 1);
    if (checksum != frame.checksum) {
        hal_log_err("Checksum error: expect 0x%02X, got 0x%02X", checksum, frame.checksum);
        return ERROR_CHECKSUM;
    }

    // 产测协议
    if (frame.version == FACTORY_PROTOCOL_VERSION) {
        uart_factory_process(frame.action_id, frame.payload, frame.length);
        return ERROR_NONE;
    }


    error_code_t error = validata_frame(&frame);
    if (error != ERROR_NONE) {
        hal_log_err("Invalid frame: %d", error);
        return error;
    }

    switch (frame.action_id) {
    case ACTION_SEND_STATUS:
        hal_log_info("action id: ACTION_SEND_STATUS");
        ac_send_status_response();
        if (memcmp(frame.payload, XFID, sizeof(XFID)) == 0) {
            uint8_t ir_data[XF_PROTOCOL_BYTE_MAX] = {0};
            memcpy(ir_data, frame.payload + PROTOCOL_OEM_ID_SIZE, frame.length - PROTOCOL_OEM_ID_SIZE);

            if (xinfei_get_wifi_reset_flag(ir_data, XF_PROTOCOL_BYTE_MAX)) {
                hal_log_info("wifi_manager_clear_config");
                vTaskDelay(200 / portTICK_PERIOD_MS);
                ac_control_buzzer(BUZZER_SOUND_TWICE);
                system_factory();
                return ERROR_NONE;
            }
            if (xinfei_recv_uart_protocol(ir_data, XF_PROTOCOL_BYTE_MAX) != 0) {
                return ERROR_INVALID_DATA;
            }
        }
        // if (memcmp(frame.payload, KJID), sizeof(KJID) == 0) {
        //     uint8_t ir_data[KJ_PROTOCOL_BYTE_MAX] = {0};
        //     memcpy(ir_data, frame.payload, frame.length - 4);
        //     // kangjia_recv_uart_protocol(ir_data, sizeof(ir_data));
        // }
        

        break;
    case ACTION_GET_STATUS_RESPONSE:
        hal_log_info("action id: ACTION_GET_STATUS_RESPONSE");
        if (memcmp(frame.payload, XFID, sizeof(XFID)) == 0) {
            uint8_t ir_data[XF_PROTOCOL_BYTE_MAX] = {0};
            memcpy(ir_data, frame.payload + PROTOCOL_OEM_ID_SIZE, frame.length - PROTOCOL_OEM_ID_SIZE);
            if (xinfei_recv_uart_protocol(ir_data, XF_PROTOCOL_BYTE_MAX) != 0) {
                return ERROR_INVALID_DATA;
            }
        }
        // if (memcmp(frame.payload, KJID, sizeof(XFID)) == 0) {
        //     uint8_t ir_data[KJ_PROTOCOL_BYTE_MAX] = {0};
        //     memcpy(ir_data, frame.payload, frame.length - 4);
        //     // if (kangjia_recv_uart_protocol(ir_data, sizeof(ir_data)) != 0) {
        //     //    return ERROR_INVALID_DATA
        //     // }
        // }
        break;
    case ACTION_SET_STATUS_RESPONSE:
        hal_log_info("action id: ACTION_SET_STATUS_RESPONSE");
        ac_query_status();
        break;
    case ACTION_CONTROL_BUZZER_RESPONSE:
        hal_log_info("action id: ACTION_CONTROL_BUZZER_RESPONSE");
        break;
    case ACTION_GET_LED:
        // hal_log_info("action id: ACTION_GET_LED");
        ac_get_led_response();
        break;

    default:
        hal_log_err("Unknown action ID: 0x%04X", frame.action_id);
        break;
    }

    return ERROR_NONE;
}

void ac_send_protocol_data(uint16_t version, uint16_t action_id, uint8_t *payload, size_t payload_len)
{   
    // 创建协议帧
    protocol_frame_t frame = {
        .header = PROTOCOL_HEADER,
        .version = version,
        .action_id = action_id,
        .length = payload_len,
        .payload = payload,
        .checksum = 0
    };
    
    // 计算总帧长度: header(2) + version(2) + action_id(2) + length(2) + payload + checksum(1)
    uint16_t total_frame_len = 8 + frame.length + 1;
    uint8_t *frame_data = malloc(total_frame_len);
    if (frame_data == NULL) {
        hal_log_err("Failed to allocate memory for frame data");
        return;
    }
    memset(frame_data, 0, total_frame_len);
    
    // 构建完整的协议帧数据
    frame_data[0] = (frame.header >> 8) & 0xFF;
    frame_data[1] = frame.header & 0xFF;
    frame_data[2] = (frame.version >> 8) & 0xFF;
    frame_data[3] = frame.version & 0xFF;
    frame_data[4] = (frame.action_id >> 8) & 0xFF;
    frame_data[5] = frame.action_id & 0xFF;
    frame_data[6] = (frame.length >> 8) & 0xFF;
    frame_data[7] = frame.length & 0xFF;
    
    // 复制载荷数据
    if ((frame.payload != NULL) && (frame.length > 0)) {
        memcpy(frame_data + 8, frame.payload, frame.length);
    }
    
    // 计算校验和(不包括校验和字节本身)
    uint8_t checksum = calculate_checksum(frame_data, total_frame_len - 1);
    frame_data[total_frame_len - 1] = checksum;
    
    hal_log_hex_info(frame_data, total_frame_len);
    
    // 通过UART发送数据
    if (uart_send_callback != NULL) {
        uart_send_callback(frame_data, total_frame_len);
    } else {
        hal_log_warn("UART send callback not registered");
    }
    
    free(frame_data);
}

// 0x8001
void ac_send_status_response(void)
{
    ac_send_protocol_data(PROTOCOL_VERSION, ACTION_SEND_STATUS_RESPONSE, NULL, 0);
}

// 0x0002
void ac_query_status(void)
{
    ac_send_protocol_data(PROTOCOL_VERSION, ACTION_GET_STATUS, NULL, 0);
}

// 0x0003
void ac_send_protocol(void)
{
    // 初始化延迟发送机制（如果尚未初始化）
    if (init_delayed_send_timer() != ESP_OK) {
        hal_log_err("Failed to initialize delayed send timer, falling back to immediate send");
        // 如果初始化失败，立即发送
        ac_control_send_internal();
        return;
    }
    
    if (xSemaphoreTake(send_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        // 停止当前运行的定时器（如果有）
        if (esp_timer_is_active(delayed_send_timer)) {
            esp_timer_stop(delayed_send_timer);
            hal_log_info("Stopped previous delayed send timer");
        }
        
        // 启动新的延迟发送定时器
        esp_err_t ret = esp_timer_start_once(delayed_send_timer, DELAY_SEND_TIMEOUT_MS * 1000);
        if (ret == ESP_OK) {
            // hal_log_info("Started delayed send timer (%d ms)", DELAY_SEND_TIMEOUT_MS);
        } else {
            hal_log_err("Failed to start delayed send timer: %s", esp_err_to_name(ret));
            ac_control_send_internal();
        }
        xSemaphoreGive(send_mutex);
    } else {
        hal_log_warn("Failed to acquire send mutex, skipping send request");
    }
}

// 0x0004
void ac_control_buzzer(uint16_t buzzer_status)
{
    uint8_t data[2] = {0};
    data[0] = (buzzer_status >> 8) & 0xFF;
    data[1] = buzzer_status & 0xFF;
    ac_send_protocol_data(PROTOCOL_VERSION, ACTION_CONTROL_BUZZER, data, sizeof(data));
}

// 0x8005
void ac_get_led_response(void)
{
    uint16_t led_status = 0;
    led_status = wifi_get_connect_status();
    uint8_t data[2];
    data[0] = (led_status >> 8) & 0xFF;
    data[1] = led_status & 0xFF;
    ac_send_protocol_data(PROTOCOL_VERSION, ACTION_GET_LED_RESPONSE, data, sizeof(data));
}

void register_uart_send_callback(uart_send_cb_t callback)
{
    uart_send_callback = callback;
}



static void ac_control_send_internal(void)
{
    uint8_t ir_data[18] = {0};
    memcpy(ir_data, XFID, sizeof(XFID));

    int ret = xinfei_get_uart_protocol(&ir_data[4], XF_PROTOCOL_BYTE_MAX);
    if (ret != 0) {
        hal_log_err("Failed to get UART protocol: %d", ret);
        return;
    }
    ac_send_protocol_data(PROTOCOL_VERSION, ACTION_SET_STATUS, ir_data, sizeof(ir_data));
}

static void delayed_send_timer_callback(void* arg)
{
    
    if (xSemaphoreTake(send_mutex, 0) == pdTRUE) {
        ac_control_send_internal();
        xSemaphoreGive(send_mutex);
    } else {
        hal_log_warn("Failed to acquire mutex in timer callback");
    }
}


static esp_err_t init_delayed_send_timer(void)
{
    if (timer_initialized) {
        return ESP_OK;
    }
    
    send_mutex = xSemaphoreCreateMutex();
    if (send_mutex == NULL) {
        hal_log_err("Failed to create send mutex");
        return ESP_ERR_NO_MEM;
    }
    
    esp_timer_create_args_t timer_args = {
        .callback = delayed_send_timer_callback,
        .arg = NULL,
        .name = "ac_delayed_send"
    };
    
    esp_err_t ret = esp_timer_create(&timer_args, &delayed_send_timer);
    if (ret != ESP_OK) {
        hal_log_err("Failed to create delayed send timer: %s", esp_err_to_name(ret));
        vSemaphoreDelete(send_mutex);
        send_mutex = NULL;
        return ret;
    }
    
    timer_initialized = true;
    hal_log_info("Delayed send mechanism initialized successfully");
    return ESP_OK;
}