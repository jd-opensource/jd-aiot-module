/*
 * svc_dev_info.h — 设备身份与配网服务。
 * 管理 Flash 中保存的身份信息、启动配网检查及类型化键值访问。
 */

#pragma once

#include "app_service.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* NVS 键名，默认命名空间为 "storage"。 */
#define KV_SSID                     "ssid"            /* Wi-Fi 名称 */
#define KV_PSK                      "psk"             /* Wi-Fi 密码 */
#define KV_DEV_DID                  "did"             /* 设备 DID */
#define KV_JOYINSIDE_BOTID          "botid"           /* 智慧树机器人 ID */
#define KV_JOYINSIDE_APPID          "appid"           /* 应用 ID */
#define KV_JOYINSIDE_VENDORID       "vendorid"        /* 厂商 ID */
#define KV_JOYINSIDE_AK_ID          "accessKeyID"     /* 访问密钥 ID */
#define KV_JOYINSIDE_AK_SECRET      "accessKeySecert" /* 访问密钥 */
#define KV_JOYINSIDE_DEVICETOKEN    "devicetoken"     /* accessKey 的 MD5 十六进制值 */
#define KV_DEV_PID                  "pid"             /* 设备产品 ID */
#define KV_DEV_VOL                  "vol"             /* 设备音量 */
#define KV_AUDIO_ENABLE             "audio_enable"    /* 音频总使能，控制MIC与扬声器可用性 */
#define KV_MIC_ENABLE               "me"              /* MIC独立使能偏好，兼容既有NVS语义 */
#define KV_SPEAKER_ENABLE           "speaker_enable"  /* 扬声器独立使能偏好，兼容既有NVS语义 */
#define KV_FULL_DUPLEX              "fd"              /* 全双工对话模式 */
#define KV_DIALOGUE_SILENCE_SECONDS "pd"              /* 连续对话静默时长，单位为秒 */
#define KV_VOICE_WAKEUP             "vw"              /* 语音唤醒业务开关 */
#define KV_NEARBY_WAKEUP            "nw"              /* 就近唤醒仲裁开关 */
#define KV_ALARM_CONFIG             "alarm_blob"      /* 24槽闹钟配置表 */
#define KV_DEV_FEATURE_VERSION      "feature_ver"     /* 功能版本 */
#define KV_DEV_MODEL_ID             "model_id"        /* 设备型号 ID */
#define KV_CONFIG_REQUEST_URL       "config_url"      /* 配置请求地址 */
#define KV_CERT_TOKEN               "cert_token"      /* 蓝牙配网写入，证书激活后删除 */
#define KV_DEV_CERT                 "dev_cert"        /* XIOT 设备证书 */
#define KV_DEV_PRIVATE_KEY          "private_key"     /* XIOT 设备私钥 */
#define KV_ACCESS_POINT_URL         "access_url"      /* XIOT 接入点地址 */
#define KV_MCU_OTA_PARAMS           "fw_ota"          /* 外部 MCU XMODEM OTA 参数 */
#define KV_TIMER_CONFIG             "timer_blob"      /* 定时任务表，恢复出厂时清除 */
#define KV_AUDIO_TTS_ENABLE         "tts_e"           /* TTS 转发开关，升级后保留 */
#define KV_RMS_FUNC_TYPE            "func_type"       /* 唤醒能量拟合类型，0 为线性 */
#define KV_RMS_PARAM1               "param1"          /* 拟合斜率 k */
#define KV_RMS_PARAM2               "param2"          /* 拟合偏移 b，放大 100 倍 */
#define KV_RMS_PARAM3               "param3"          /* 二次拟合预留参数 */
#define KV_VOLUME_CURVE             "vol_curve"       /* 扬声器音量曲线：类型与曲线参数 */
#define KV_KWS_SENSITIVITY          "kws_sens"        /* 唤醒/命令词灵敏度偏移，2 字节，单位 0.1 */
#define KV_DEV_RUN_MODE             "run_mode"        /* 模组工作模式：0 正式工作，1 非远程控制模式 */

/* 音量范围及默认值，供 svc_audio、svc_at_uart 和 svc_iot_cloud 共用。 */
#define AUDIO_VOLUME_MIN            10
#define AUDIO_VOLUME_DEFAULT        80
#define AUDIO_VOLUME_MAX            100

/**
 * @brief 配置信息检查结果。
 */
typedef enum
{
    DEV_INFO_OK = 0,                /*!< 配置信息完整 */
    DEV_INFO_NO_JOYINSIDE,          /*!< 缺少 appid、访问密钥或 vendorid */
    DEV_INFO_NO_WIFI,               /*!< 缺少 Wi-Fi 配置信息 */
    DEV_INFO_NO_XIOT_PID,           /*!< 缺少设备 PID */
    DEV_INFO_NO_XIOT_INFO,          /*!< 缺少配置请求地址 */
    DEV_INFO_UNKNOWN = 0xFF,        /*!< 严重或未知异常 */
} dev_info_status_t;

/**
 * @brief 按键从 NVS 读取值到调用方缓冲区。
 *
 * @param[in] key NVS 键名。
 * @param[out] buf 目标缓冲区。
 * @param[in] len 缓冲区容量。
 * @return 成功返回 ESP_OK，否则返回参数、内存或键不存在错误。
 */
esp_err_t dev_info_get(const char *key, char *buf, int len);

/**
 * @brief 按键向 NVS 写入值。
 *
 * @param[in] key NVS 键名。
 * @param[in] buf 待写入的数据。
 * @param[in] len 待写入的数据长度。
 * @return 成功返回 ESP_OK，否则返回参数、内存或写入错误。
 */
esp_err_t dev_info_set(const char *key, const void *buf, int len);

/**
 * @brief 按键删除 NVS 中的值。
 *
 * @param[in] key NVS 键名。
 * @return 删除成功或键不存在返回 ESP_OK，否则返回参数或删除错误。
 */
esp_err_t dev_info_del(const char *key);

/**
 * @brief 检查设备配网资料完整性。
 *
 * @return 反映 NVS 资料状态的 dev_info_status_t。
 */
dev_info_status_t dev_info_check(void);

/**
 * @brief PID 缺失时写入内置默认产品身份，已有 PID 时不覆盖。
 *
 * @return 成功返回 ESP_OK，NVS 写入失败返回 ESP_FAIL。
 */
esp_err_t dev_info_ensure_defaults(void);

/**
 * @brief 获取设备资料服务的注册描述符。
 *
 * @return 设备资料服务描述符。
 */
const app_service_t *svc_dev_info_service(void);

#ifdef __cplusplus
}
#endif
