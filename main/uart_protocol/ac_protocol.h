#ifndef __AC_PROTOCOL_H__
#define __AC_PROTOCOL_H__


#include <stdint.h>

#include "xinfei_protocol.h"
#include "kangjia_protocol.h"

#define PROTOCOL_HEADER             0x4154
#define PROTOCOL_VERSION            0x0002
#define FACTORY_PROTOCOL_VERSION    0x0001

#if 0
#define UART_PARSE_BOOL_CMD(uint8_t byte, uint8_t cmd, bool status) \
do { \
    status = (byte & cmd) ? true : false; \
} while(0)

#define UART_PARSE_UINT8_CMD(uint8_t byte, uint8_t cmd, uint8_t status) \
do { \
    status = (uint8_t)(byte & cmd); \
} while(0)
#endif

typedef enum {
    ERROR_NONE = 0,
    ERROR_INVALID_FRAME,
    ERROR_INVALID_ACTION,
    ERROR_INVALID_DATA,
    ERROR_CHECKSUM,
    ERROR_SYSTEM
} error_code_t;

typedef enum {
    BUZZER_CLOSE = 0x0000,
    BUZZER_SOUND_ONCE = 0x0001,
    BUZZER_SOUND_TWICE = 0x0002,
    BUZZER_SOUND_TWRICE = 0x0003,
} buzzer_sound_t;


typedef enum {
    ACTION_SEND_STATUS = 0x0001,            // 向WiFi发送接收到的红外指令 [MCU->ESP32]
    ACTION_SEND_STATUS_RESPONSE = 0x8001,   // 向WiFi发送接收到的红外指令的响应
    ACTION_GET_STATUS = 0x0002,             // 查询空调状态 [ESP32->MCU]
    ACTION_GET_STATUS_RESPONSE = 0x8002,    // 查询空调状态的响应
    ACTION_SET_STATUS = 0x0003,             // 设置空调状态 [ESP32->MCU]
    ACTION_SET_STATUS_RESPONSE = 0x8003,    // 设置空调状态的响应
    ACTION_CONTROL_BUZZER = 0x0004,         // 控制蜂鸣器 [ESP32->MCU]
    ACTION_CONTROL_BUZZER_RESPONSE = 0x8004,// 控制蜂鸣器的响应
    ACTION_GET_LED = 0x0005,                // 查询LED状态 [MCU->ESP32]
    ACTION_GET_LED_RESPONSE = 0x8005,       // 查询LED状态的响应
} action_id_t;

typedef struct {
    uint16_t header;        // 标识
    uint16_t version;       // 版本号
    uint16_t action_id;     // 方法
    uint16_t length;        // 数据长度
    uint8_t *payload;       // 数据
    uint8_t checksum;       // 校验和
} protocol_frame_t;

void ac_send_protocol_data(uint16_t version, uint16_t action_id, uint8_t *payload, size_t payload_len);

error_code_t ac_process_data(uint8_t *data, uint16_t length);

// 0x8001
void ac_send_status_response(void);

// 0x0002
void ac_query_status(void);

// 0x0003
void ac_send_protocol(void);

// 0x0004
void ac_control_buzzer(uint16_t buzzer_status);

// 0x8005
void ac_get_led_response(void);


uint8_t calculate_checksum(const uint8_t *data, uint16_t length);


typedef void (*uart_send_cb_t)(const uint8_t *data, uint16_t length);
void register_uart_send_callback(uart_send_cb_t callback);
#endif