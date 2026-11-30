/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef __DEV_INFO_H__
#define __DEV_INFO_H__

#include "dev_config.h"

#ifdef __cplusplus
extern "C" {
#endif
#define USE_XIOT_CLOUD

#define JOYINSIDE_KV_SSID                       "ssid"
#define JOYINSIDE_KV_PSK                        "psk"

#define JOYINSIDE_KV_DEV_DID                    "did"
#define JOYINSIDE_KV_JOYINSIDE_BOTID            "botid"
#define JOYINSIDE_KV_JOYINSIDE_APPID            "appid"
#define JOYINSIDE_KV_JOYINSIDE_VENDORID         "vendorid"
#define JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_ID     "accessKeyID"
#define JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_SECERT "accessKeySecert"


#define JOYINSIDE_KV_TIMER_CONFIG               "timer_blob"
#define JOYINSIDE_KV_JOYINSIDE_AUDIO_TTS_ENABLE "tts_e"

#define JOYINSIDE_KV_AUDIO_ENABLE               "ae"
#define JOYINSIDE_KV_MIC_ENABLE                 "me"
#define JOYINSIDE_KV_SPEAKER_ENABLE             "se"

#define JOYINSIDE_KV_CHAT_FULL_DUPLEX           "fd"
#define jOYINSIDE_KV_CHAT_PERSISTENT_DIALOGUE   "pd"
//#define jOYINSIDE_KV_CHAT_TIMEOUT               "ct"

#define JOYINSIDE_KV_VOICE_WAKEUP               "vw"
#define JOYINSIDE_KV_NEAEBY_WAKEUP              "nw"

#define JOYINSIDE_KV_DEV_MIC_GAIN               "mic_g"
#define JOYINSIDE_KV_DEV_MIC_RMS                "mic_r"
#define JOYINSIDE_KV_DEV_VOL                    "vol"
#define JOYINSIDE_KV_DEV_VOLUME_MAPS            "vol_m"

#define JOYINSIDE_KV_LOG_LEVEL                  "log_l"

#define JOYINSIDE_KV_DEV_RUN_MODE               "run_mode"

#ifdef USE_XIOT_CLOUD
#define JOYINSIDE_KV_DEV_PID                    "pid"
#define JOYINSIDE_KV_DEV_MODEL_ID               "model_id"
#define JOYINSIDE_KV_DEV_FEATURE_VERSION        "feature_ver"
#define JOYINSIDE_KV_SERVER_URL                 "serverurl"
#define JOYINSIDE_KV_DEVICETOKEN                "devicetoken"
#define JOYINSIDE_KV_DEV_CERT                   "dev_cert"
#define JOYINSIDE_KV_DEV_PRIVATE_KEY            "private_key"
#define JOYINSIDE_KV_CONFIG_REQUEST_URL         "config_url"
#define JOYINSIDE_KV_ACCESS_POINT_URL           "access_url"
#define JOYINSDIE_KV_USER_ID                    "uid"
#endif

#define USE_XMODEM_OTA
#ifdef USE_XMODEM_OTA
#define JOYINSIDE_KV_MCU_OTA_PARAMS             "fw_ota"
#endif

#define JOYINSDIE_KV_RMS_FUNC_TYPE               "func_type"
#define JOYINSDIE_KV_RMS_PARAM1                  "param1"
#define JOYINSDIE_KV_RMS_PARAM2                  "param2"
#define JOYINSDIE_KV_RMS_PARAM3                  "param3"

int get_info_by_key(char *key, char *buf, int len);
int set_info_by_key(char *key, char *buf, int len);

typedef enum {
    JOYINSIDE_INFO_STATE_SUCCESS = 0,
    JOYINSIDE_INFO_STATE_NOT_DID,
    JOYINSIDE_INFO_STATE_NOT_WIFI,
    
    JOYINSIDE_INFO_STATE_NOT_JOYINSIDE_INFO,

    #ifdef USE_XIOT_CLOUD
    JOYINSIDE_INFO_STATE_NOT_XIOT_PID,
    JOYINSIDE_INFO_STATE_NOT_XIOT_INFO,
    #endif

    JOYINSIDE_INFO_STATE_NOT_BOTID,

    JOYINSIDE_INFO_STATE_UNKONW = 0xFF,
}info_status_t;

info_status_t devinfo_check();

#ifdef __cplusplus
}
#endif

#endif