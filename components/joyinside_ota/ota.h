#ifndef __OTA_H__
#define __OTA_H__

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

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
bool ota_is_running(void);   // OTA下载/写flash阶段进行中(不含US673 UART异步阶段,那阶段用us673_ota_is_running)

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
typedef esp_err_t (*us673_ota_start_fn)(uint32_t mcu_size);
void ota_register_us673_ota(us673_ota_start_fn fn);

esp_err_t ota_us673_prepare_resume(uint32_t *mcu_size);
esp_err_t ota_us673_pending_complete(void);
esp_err_t ota_restore_running_boot(void);
void ota_us673_report_result(bool success);

// us673_ota分区对齐写入共享helper(网络OTA与串口本地OTA复用同一实现):
// 统一写入us673_ota分区, 4字节对齐累积 + 尾块0xFF补齐; 擦除按4K扇区惰性进行(顺序写入, 写到某扇区前才擦它),
// 避免begin阶段一次性同步擦几MB长时间阻塞。
// begin: 查找分区 + 校验容量 + 复位内部对齐/偏移/擦除状态(不擦除); 返回 0成功/1分区找不到/2固件超分区容量。
// feed : 按内部偏移顺序4字节对齐写入(写入前自动惰性擦所在扇区); begin未成功或擦除失败时返回false。
// flush: 尾块不足4字节时用0xFF补齐后写入。
int us673_ota_recv_begin(uint32_t mcu_size);
bool us673_ota_recv_feed(const uint8_t *buf, int len);
bool us673_ota_recv_flush(void);

#endif
