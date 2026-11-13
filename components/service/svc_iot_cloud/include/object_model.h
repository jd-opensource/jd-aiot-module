/* 京东 xiot 物模型标识映射。 */

#ifndef __OBJECT_MODEL_H__
#define __OBJECT_MODEL_H__

/* 云端消息包标识的最大字节数，与 xcp_client 的 char id[21] 契约一致。 */
#define IOT_PACKET_ID_MAX                        (21)

/* MD5 摘要固定 16 字节，转成小写十六进制是 32 个字符，缓冲再加结尾空字符。 */
#define IOT_MD5_DIGEST_BYTES                     (16)
#define IOT_MD5_HEX_MAX_LEN                      (IOT_MD5_DIGEST_BYTES * 2 + 1)

#define AC_SRV_DEV_INFO                          (1)
#define AC_PROP_FIRM                             (1)
#define AC_PROP_OEM                              (2)
#define AC_PROP_HW_VERSION                       (3)

#define AC_SRV_WIFI_CONNECTIVITY                 (3)
#define AC_PIID_IPV4_ADDR                        (1)
#define AC_PIID_IPV4_SUBNET_MASK                 (2)
#define AC_PIID_MAC_ADDR                         (3)
#define AC_PIID_RSSI                             (4)

#define AC_SRV_OTA                               (5)
#define AC_PIID_PROTOCOL                         (1)     // 字符串
#define AC_PIID_PROGRESS                         (2)     // u8
#define AC_PIID_MD5                              (3)     // 字符串
#define AC_PIID_SHA256                           (4)     // 字符串
#define AC_PIID_UPDATE_FIRM                      (5)     // 字符串
#define AC_PIID_URL                              (6)     // 字符串
#define AC_PIID_FIRM_INFO                        (7)     // 组合值
#define AC_PIID_OTA_CODE                         (8)     // u8
#define AC_PIID_FIRMWARE_TYPE                    (9)     // 字符串
#define AC_PIID_FILE_SIZE                        (10)    // u32
#define AC_PIID_OTA_DID                          (11)    // 字符串

#define XIOT_SRV_TIMER                           (6)
#define XIOT_PIID_TIME                           (1)
#define XIOT_PIID_SWITCH                         (2)
#define XIOT_PIID_VAL                            (3)
#define XIOT_PIID_COUNTDOWN                      (4)

/* 普通定时器属性标识。 */
typedef enum
{
    XIOT_PIID_TIMER_1 = 10,
    XIOT_PIID_TIMER_2,
    XIOT_PIID_TIMER_3,
    XIOT_PIID_TIMER_4,
    XIOT_PIID_TIMER_5,
    XIOT_PIID_TIMER_6,
    XIOT_PIID_TIMER_7,
    XIOT_PIID_TIMER_8,
    XIOT_PIID_TIMER_9,
    XIOT_PIID_TIMER_10,
    XIOT_PIID_TIMER_11,
    XIOT_PIID_TIMER_12,
    XIOT_PIID_TIMER_13,
    XIOT_PIID_TIMER_14,
    XIOT_PIID_TIMER_15,
    XIOT_PIID_TIMER_16,
    XIOT_PIID_TIMER_17,
    XIOT_PIID_TIMER_18,
    XIOT_PIID_TIMER_19,
    XIOT_PIID_TIMER_20,
    XIOT_PIID_TIMER_21,
    XIOT_PIID_TIMER_22,
    XIOT_PIID_TIMER_23,
    XIOT_PIID_TIMER_24,
    XIOT_PIID_TIMER_MAX
} XIOT_PIID_TIMER_t;

#define XIOT_PIID_COUNTDOWN_TIMER                (100)
#define TIMER_COMBINATION_TIME                   (0)
#define TIMER_COMBINATION_SWITCH                 (1)
#define TIMER_COMBINATION_VAL                    (2)
#define TIMER_COMBINATION_COUNTDOWN              (3)

#define TIMER_COMBINATION_NUM                    (3)
#define COUNTDOWN_COMBINATION_NUM                (4)

#define AC_PIID_FIRMWARE_TYPE_MODEL_STRING       "Firmware"
#define XIOT_PIID_MCU_FIRMWARE_TYPE_MODEL_STRING "MCU-Firmware"

#define AC_AIID_OTA_ACTION                       (1)
#define AC_AIID_OTA_GET_FIRM                     (2)
#define AC_EIID_OTA_SUCCESS                      (1)
#define AC_EIID_OTA_FAIL                         (2)
#define AC_EIID_OTA_PROGRESS                     (3)

#define AC_SRV_SPEAKER                           (129)
#define AC_PIID_VOLUNE                           (1)
#define AC_PIID_AUDIO_ENABLE                     (2)
#define AC_PIID_SPEAKER_MUTE                     (3)

#define AC_SRV_JOYINSIDE                         (144)
#define AC_PIID_JOY_FORMAT                       (1)
#define AC_PIID_JOY_CONTENT                      (2)
#define AC_PIID_FULL_DUPLEX                      (10)
#define AC_PIID_CONTINUOUS_DIALOGUE              (11)
#define AC_PIID_VOICE_WAKEUP                     (12)
#define AC_PIID_NEARBY_WAKEUP                    (13)
#define AC_PIID_VENDOR_ID                        (20)
#define AC_PIID_BOT_ID                           (21)
#define AC_PIID_APP_ID                           (22)
#define AC_AIID_JOY_PLAY                         (1)

#define AC_SRV_ALARM                             (147)
#define AC_PIID_ALARM_CRON                       (1)
#define AC_PIID_ALARM_TEXT                       (2)
#define AC_PIID_ALARM_ENABLE                     (3)
#define AC_PIID_ALARM_PLAY_MODE                  (4)
#define AC_PIID_ALARM_TIME_MODE                  (5)
#define AC_PIID_ALARM_USED                       (6)
#define AC_PIID_ALARM_1                          (10)
#define AC_PIID_ALARM_24                         (33)
#define ALARM_COMBINATION_NUM                    (6)

#define AC_SRV_MIC                               (148)
#define AC_PIID_MIC_MUTE                         (1)

#endif
