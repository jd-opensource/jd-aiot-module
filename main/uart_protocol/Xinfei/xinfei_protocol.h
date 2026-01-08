#ifndef __XINFEI_PROTOCOL_H__
#define __XINFEI_PROTOCOL_H__

#include <stdint.h>
#include <stdbool.h>

#include "xiot_protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XINFEI_TARGET_TEMP_MIN_VAL          (0)
#define XINFEI_TARGET_TEMP_MAX_VAL          (15)
#define XINFEI_TARGET_TEMP_AUTO_MODE_VAL    (25)

typedef enum {
    XF_PROTOCOL_BYTE_0 = 0,
    XF_PROTOCOL_BYTE_1,
    XF_PROTOCOL_BYTE_2,
    XF_PROTOCOL_BYTE_3,
    XF_PROTOCOL_BYTE_4,
    XF_PROTOCOL_BYTE_5,
    XF_PROTOCOL_BYTE_6,
    XF_PROTOCOL_BYTE_7,
    XF_PROTOCOL_BYTE_8,
    XF_PROTOCOL_BYTE_9,
    XF_PROTOCOL_BYTE_10,
    XF_PROTOCOL_BYTE_11,
    XF_PROTOCOL_BYTE_12,
    XF_PROTOCOL_BYTE_13,
    XF_PROTOCOL_BYTE_MAX
} xinfei_byte;

// Byte 5
#define UART_CMD_TIMER_ON       (0x10)
#define UART_CMD_DISPLAY        (0x40)
#define UART_CMD_ECO_MODE       (0x80)
#define UART_CMD_POWER          (0x04)
#define UART_CMD_TIMER_OFF      (0x08)
// Byte 6
#define UART_CMD_HEALTH         (0x10)
#define UART_CMD_WIFI_RESET_1   (0x20)
#define UART_CMD_STRONG         (0x40)
#define UART_CMD_MODE           (0x0F)
// Byte 7
#define UART_CMD_TEMP_COMP      (0xF0)
#define UART_CMD_TEMP           (0x0F)
// Byte 8
#define UART_CMD_SWING_VERT     (0x38)
#define UART_CMD_HUMAN_SENSING  (0x80)
#define UART_CMD_FAN_LEVEL      (0x07)
// Byte 9
#define UART_CMD_TIMER_OFF_VAL  (0xFF)
// Byte 10
#define UART_CMD_TIMER_ON_VAL   (0xFF)
// Byte 11
#define UART_CMD_BYTE_11        (0x00)
// Byte 12
#define UART_CMD_INDOOR_UNIT_TYPE       (0x10)
#define UART_CMD_SELF_CLEAN     (0x40)
#define UART_CMD_AUX_HEAT       (0x80)
#define UART_CMD_SWING_HORI     (0x08)
#define UART_CMD_WIFI_RESET_2   (0x02)
#define UART_CMD_HEAT_PUMP_TYPE         (0x01)
// Byte 13
#define UART_CMD_CHECKSUM       (0xFF)

typedef enum {
    XF_IDU_WALL_MOUNTED_ONLY_COOL = 0,
    XF_IDU_WALL_MOUNTED_COOL_HEAT,
    XF_IDU_FLOOR_STANDING
} xinfei_idu_machine_type_t;

typedef enum {
    AC_CREATE_TIMESTAMP_ON = 0,
    AC_CREATE_TIMESTAMP_OFF,
    AC_CREATE_TIMESTAMP_MAX
} ac_create_timestamp_t;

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
    FAN_MIDDLE = 3,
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

typedef enum {
    AC_CMD_POWER,               // 开关
    AC_CMD_MODE,                // 模式
    AC_CMD_TARGET_TEMP,         // 目标温度
    AC_CMD_FAN_LEVEL,           // 风速
    AC_CMD_SWING_HORIZONTAL,    // 左右扫风
    AC_CMD_SWING_VERTICAL,      // 上下扫风
    AC_CMD_STRONG_MODE,         // 强力
    AC_CMD_SLEEP,               // 睡眠
    AC_CMD_ECO_MODE,            // ECO    
    AC_CMD_HEALTH_MODE,         // 灭菌健康
    AC_CMD_AUXILIARY_HEAT,      // 电辅热
    AC_CMD_DISPLAY,             // 数显
    AC_CMD_SELF_CLEAN,          // 自清洁
    AC_CMD_TIMER_ON,            // 定时开
    AC_CMD_TIMER_ON_VAL,        // 定时开时间
    AC_CMD_TIMER_OFF,           // 定时关
    AC_CMD_TIMER_OFF_VAL,       // 定时关时间
    AC_CMD_MAX
} ac_command_type_t;

typedef struct {
    int type;
    union {
        bool val_bool;
        double val_number;
    };
} ac_set_value_t;

/**
 * @brief 设置当前空调状态
 * 
 * @param protocol 
 * @return int 
 */
int xinfei_recv_uart_protocol(uint8_t *protocol, size_t protocol_size);

int xinfei_get_uart_protocol(uint8_t *protocol, size_t protocol_size);

int ac_set_command_status(ac_command_type_t command, ac_set_value_t val);

void ac_get_command_status(ac_command_type_t command, ac_set_value_t *val);

void ac_get_status(ac_command_type_t command, xiot_prop_result_t *result);

void ac_get_prop_value(ac_command_type_t command, xiot_prop_val_t *val);

bool xinfei_get_wifi_reset_flag(uint8_t *protocol, size_t protocol_size);

#ifdef __cplusplus
}
#endif

#endif
