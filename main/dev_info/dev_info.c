#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdint.h>

#include <esp_err.h>
#include <esp_system.h>
#include <nvs_flash.h>
#include <esp_mac.h>

#include <mbedtls/base64.h>

#include <esp_heap_caps.h>

#include "joyinside_log.h"
#include "joyinside_kv.h"
#include "joyinside_err.h"

#include "dev_info.h"

#ifdef TEST
#define TEST_DEVICE_TOKEN       "a99f55c00d28xa8f81Va16e34l9fed76"
#define TEST_BOTID              "0f37e151f3a64452863803195da98dfd\0"
#define TEST_DEV_DID            "00@10wEj"

#define TEST_XCP_DEV_CRT_PEM                                                  \
    "-----BEGIN CERTIFICATE-----\n"                                      \
    "MIIBWzCCAQECBADk4okwCgYIKoZIzj0EAwIwODELMAkGA1UEBhMCQ04xFjAUBgNV\n" \
    "BAoMDUpEIFhJT1QgQ2xvdWQxETAPBgNVBAMMCCouamQuY29tMCAXDTI1MTIxNjA3\n" \
    "MTgyMVoYDzIwNzUxMjA0MDcxODIxWjA2MQswCQYDVQQGEwJDTjEUMBIGA1UECgwL\n" \
    "SkQgREVWSUNFXzExETAPBgNVBAMMCDAwQDEwd0VqMFkwEwYHKoZIzj0CAQYIKoZI\n" \
    "zj0DAQcDQgAEieTADcgsXRh2GfyWbYkeWxatxy9+glfbn8aRgfe+EIE73KyGQbz3\n" \
    "ewoQGdW+fu7Hn3TR1Ajyfpr30UynT3/MvzAKBggqhkjOPQQDAgNIADBFAiEAvA3S\n" \
    "PNHsgO7e3WRtun0GumbDfu2TezOvTPD7vBZ0HvYCIA00I6pYgswwyqwqMjsSINnm\n" \
    "zrdSrDxFCP2AgS0G4zKm\n" \
    "-----END CERTIFICATE-----"


#define TEST_XCP_PRIV_KEY_PEM                                                 \
    "-----BEGIN EC PRIVATE KEY-----\n"                                    \
    "MHcCAQEEIMpUpqMAf3CBQJbskDzsM9qoT8yhGuAPMHrhuEj0YGphoAoGCCqGSM49\n"  \
    "AwEHoUQDQgAEieTADcgsXRh2GfyWbYkeWxatxy9+glfbn8aRgfe+EIE73KyGQbz3\n"  \
    "ewoQGdW+fu7Hn3TR1Ajyfpr30UynT3/Mvw==\n"      \
    "-----END EC PRIVATE KEY-----"

#define TEST_SERVER_URL     "test-cert-xiot-device-accesspoint.jd.com:2000"
#define DEVICE_TYPE         "urn:jd-spec:device:speaker:0000a015:jd:jdzhj01jg:1"
// #define TEST_SERVER_URL     "test-cert-xiot-device-accesspoint.jd.com:2000/00@10wEj/urn:jd-spec:device:air-conditioner:00000005:jd:mhbkwy0521013515cw:1"

#endif

int get_info_by_key(char *key, char *buf, int len)
{
    if (!buf || len <= 0) {
        return JOYINSIDE_ERR_INVALID_ARG;
    }
    int ret = JOYINSIDE_OK;
    char *_tmp = (char *)heap_caps_malloc(len, MALLOC_CAP_INTERNAL);
    if (!_tmp) {
        joyinside_log_err("OOM at alloc get info (%d).", len);
        return JOYINSIDE_ERR_NO_MEM;
    }
    int g_len = len;

    ret = joyinside_kv_get(key, _tmp, &g_len);
    if ( ret == JOYINSIDE_OK) {        
        memcpy(buf, _tmp, g_len);
        // 只在缓冲有余量时补 \0: 字符串读(缓冲远大于值, 如 appid 读进 1024)补终止符, 修 %s 读越界乱码;
        // 定长二进制读(缓冲刚好装满, 如 int pid/vol、PSK 密钥)g_len==len 时不补/不截断, 原样保留 —— 否则污染凭据致 XCP 认证失败。
        if (g_len < len) buf[g_len] = '\0';
    } else {
        //joyinside_log_warn("get %s from nvs error: %d.", key, ret);
    }
    heap_caps_free(_tmp);
    return ret;
}

