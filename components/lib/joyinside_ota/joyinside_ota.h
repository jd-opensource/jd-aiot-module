/*
 * joyinside_ota.h — combined-firmware OTA engine (ESP32 image + US673 image).
 *
 * Downloads the combined OTA package (4K header + ESP32 _ota.bin + US673
 * firmware) over HTTPS, streams the ESP32 part to the app partition and the
 * US673 part to the us673_ota data partition, then hands the US673 push to
 * the registered CIAS callback (implemented in svc_iot_cloud). Also exposes
 * the shared us673_ota-partition aligned-write helpers used by the local
 * serial OTA path.
 *
 * State model: single-instance engine. joyinside_ota_start() spawns one worker task;
 * joyinside_ota_is_running() is true from spawn until the worker exits (download +
 * flash phase only — the async US673 CIAS push runs after, tracked by the
 * caller via its own is_running).
 */

#ifndef __JOYINSIDE_OTA_H__
#define __JOYINSIDE_OTA_H__

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* OTA state machine (reported to the cloud via the ota_cb_t callback) */
enum {
    OTA_STATE_INIT = 0,
    OTA_STATE_IN_PROGRESS,
    OTA_STATE_SUCCESS,
    OTA_STATE_FAIL,
};

/* OTA result codes (protocol values reported to the cloud) */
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

/**
 * @brief  OTA progress callback (owned by the caller, e.g. iot_ota_state_report)
 *
 * @param[in]  usr_data    Opaque user data passed to joyinside_ota_start
 * @param[in]  ota_state   One of OTA_STATE_INIT/IN_PROGRESS/SUCCESS/FAIL
 * @param[in]  result      One of the OTA_STATE_RESULT_* codes on FAIL
 * @param[in]  percent     Download progress (0..100, capped at 99 while running)
 */
typedef void (*ota_cb_t)(void *usr_data, int ota_state, int result, int percent);

/**
 * @brief  Start the combined-firmware OTA download worker (one-shot)
 *
 * @note   Non-blocking: spawns the worker task and returns. No-op if an OTA
 *         is already running. On success the worker either hands the US673
 *         part to the registered CIAS push or schedules the reboot itself.
 *
 * @param[in]  url      HTTPS URL of the combined .bin package (copied)
 * @param[in]  cb       Progress callback (may be NULL)
 * @param[in]  md5      Expected MD5 of the whole package, or NULL to skip
 *                      verification (copied)
 * @param[in]  usr_data Passed through to @p cb
 */
void joyinside_ota_start(const char *url, ota_cb_t cb, char *md5, void *usr_data);

/**
 * @brief  True while the ESP32 download/flash phase is running
 *
 * @note   Covers only the download + flash phase; the async US673 CIAS push
 *         runs after this returns false — combine with the US673 OTA
 *         is_running to cover the whole combined-OTA lifetime.
 */
bool joyinside_ota_is_running(void);

/* ---- Combined-firmware header ---- */

#define OTA_COMBINED_MAGIC       0x55673341
#define OTA_COMBINED_HEADER_SIZE 4096

#pragma pack(1)
typedef struct {
    uint32_t magic;         /* 0x55673341 */
    uint32_t header_size;   /* 4096 */
    uint32_t esp32_size;    /* ESP32 _ota.bin byte count */
    uint32_t mcu_size;      /* US673 firmware byte count */
    uint32_t esp32_offset;  /* ESP32 image offset in the combined file (= 4096) */
    uint32_t mcu_offset;    /* US673 image offset (= 4096 + esp32_size) */
    uint8_t  ver_major;     /* version 1.4.8 -> 0x01 */
    uint8_t  ver_minor;     /* 0x04 */
    uint8_t  ver_patch;     /* 0x08 */
    uint8_t  build_year[4];  /* ASCII: "2026" */
    uint8_t  build_month[2]; /* ASCII: "06" */
    uint8_t  build_day[2];   /* ASCII: "02" */
    uint8_t  build_hour[2];  /* ASCII: "14" */
    uint8_t  build_minute[2];/* ASCII: "17" */
} joyinside_ota_combined_header_t;
#pragma pack()

/**
 * @brief  US673-push callback; registered by the owner of the CIAS OTA path
 *
 * @param[in]  mcu_size  US673 firmware size in bytes
 */
typedef void (*us673_ota_start_fn)(uint32_t mcu_size);

/**
 * @brief  Register the US673 CIAS OTA push callback
 *
 * @note   Called by the combined-OTA worker after the ESP32 image landed and
 *         the US673 image was staged in the us673_ota partition.
 */
void joyinside_ota_register_us673_ota(us673_ota_start_fn fn);

/* ---- us673_ota partition aligned-write helpers (shared with serial OTA) ----
 *
 * Unified writer for the us673_ota partition: 4-byte aligned accumulation
 * with 0xFF padding of the tail block; erase is lazy per 4K sector (sequential
 * writes erase a sector only when the write first reaches it), so the begin
 * phase never blocks for a multi-MB synchronous erase.
 *
 * - begin: locate the partition + validate capacity + reset internal
 *   alignment/offset/erase state (no erase); returns 0 on success,
 *   1 = partition not found, 2 = firmware larger than partition.
 * - feed : write @p len bytes in 4-byte-aligned order (lazy sector erase);
 *   returns false if begin failed or an erase/write failed.
 * - flush: pad a trailing partial block with 0xFF and write it.
 */
int  joyinside_us673_ota_recv_begin(uint32_t mcu_size);
bool joyinside_us673_ota_recv_feed(const uint8_t *buf, int len);
void joyinside_us673_ota_recv_flush(void);

#ifdef __cplusplus
}
#endif

#endif /* __JOYINSIDE_OTA_H__ */
