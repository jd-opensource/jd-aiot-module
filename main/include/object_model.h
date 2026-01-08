#ifndef __OBJECT_MODEL_H__
#define __OBJECT_MODEL_H__

#define OEM_ID                  "XF01"

#define PID_XINFEI_IDU_WALL_MOUNTED_ONLY_COOL           4895308
#define PID_XINFEI_IDU_WALL_MOUNTED_HRAT_COOL           14776074
#define PID_XINFEI_IDU_FLOOR_STANDING_FLOOR_STANDINT    PID_XINFEI_IDU_WALL_MOUNTED_ONLY_COOL

#define DEV_TYPE_XINFEI_IDU_WALL_MOUNTED_COOL_HEAT      "urn:jd-spec:device:air-conditioner:00000005:jd:mhbkwy0521013515cw:1"
#define DEV_TYPE_XINFEI_IDU_WALL_MOUNTED_ONLY_COOL      "urn:jd-spec:device:air-conditioner:00000005:jd:frestec-dl:1"
#define DEV_TYPE_XINFEI_IDU_FLOOR_STANDING_COOL_HEAT    DEV_TYPE_XINFEI_IDU_WALL_MOUNTED_COOL_HEAT

#define AC_SRV_DEV_INFO         1
#define AC_PROP_FIRM            1
#define AC_PROP_OEM             2
#define AC_PROP_HW_VERSION      3

#define AC_SRV_WIFI_CONNECTIVITY    3
#define AC_PIID_IPV4_ADDR           1
#define AC_PIID_IPV4_SUBNET_MASK    2
#define AC_PIID_MAC_ADDR            3
#define AC_PIID_RSSI                4        

#define AC_SRV_CONTROL          1025
#define AC_PIID_POWER           1   // bool             //开关
#define AC_PIID_MODE            2   // uint8_t          //模式
#define AC_PIID_TARGET_TEMP     3   // uint8_t          //目标温度
#define AC_PIID_FAN_LEVEL       4   // uint8_t          //风速
#define AC_PIID_FAN_HORI        5   // bool             //水平摆风
#define AC_PIID_FAN_VERT        6   // bool             //垂直摆风
#define AC_PIID_STRONG          7   // bool             //强力
#define AC_PIID_SLEEP           8   // bool             //睡眠
#define AC_PIID_ECO             9   // bool             //节能
#define AC_PIID_CLEAN           10  // bool             //自清洁
#define AC_PIID_HEAT            11  // bool             //电辅热
#define AC_PIID_DIGITAL_DISPLAY 12  // bool             //数字显示

#define AC_PIID_DELAY_ON        12  // uint16_t         //定时开
#define AC_PIID_DELAY_ON_CREATE_TIME 13  // uint16_t    //定时开创建时间
#define AC_PIID_DELAY_OFF       14  // uint16_t         //定时关
#define AC_PIID_DELAY_OFF_CREATE_TIME 15  // uint16_t   //定时关创建时间

#define AC_PIID_EXCEPTION       64  // uint8_t          //异常

#define AC_SRV_OTA               5
#define AC_PIID_PROGRESS         2 // u8
#define AC_PIID_MD5              3 // string
#define AC_PIID_UPDATE_FIRM      5 // string
#define AC_PIID_URL              6 // string
#define AC_PIID_FIRM_INFO        7 // combine
#define AC_PIID_OTA_CODE         8 // u8
#define AC_PIID_OTA_DID          11 // string

#define AC_SRV_TIMER            6
#define AC_PIID_TIME            1
#define AC_PIID_SWITCH          2
#define AC_PIID_VAL             3
#define AC_PIID_COUNTDOWN       4

typedef enum {
    AC_PIID_TIMER_1 = 10,
    AC_PIID_TIMER_2,
    AC_PIID_TIMER_3,
    AC_PIID_TIMER_4,
    AC_PIID_TIMER_5,
    AC_PIID_TIMER_6,
    AC_PIID_TIMER_7,
    AC_PIID_TIMER_8,
    AC_PIID_TIMER_9,
    AC_PIID_TIMER_10,
    AC_PIID_TIMER_11,
    AC_PIID_TIMER_12,
    AC_PIID_TIMER_13,
    AC_PIID_TIMER_14,
    AC_PIID_TIMER_15,
    AC_PIID_TIMER_16,
    AC_PIID_TIMER_17,
    AC_PIID_TIMER_18,
    AC_PIID_TIMER_19,
    AC_PIID_TIMER_20,
    AC_PIID_TIMER_21,
    AC_PIID_TIMER_22,
    AC_PIID_TIMER_23,
    AC_PIID_TIMER_24,
    AC_PIID_TIMER_MAX
} ac_piid_timer_t;
#define AC_PIID_COUNTDOWN_TIMER 100

#define AC_AIID_OTA_ACTION          1

#define AC_EIID_OTA_SUCCESS      1
#define AC_EIID_OTA_FAIL         2
#define AC_EIID_OTA_PROGRESS     3


#define TIMER_COMBINATION_TIME      0
#define TIMER_COMBINATION_SWITCH    1
#define TIMER_COMBINATION_VAL       2
#define TIMER_COMBINATION_COUNTDOWN 3

#define TIMER_COMBINATION_NUM       3
#define COUNTDOWN_COMBINATION_NUM   4


typedef enum {
    AC_VAL_FAN_SPEED_AUTO = 0,
    AC_VAL_FAN_SPEED_LOW,
    AC_VAL_FAN_SPEED_MID,
    AC_VAL_FAN_SPEED_HIGH,
} fan_speed_val_t;


#endif