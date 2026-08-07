/*
 * svc_dev_info.h — device identity / provisioning service.
 * Owns NVS-backed identity + the provisioning boot check; typed KV accessors.
 */

#pragma once

#include "app_service.h"

#ifdef __cplusplus
extern "C" {
#endif

/* NVS keys (namespace defaults to "storage") */
#define KV_SSID                 "ssid"
#define KV_PSK                  "psk"
#define KV_DEV_DID              "did"
#define KV_JOYINSIDE_BOTID      "botid"
#define KV_JOYINSIDE_APPID      "appid"
#define KV_JOYINSIDE_VENDORID   "vendorid"
#define KV_JOYINSIDE_AK_ID      "accessKeyID"
#define KV_JOYINSIDE_AK_SECRET  "accessKeySecert"
#define KV_JOYINSIDE_DEVICETOKEN "devicetoken"   /* hex(md5(accessKey)), from xiot get-access-key result */
#define KV_DEV_PID              "pid"
#define KV_DEV_VOL              "vol"
#define KV_DEV_FEATURE_VERSION  "feature_ver"
#define KV_DEV_MODEL_ID         "model_id"
#define KV_CONFIG_REQUEST_URL   "config_url"
#define KV_CERT_TOKEN           "cert_token"    /* transient: set at BLE provisioning, deleted after xiot cert activation */
#define KV_DEV_CERT             "dev_cert"      /* xiot device certificate (from cert activation) */
#define KV_DEV_PRIVATE_KEY      "private_key"   /* xiot device private key */
#define KV_ACCESS_POINT_URL     "access_url"    /* xiot access point base url */
#define KV_MCU_OTA_PARAMS       "fw_ota"        /* xiot_ota_param_t blob for the external-host XMODEM OTA */
#define KV_TIMER_CONFIG         "timer_blob"    /* device-timer table blob (cleared on factory reset) */
#define KV_AUDIO_TTS_ENABLE     "tts_e"         /* 1-byte uint8 TTS-forward gate; legacy on-flash key, survives OTA */
#define KV_RMS_FUNC_TYPE        "func_type"    /* 1-byte uint8 wake-energy fit type (0=linear) */
#define KV_RMS_PARAM1           "param1"       /* int32 fit slope k (colleague-compatible KV) */
#define KV_RMS_PARAM2           "param2"       /* int32 fit offset b, x100 fixed point */
#define KV_RMS_PARAM3           "param3"       /* int32 reserved (parabola) */

/* Audio volume defaults (0..100); shared source of truth for svc_audio,
   svc_at_uart and svc_iot_cloud. */
#define AUDIO_VOLUME_DEFAULT   80
#define AUDIO_VOLUME_MAX       100

/**
 * @brief  Provisioning check result
 */
typedef enum {
    DEV_INFO_OK = 0,             /*!< Fully provisioned */
    DEV_INFO_NO_JOYINSIDE,       /*!< Missing appid/accesskey/vendorid */
    DEV_INFO_NO_WIFI,            /*!< Missing Wi-Fi credentials */
    DEV_INFO_NO_XIOT_PID,        /*!< Missing device PID */
    DEV_INFO_NO_XIOT_INFO,       /*!< Missing config-request URL */
    DEV_INFO_UNKNOWN = 0xFF,     /*!< Fatal / unexpected */
} dev_info_status_t;

/**
 * @brief  Read a value by key from NVS into a caller buffer
 * @param[in]  key  NVS key
 * @param[out] buf  Destination
 * @param[in]  len  Capacity of buf
 * @return ESP_OK on success; ESP_ERR_INVALID_ARG / NO_MEM / NOT_FOUND otherwise
 */
esp_err_t dev_info_get(const char *key, char *buf, int len);

/**
 * @brief  Write a value by key to NVS
 * @return ESP_OK on success; ESP_ERR_INVALID_ARG / NO_MEM / ESP_FAIL otherwise
 */
esp_err_t dev_info_set(const char *key, const void *buf, int len);

/**
 * @brief  Delete a value by key from NVS
 * @return ESP_OK on success (or key absent); ESP_ERR_INVALID_ARG / ESP_FAIL otherwise
 */
esp_err_t dev_info_del(const char *key);

/**
 * @brief  Run the provisioning check
 * @return dev_info_status_t reflecting what is present in NVS
 */
dev_info_status_t dev_info_check(void);

/**
 * @brief  Seed built-in default product identity when no external MCU has
 *         provisioned one (pid absent). Writes pid/appid/accessKey/secret/
 *         vendorid/feature_ver/model_id. No-op once a pid is present.
 * @return ESP_OK on success, ESP_FAIL on NVS write failure
 */
esp_err_t dev_info_ensure_defaults(void);

/**
 * @brief  Get this service's lifecycle descriptor for registration
 */
const app_service_t *svc_dev_info_service(void);

#ifdef __cplusplus
}
#endif
