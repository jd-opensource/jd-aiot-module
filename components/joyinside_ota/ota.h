#ifndef __OTA_H__
#define __OTA_H__

enum {
    OTA_STATE_INIT = 0,
    OTA_STATE_IN_PROGRESS,
    OTA_STATE_SUCCESS,
    OTA_STATE_FAIL,
};

enum {
    OTA_STATE_RESULT_SUCCESS = 0,
    OTA_STATE_RESULT_DOWNLOAD_FAILED,
    OTA_STATE_RESULT_VERFICATION_FAILED,
    OTA_STATE_RESULT_UPDATE_FAILED,
    OTA_STATE_RESULT_WRONG_DID,
    OTA_STATE_RESULT_WRITE_FLASH_FAILED,
    OTA_STATE_RESULT_VERSOIN_VERFICATION_FAILED,
    OTA_STATE_RESULT_DUPLICATE_KEY = 16,
    OTA_STATE_RESULT_RECORD_TIMEOUT,
    OTA_STATE_RESULT_INVAILD_PARAMS = 241,
};

typedef void (*ota_cb_t)(void *usr_data, int ota_state, int result, int percent);
void ota_start(const char *url, ota_cb_t cb, char *md5, void *usr_data);

// ---- US673 OTA 拼合固件header ----
#define OTA_COMBINED_MAGIC      0x55673341
#define OTA_COMBINED_HEADER_SIZE 4096

#pragma pack(1)
typedef struct {
    uint32_t magic;         // 0x55673341
    uint32_t header_size;   // 4096
    uint32_t esp32_size;    // ESP32 _ota.bin字节数
    uint32_t mcu_size;      // US673固件字节数
    uint32_t esp32_offset;  // ESP32固件在拼合文件中的偏移 (=4096)
    uint32_t mcu_offset;    // US673固件在拼合文件中的偏移 (=4096+esp32_size)
    uint8_t  ver_major;      // 版本号: 1.4.8 -> 0x01
    uint8_t  ver_minor;      // 0x04
    uint8_t  ver_patch;      // 0x08
    uint8_t  build_year[4];  // ASCII: "2026"
    uint8_t  build_month[2]; // ASCII: "06"
    uint8_t  build_day[2];   // ASCII: "02"
    uint8_t  build_hour[2];  // ASCII: "14"
    uint8_t  build_minute[2];// ASCII: "17"
} ota_combined_header_t;
#pragma pack()

// US673 OTA串口升级(由外部实现注册)
typedef void (*us673_ota_start_fn)(uint32_t mcu_size);
void ota_register_us673_ota(us673_ota_start_fn fn);

#endif
