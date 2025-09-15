#ifndef __AIR_CONTROLLER_H__
#define __AIR_CONTROLLER_H__

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PROTOCOL_HEADER     0x4154
#define PROTOCOL_VERSION    0x0002


typedef enum {
    AC_MODE_AUTO = 0,
    AC_MODE_COOL,
    AC_MODE_DRY,
    AC_MODE_FAN,
    AC_MODE_HEAT,
    AC_MODE_MAX
} ac_mode_t;

typedef enum {
    FAN_AUTO = 0,
    FAN_SLEEP_ON = 1,
    FAN_LOW = 2,
    FAN_MEDIUM = 3,
    FAN_HIGH = 5,
    FAN_MAX
} fan_speed_t;

typedef enum {
    TEMP_COMPENSATION_2 = 0,
    TEMP_COMPENSATION_1 = 1,
    TEMP_COMPENSATION_0 = 2,
    TEMP_COMPENSATION_MINUS_1 = 3,
    TEMP_COMPENSATION_MINUS_2 = 4,
    TEMP_COMPENSATION_MAX
} temp_compensation_t;

typedef struct {
    bool power;                 // 开关状态
    ac_mode_t mode;             // 运行模式
    uint8_t temperature;        // 设定温度 (16-31)
    fan_speed_t fan_speed;      // 风扇速度/睡眠模式
    bool swing_vertical;        // 上下扫风
    bool swing_horizontal;      // 左右扫风
    bool eco_mode;              // ECO模式
    bool display;               // 数显功能
    bool health_mode;           // 灭菌健康功能
    bool strong_mode;           // 强力功能
    bool human_sensing;         // 人感功能
    bool self_cleaning;         // 自清洁模式
    bool auxiliary_heat;        // 电辅热功能
    bool timer_on_enabled;      // 定时开功能
    bool timer_off_enabled;     // 定时关功能
    uint8_t timer_on_minutes;   // 定时开时间(分钟)
    uint8_t timer_off_minutes;  // 定时关时间(分钟)
    temp_compensation_t temp_compensation; // 温度补偿
} ac_status_t;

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

typedef enum {
    ERROR_NONE = 0,
    ERROR_INVALID_FRAME,
    ERROR_INVALID_ACTION,
    ERROR_INVALID_DATA,
    ERROR_CHECKSUM,
    ERROR_SYSTEM
} error_code_t;

/**
 * @brief 初始化空调状态
 * 
 */
void ac_protocol_init(void);

error_code_t ac_process_data(uint8_t *data, uint16_t length, uint8_t *response, uint16_t *response_len);

void ac_parse_ir_data(const uint8_t *ir_data, ac_status_t *status);

void ac_generate_ir_data(const ac_status_t *status, uint8_t *ir_data);

void ac_get_current_status(ac_status_t *status);

error_code_t ac_set_status(const ac_status_t *new_status);

/**
 * @brief 预留物模型状态控制接口
 * @start
 */

// 命令类型枚举
typedef enum {
    AC_CMD_POWER,
    AC_CMD_SWING_VERTICAL,
    AC_CMD_SWING_HORIZONTAL,
    AC_CMD_ECO_MODE,
    AC_CMD_DISPLAY,
    AC_CMD_HEALTH_MODE,
    AC_CMD_STRONG_MODE,
    AC_CMD_HUMAN_SENSING,
    AC_CMD_SELF_CLEANING,
    AC_CMD_AUXILIARY_HEAT,
    AC_CMD_MAX  // 用于数组大小定义
    // AC_CMD_MODE,
    // AC_CMD_TEMPERATURE,
    // AC_CMD_FAN_SPEED,
    // AC_CMD_TEMP_COMPENSATION
} ac_command_type_t;
 
void ac_set_command_status(ac_command_type_t command, bool value);

bool ac_get_command_status(ac_command_type_t command);

// 定时开
void ac_control_scheduled_open(bool enable, uint8_t time);
// 定时关
void ac_control_scheduled_close(bool enable, uint8_t time);

// 设置温度补偿
void ac_set_temp_compensation(int value);

// 设置模式
void ac_set_mode(int value);

// 设定温度
void ac_set_temperature(int value);

// 设置风扇速度
void ac_set_fan_speed(int value);

/**
 * @end
 */

typedef void (*uart_send_cb_t)(const uint8_t *data, uint16_t length);

void register_uart_send_callback(uart_send_cb_t callback);

#ifdef __cplusplus
}
#endif

#endif
