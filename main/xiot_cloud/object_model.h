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

#define AC_PIID_FIRMWARE_TYPE_MODEL_STRING "Firmware"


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

#endif

