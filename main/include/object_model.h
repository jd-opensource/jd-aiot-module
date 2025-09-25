#ifndef __OBJECT_MODEL_H__
#define __OBJECT_MODEL_H__


#define AC_SRV_DEV_INFO         1
#define AC_PROP_FIRM            1
#define AC_PROP_OEM             2
#define AC_PROP_HW_VERSION      3


#define AC_SRV_CONTROL          2
#define AC_PIID_POWER          1   // bool             //开关
#define AC_PIID_MODE            2   // uint8_t          //模式
#define AC_PIID_TARGET_TEMP     3   // uint8_t          //目标温度
#define AC_PIID_FAN_LEVEL       4   // uint8_t          //风速
#define AC_PIID_FAN_HORI        5   // bool             //水平摆风
#define AC_PIID_FAN_VERT        6   // bool             //垂直摆风
#define AC_PIID_STRONG          7   // bool             //强力
#define AC_PIID_SLEEP           8   // bool             //睡眠
#define AC_PIID_ECO             9   // bool             //节能
#define AC_PIID_SAN             10  // bool             //灭菌健康
#define AC_PIID_HEAT            11  // bool             //电辅热
#define AC_PIID_DELAY_ON        12  // uint16_t         //定时开
#define AC_PIID_DELAY_ON_CREATE_TIME 13  // uint16_t    //定时开创建时间
#define AC_PIID_DELAY_OFF       14  // uint16_t         //定时关
#define AC_PIID_DELAY_OFF_CREATE_TIME 15  // uint16_t   //定时关创建时间
#define AC_PIID_EXCEPTION       64  // uint8_t          //异常

#define AC_SRV_OTA               5
#define AC_PIID_PROGRESS         2 // u8
#define AC_PIID_UPDATE_FIRM      5 // string
#define AC_PIID_URL              6 // string
#define AC_PIID_FIRM_INFO        7 // combine
#define AC_PIID_OTA_CODE         8 // u8
#define AC_PIID_OTA_DID          11 // string

#define AC_AIID_OTA_ACTION          1

#define AC_EIID_OTA_SUCCESS      1
#define AC_EIID_OTA_FAIL         2
#define AC_EIID_OTA_PROGRESS     3

#endif