int set_info_by_key(char *key, char *buf, int len)
{
    if (!buf || len <= 0) {
        return JOYINSIDE_ERR_INVALID_ARG;
    }
    char *_tmp = (char *)heap_caps_malloc(len, MALLOC_CAP_INTERNAL);
    if (!_tmp) {
        joyinside_log_err("OOM at alloc set info(%d).", len);
        return JOYINSIDE_ERR_NO_MEM;
    }
    memcpy(_tmp, buf, len);
    int ret = joyinside_kv_set(key, _tmp, len);
    heap_caps_free(_tmp);
    return ret;
}

static int generate_self_did(char *did, int len)
{
    uint8_t basemac[6] = {0x00};
    ESP_ERROR_CHECK(esp_read_mac(basemac, ESP_MAC_BT));
    //joyinside_base64_encode((unsigned char *)did, len, basemac, sizeof(basemac));
    mbedtls_base64_encode((unsigned char *)did, len, (size_t *)&len, basemac, sizeof(basemac));
    did[len-1] = '\0';
    return JOYINSIDE_OK;
}

info_status_t devinfo_check()
{
    info_status_t status = JOYINSIDE_INFO_STATE_UNKONW;
    #define STRING_MAX 1024
    char *tmp = malloc(STRING_MAX);
    if (!tmp) {
        joyinside_log_err("OOM at alloc devinfo tmp buffer.");
        goto devinfo_check_end;
    }
    #if 0
    //memst(tmp, 0x00, STRING_MAX);
    if (!global_get_did()) {
        if (generate_self_did(tmp, 9) != JOYINSIDE_ERR_OK) {
            joyinside_log_err("Generate 8 bytes did error.");
            status = JOYINSIDE_INFO_STATE_NOT_DID;
            goto devinfo_check_end;
        }
        global_set_did(tmp);
    }
    #endif

    joyinside_log_info("did: %s", global_get_did()?global_get_did():"NULL");
    
    if (get_info_by_key(JOYINSIDE_KV_JOYINSIDE_APPID, tmp, STRING_MAX) != JOYINSIDE_OK) {
        joyinside_log_info("Get the appid info faied");
        status = JOYINSIDE_INFO_STATE_NOT_JOYINSIDE_INFO;
        goto devinfo_check_end;
    }
    joyinside_log_info("appid: %s", tmp);


    if (get_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_ID, tmp, STRING_MAX) != JOYINSIDE_OK) {
        joyinside_log_info("Get the accesskeyid info faied");
        status = JOYINSIDE_INFO_STATE_NOT_JOYINSIDE_INFO;
        goto devinfo_check_end;
    }

    if (get_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_SECERT, tmp, STRING_MAX) != JOYINSIDE_OK) {
        joyinside_log_info("Get the accesskeysecert info faied");
        status = JOYINSIDE_INFO_STATE_NOT_JOYINSIDE_INFO;
        goto devinfo_check_end;
    }

    if (get_info_by_key(JOYINSIDE_KV_JOYINSIDE_VENDORID, tmp, STRING_MAX) != JOYINSIDE_OK) {
        joyinside_log_info("Get the vendorid info faied");
        status = JOYINSIDE_INFO_STATE_NOT_JOYINSIDE_INFO;
        goto devinfo_check_end;
    }

    //memst(tmp, 0x00, STRING_MAX);
    if (get_info_by_key(JOYINSIDE_KV_SSID, tmp, STRING_MAX) != JOYINSIDE_OK) {
        joyinside_log_info("Get the wifi info faied.");
        status = JOYINSIDE_INFO_STATE_NOT_WIFI;
        goto devinfo_check_end;
    }

    if (get_info_by_key(JOYINSIDE_KV_DEV_PID, tmp, STRING_MAX) != JOYINSIDE_OK ) {
        joyinside_log_info("Get the device pid info faied");
        status = JOYINSIDE_INFO_STATE_NOT_XIOT_PID;
        goto devinfo_check_end;
    }
    joyinside_log_info("pid: %d", *((int *)tmp));

    if (get_info_by_key(JOYINSIDE_KV_CONFIG_REQUEST_URL, tmp, STRING_MAX) != JOYINSIDE_OK ) {
        status = JOYINSIDE_INFO_STATE_NOT_XIOT_INFO;
        goto devinfo_check_end;
    }

#if 0
    if (get_info_by_key(JOYINSIDE_KV_JOYINSIDE_BOTID, tmp, STRING_MAX) != JOYINSIDE_OK) {
        status = JOYINISDE_INFO_STATE_NOT_BOTID;
        goto devinfo_check_end;
    }
#endif

    status = JOYINSIDE_INFO_STATE_SUCCESS;
    
devinfo_check_end:

    if (tmp) {
        free(tmp);
    }
    return status;
}