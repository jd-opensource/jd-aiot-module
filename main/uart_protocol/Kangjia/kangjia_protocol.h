#ifndef __KANGJIA_PROTOCOL_H__
#define __KANGJIA_PROTOCOL_H__

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif


// typedef enum {
//     KJ_PROTOCOL_BYTE_0 = 0,
//     KJ_PROTOCOL_BYTE_1,
//     KJ_PROTOCOL_BYTE_2,
//     KJ_PROTOCOL_BYTE_3,
//     KJ_PROTOCOL_BYTE_4,
//     KJ_PROTOCOL_BYTE_5,
//     KJ_PROTOCOL_BYTE_6,
//     KJ_PROTOCOL_BYTE_7,
//     KJ_PROTOCOL_BYTE_8,
//     KJ_PROTOCOL_BYTE_9,
//     KJ_PROTOCOL_BYTE_10,
//     KJ_PROTOCOL_BYTE_11,
//     KJ_PROTOCOL_BYTE_12,
//     KJ_PROTOCOL_BYTE_13,
//     KJ_PROTOCOL_BYTE_14,
//     KJ_PROTOCOL_BYTE_15,
//     KJ_PROTOCOL_BYTE_16,
//     KJ_PROTOCOL_BYTE_17,
//     KJ_PROTOCOL_BYTE_18,
//     KJ_PROTOCOL_BYTE_19,
//     KJ_PROTOCOL_BYTE_20,
//     KJ_PROTOCOL_BYTE_21,
//     KJ_PROTOCOL_BYTE_22,
//     KJ_PROTOCOL_BYTE_23,
//     KJ_PROTOCOL_BYTE_24,
//     KJ_PROTOCOL_BYTE_25,
//     KJ_PROTOCOL_BYTE_26,
//     KJ_PROTOCOL_BYTE_27,
//     KJ_PROTOCOL_BYTE_MAX
// } kangjia_byte;

// // Byte 5
// #define UART_CMD_TIMER_ON           (0x10)
// #define UART_CMD_BUZZER             (0x20)
// #define UART_CMD_DISPLAY            (0x40)
// #define UART_CMD_ECO_MODE           (0x80)
// #define UART_CMD_PS_ID              (0x03)
// #define UART_CMD_POWER              (0x04)
// #define UART_CMD_TIMER_OFF          (0x08)

// // Byte 6
// #define UART_CMD_HEALTH             (0x10)
// #define UART_CMD_MILDEW_PROOF       (0x20)
// #define UART_CMD_STRONG             (0x40)
// #define UART_CMD_FOLLOW_ME          (0x80)
// #define UART_CMD_MODE               (0x0F)

// // Byte 7
// #define UART_CMD_TEMP_COMP          (0x0F)
// #define UART_CMD_TEMP               (0xF0)

// // Byte 8
// #define UART_CMD_FAN_LEVEL          (0x07)
// #define UART_CMD_BLADE_POSTITION    (0x38)
// #define UART_CMD_MEMORY             (0x40)
// #define UART_CMD_HUMAN_SENSING      (0x80)

// // Byte 9
// #define UART_CMD_TIMER_OFF_VAL      (0xFF)

// // Byte 10
// #define UART_CMD_TIMER_ON_VAL       (0xFF)

// // Byte 11
// #define UART_CMD_FOLLOW_ME_VAL      (0xFF)

// // Byte 12
// #define UART_CMD_3D_AIRFLOW         (0x01)
// #define UART_CMD_MODE_SWING         (0x02)
// #define UART_CMD_TEMP_F_ADD1_SIGN   (0x03)
// #define UART_CMD_SWING_HORI         (0x04)
// #define UART_CMD_ASSIST_REMOTE      (0x05)
// #define UART_CMD_TEMP_ADD_SIGN      (0x06)
// #define UART_CMD_AUTO_CLEAN         (0x07)
// #define UART_CMD_AUX_HEAT           (0x08)

// // Byte 13
// #define UART_CMD_CHECKSUM_1         (0xFF)

// // Byte 19
// #define UART_CMD_CONTROL_PPB        (0x03)      //活性氧浓度
// #define UART_CMD_REMOVE_PM25        (0x0C)      //PM2.5去除
// #define UART_CMD_CONTROL_UVC        (0x10)      //紫外线灯控制
// #define UART_CMD_SILENCE            (0x20)      //静音
// #define UART_CMD_SHS_MODE           (0x40)      //自感模式
// #define UART_CMD_AUDIO_POWER        (0x80)      //音频功率

// // Byte 20
// #define UART_CMD_8C_HEAT            (0x01)      //8°C暖风
// #define UART_CMD_NO_DRAFT_FREE      (0x02)      //无风感
// #define UART_CMD_CONTROL_FRESH_AIR  (0x1C)      //新风
// #define UART_CMD_ANTI_DIRECT_BLOW   (0x20)      //防直吹

// // Byte 23
// #define UART_CMD_WIFI_RESET_1       (0x02)      
// #define UART_CMD_WIFI_RESET_2       (0x40)

// // Byte 27
// #define UART_CMD_CHECKSUM_2         (0xFF)

#ifdef __cplusplus
}
#endif

#endif