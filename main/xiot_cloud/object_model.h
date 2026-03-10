#ifndef __OBJECT_MODEL_H__
#define __OBJECT_MODEL_H__

#define AC_SRV_DEV_INFO             (1)
#define AC_PROP_FIRM                (1)
#define AC_PROP_OEM                 (2)
#define AC_PROP_HW_VERSION          (3)


#define AC_SRV_WIFI_CONNECTIVITY    (3)
#define AC_PIID_IPV4_ADDR           (1)
#define AC_PIID_IPV4_SUBNET_MASK    (2)
#define AC_PIID_MAC_ADDR            (3)
#define AC_PIID_RSSI                (4)

#define AC_SRV_OTA                  (5)
#define AC_PIID_PROTOCOL            (1)     // string
#define AC_PIID_PROGRESS            (2)     // u8
#define AC_PIID_MD5                 (3)     // string
#define AC_PIID_SHA256              (4)     // string
#define AC_PIID_UPDATE_FIRM         (5)     // string
#define AC_PIID_URL                 (6)     // string
#define AC_PIID_FIRM_INFO           (7)     // combine
#define AC_PIID_OTA_CODE            (8)     // u8
#define AC_PIID_FIRMWARE_TYPE       (9)     // string
#define AC_PIID_FILE_SIZE           (10)    // u32
#define AC_PIID_OTA_DID             (11)    // string

#define XIOT_SRV_TIMER                  (6)
#define XIOT_PIID_TIME                  (1)
#define XIOT_PIID_SWITCH                (2)
#define XIOT_PIID_VAL                   (3)
#define XIOT_PIID_COUNTDOWN             (4)

typedef enum {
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
#define XIOT_PIID_COUNTDOWN_TIMER       (100)
#define TIMER_COMBINATION_TIME          (0)
#define TIMER_COMBINATION_SWITCH        (1)
#define TIMER_COMBINATION_VAL           (2)
#define TIMER_COMBINATION_COUNTDOWN     (3)

#define TIMER_COMBINATION_NUM           (3)
#define COUNTDOWN_COMBINATION_NUM       (4)

#define AC_PIID_FIRMWARE_TYPE_MODEL_STRING "Firmware"
#define XIOT_PIID_MCU_FIRMWARE_TYPE_MODEL_STRING    "MCU-Firmware"


#define AC_AIID_OTA_ACTION          (1)
#define AC_AIID_OTA_GET_FIRM        (2)
#define AC_EIID_OTA_SUCCESS         (1)
#define AC_EIID_OTA_FAIL            (2)
#define AC_EIID_OTA_PROGRESS        (3)


#define AC_SRV_SPEAKER              (129)
#define AC_PIID_VOLUNE              (1)
#define AC_PIID_MUTE                (2)

#define AC_SRV_DIALOGUE             (130)
#define AC_PIID_DIALOGUE_MODE       (1)
#define AC_PIID_DIALOGUE_STATE      (2)
#define AC_AIID_WAKE_UP             (1)

#define XIOT_SRV_MCU_INFORMATION        (130)
#define XIOT_PIID_MCU_FIRMWARE_VERSION  (1)
#define XIOT_PIID_MCU_HARDWARE_VERSION  (2)
#define XIOT_PIID_OEM                   (3)
#define XIOT_PIID_MCU_FIRMWARE_NAME     (4)

#endif

