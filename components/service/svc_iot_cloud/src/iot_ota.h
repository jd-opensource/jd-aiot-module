/*
 * iot_ota.h — report combined-firmware OTA progress/result to the xiot cloud.
 *
 * Clean-room port of the reference cloud_ota_state_report
 * (temp_code/main/xiot_cloud/ota_message.c). It is the ota_cb_t handed to
 * joyinside_ota_start(): each progress/success/fail transition is turned
 * into an AC_SRV_OTA event and sent over the shared xcp_client handle.
 *
 * The reference's ac_check_ota() is intentionally NOT ported: it has no caller
 * (the real OTA-parameter parsing is xiot_check_ota_message in the xmodem_ota
 * path), so it is dead code.
 */

#ifndef __IOT_OTA_H__
#define __IOT_OTA_H__

#include "joyinside_ota.h"   /* ota_cb_t signature + OTA_STATE_* codes */

#include <stdint.h>

#include "xiot_protocol.h"   /* xiot_props_t */

#ifdef __cplusplus
extern "C" {
#endif

/* Parsed xiot OTA parameters (shared by the network-OTA and XMODEM-bridge
   paths; ported from the reference xiot_ota_param_t). */
#define IOT_OTA_URL_MAX_LEN            (256)
#define IOT_OTA_VERSION_MAX_LEN        (32)
#define IOT_OTA_TYPE_MAX_LEN           (16)
#define IOT_OTA_FIRMWARE_NAME_MAX_LEN  (64)
#define IOT_OTA_MD5_MAX_LEN            (32)
#define IOT_OTA_SHA256_MAX_LEN         (64)

typedef struct {
    char url[IOT_OTA_URL_MAX_LEN + 1];
    char version[IOT_OTA_VERSION_MAX_LEN + 1];
    char md5[IOT_OTA_MD5_MAX_LEN + 1];
    char sha256[IOT_OTA_SHA256_MAX_LEN + 1];
    char type[IOT_OTA_TYPE_MAX_LEN + 1];
    char fireware_path[IOT_OTA_FIRMWARE_NAME_MAX_LEN + 1];
    uint32_t crc32;
    uint32_t fireware_size;
} xiot_ota_param_t;

/**
 * @brief  Extract OTA parameters from the FIRM_INFO combination property
 *
 * @note   Ported from the reference xiot_check_ota_message. Fills version / md5 /
 *         url / type / size / sha256 from the object-model piids.
 *
 * @param[in]   p      The combination property's inner prop set
 * @param[out]  param  Parsed parameters
 *
 * @return 0 on success, -1 if a required field is missing or mistyped
 */
int xiot_check_ota_message(xiot_props_t *p, xiot_ota_param_t *param);


/**
 * @brief  OTA state callback (ota_cb_t): report one transition to the cloud
 *
 * @note   Runs on joyinside_ota's ota_thread. Sends an AC_SRV_OTA event
 *         (progress / success / fail). No-op if the control cloud is down.
 *
 * @param[in]  usr_data  Unused (kept for the ota_cb_t signature)
 * @param[in]  ota_state OTA_STATE_IN_PROGRESS / _SUCCESS / _FAIL
 * @param[in]  result    OTA_STATE_RESULT_* code (used on FAIL)
 * @param[in]  percent   Download percent (used on IN_PROGRESS)
 */
void iot_ota_state_report(void *usr_data, int ota_state, int result, int percent);

/**
 * @brief  Set the firmware version reported on OTA success
 *
 * @note   Call before joyinside_ota_start() so the AC_EIID_OTA_SUCCESS event carries the
 *         new version. Stored in a static buffer; empty until set.
 *
 * @param[in]  ver  Version string (NULL clears it)
 */
void iot_ota_set_firm_ver(const char *ver);

#ifdef __cplusplus
}
#endif

#endif /* __IOT_OTA_H__ */
