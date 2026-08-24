/*
 * svc_dev_info.h — device identity / provisioning service.
 * Owns NVS-backed identity + the provisioning boot check; typed KV accessors.
 */

#pragma once

#include "app_service.h"

#ifdef __cplusplus
extern "C" {
#endif

/* NVS 键名，默认命名空间为 "storage" */
#define KV_SSID                  "ssid"          /* Wi-Fi 名称 */
#define KV_PSK                   "psk"           /* Wi-Fi 密码 */
#define KV_DEV_DID               "did"           /* 设备 DID */
#define KV_JOYINSIDE_BOTID       "botid"         /* 智慧树机器人 ID */
#define KV_JOYINSIDE_APPID       "appid"         /* 应用 ID */
#define KV_JOYINSIDE_VENDORID    "vendorid"      /* 厂商 ID */
#define KV_JOYINSIDE_AK_ID       "accessKeyID"   /* 访问密钥 ID */
#define KV_JOYINSIDE_AK_SECRET   "accessKeySecert" /* 访问密钥 */
#define KV_JOYINSIDE_DEVICETOKEN "devicetoken"   /* accessKey 的 MD5 十六进制值 */
#define KV_DEV_PID               "pid"           /* 设备产品 ID */
#define KV_DEV_VOL               "vol"           /* 设备音量 */
#define KV_DEV_FEATURE_VERSION   "feature_ver"   /* 功能版本 */
#define KV_DEV_MODEL_ID          "model_id"      /* 设备型号 ID */
#define KV_CONFIG_REQUEST_URL    "config_url"    /* 配置请求地址 */
#define KV_CERT_TOKEN            "cert_token"    /* 蓝牙配网写入，证书激活后删除 */
#define KV_DEV_CERT             "dev_cert"      /* XIOT 设备证书 */
#define KV_DEV_PRIVATE_KEY      "private_key"   /* XIOT 设备私钥 */
#define KV_ACCESS_POINT_URL     "access_url"    /* XIOT 接入点地址 */
#define KV_MCU_OTA_PARAMS       "fw_ota"        /* 外部 MCU XMODEM OTA 参数 */
#define KV_TIMER_CONFIG         "timer_blob"    /* 定时任务表，恢复出厂时清除 */
#define KV_AUDIO_TTS_ENABLE     "tts_e"         /* TTS 转发开关，升级后保留 */
#define KV_RMS_FUNC_TYPE        "func_type"     /* 唤醒能量拟合类型，0 为线性 */
#define KV_RMS_PARAM1           "param1"        /* 拟合斜率 k */
#define KV_RMS_PARAM2           "param2"        /* 拟合偏移 b，放大 100 倍 */
#define KV_RMS_PARAM3           "param3"        /* 二次拟合预留参数 */

/* Audio volume defaults (0..100); shared source of truth for svc_audio,
   svc_at_uart and svc_iot_cloud. */
#define AUDIO_VOLUME_DEFAULT   80
#define AUDIO_VOLUME_MAX       100

/**
 * @brief 配置信息检查结果
 */
typedef enum {
    DEV_INFO_OK = 0,             /*!< 配置信息完整 */
    DEV_INFO_NO_JOYINSIDE,       /*!< 缺少 appid、访问密钥或 vendorid */
    DEV_INFO_NO_WIFI,            /*!< 缺少 Wi-Fi 配置信息 */
    DEV_INFO_NO_XIOT_PID,        /*!< 缺少设备 PID */
    DEV_INFO_NO_XIOT_INFO,       /*!< 缺少配置请求地址 */
    DEV_INFO_UNKNOWN = 0xFF,     /*!< 严重或未知异常 */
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
