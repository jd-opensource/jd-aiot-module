/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include <stdint.h>

#include <esp_heap_caps.h>

#include "cJSON.h"
#include "mbedtls/md.h"

#include "hal_http.h"
#include "dev_info.h"
#include "joyinside_log.h"
#include "joyinside_kv.h"

#include "joyinside_event.h"
#include "joyinside_time.h"
#include "state.h"

#include "joyinside_err.h"
#include "color_request.h"

#include "dev_info.h"

#include "joyinside_global.h"



#define COLOR_API_URL(buf, len, server, timestamp_str, sign) \
    snprintf(buf, len, "%s&t=%s&sign=%s", server, timestamp_str, sign);


/*
 * 颜色网关密钥不在开源版本中提供，见 main/xiot_cloud/color_request.c 的说明。
 * The color-gateway key is intentionally not bundled; see color_request.c.
 */
#define IOT_COLOR_GATEWAY_APP_ID                  "jdsmart-device-iot"

#define CERT_URL                    "xiot.cert.obtain.url"
#define ACCESSPOINT_URL             "xiot.accesspoint.cert.url"
#define PRODUCT_LAST_RESOURCES_URL  "xiot.product.last.resources.url"
#define AI_DEVICE_REGISTER_URL      "xiot.ai.device.register.url"
#define AI_AUDIO_CONNECT_CONFIG     "xiot.ai.audio.connect.config"

#define URL_SIZE_MAX                1024
#define CERT_SIZE_MAX               1024

#define CERT_POST_BODY(buf, len, cert_token) \
    do { \
        snprintf((buf), (len), "{\"certToken\":\"%s\"}", cert_token); \
    } while(0)

extern void print_mem(char *msg);

static int request_cert_process(unsigned char *response, int len, void *params)
{
    print_mem("request_cert_process 1");

    cJSON *root = NULL;
    int ret = JOYINSIDE_ERR_OK;
    

    // 解析JSON数据
    root = cJSON_ParseWithLengthOpts((const char *)response, len, NULL, 0);
    if (root == NULL || !cJSON_IsObject(root)) {
        joyinside_log_err("Failed to parse JSON");
        ret = -JOYINSIDE_ERR_FAIL;
        goto request_cert_process_end;
    }
    print_mem("request_cert_process 2");
    cJSON *code = cJSON_GetObjectItem(root, "code");
    if (code == NULL || !cJSON_IsString(code)) {
        joyinside_log_err("Failed to get code field");
        ret = -JOYINSIDE_ERR_FAIL;
        goto request_cert_process_end;
    }

    const char *code_value = cJSON_GetStringValue(code);
    if (strcmp(code_value, "SUCCESS") != 0) {
        joyinside_log_err("Response code is not SUCCESS: %s", code_value);
        ret = -JOYINSIDE_ERR_FAIL;
        goto request_cert_process_end;  
    }

    cJSON *data = cJSON_GetObjectItem(root, "data");
    if (data == NULL || !cJSON_IsObject(data)) {
        joyinside_log_err("Failed to get data field");
        ret = -JOYINSIDE_ERR_FAIL;
        goto request_cert_process_end;
    }
    
    cJSON *did = cJSON_GetObjectItem(data, "did");
    if ( !did || !cJSON_IsString(did) || !did->valuestring ) {
        joyinside_log_err("Failed to get did field");
        ret = -JOYINSIDE_ERR_FAIL;
        goto request_cert_process_end;
    }

    cJSON *device_cert = cJSON_GetObjectItem(data, "deviceCertificate");
    if ( !device_cert  || !cJSON_IsString(device_cert) || !device_cert->valuestring) {
        joyinside_log_err("Failed to get deviceCertificate field");
        ret = -JOYINSIDE_ERR_FAIL;
        goto request_cert_process_end;
    }

    cJSON *private_key = cJSON_GetObjectItem(data, "privateKey");
    if ( !private_key || !cJSON_IsString(private_key) || !private_key->valuestring) {
        joyinside_log_err("Failed to get privateKey field");
        ret = -JOYINSIDE_ERR_FAIL;
        goto request_cert_process_end;
    }
    print_mem("request_cert_process 3");
    if (did_set(did->valuestring) != JOYINSIDE_OK) {
        joyinside_log_err("Failed to save did field");
        ret = -JOYINSIDE_ERR_FAIL;
        goto request_cert_process_end;
    }

    if (set_info_by_key(JOYINSIDE_KV_DEV_CERT, device_cert->valuestring, strlen(device_cert->valuestring)+1) != JOYINSIDE_OK) {
        joyinside_log_err("Failed to save cert field");
        ret = -JOYINSIDE_ERR_FAIL;
        goto request_cert_process_end;
    }

    if (set_info_by_key(JOYINSIDE_KV_DEV_PRIVATE_KEY, private_key->valuestring, strlen(private_key->valuestring)+1) != JOYINSIDE_OK) {
        joyinside_log_err("Failed to save cert field");
        ret = -JOYINSIDE_ERR_FAIL;
        goto request_cert_process_end;
    }
    print_mem("request_cert_process 4");
    //global_free_token();
    joyinside_log_info("Certificate retrieval completed successfully");
    ret = JOYINSIDE_OK;

request_cert_process_end:
    
    if (root)
        cJSON_Delete(root);
    print_mem("request_cert_process 5");
    joyinside_log_info("Certificate retrieval completed successfully.....");
    return ret;
}

int request_dev_cert(char *token, char *url)
{
    if (!token || !url ) {
        return JOYINSIDE_ERR_INVALID_ARG;
    }
    int ret = JOYINSIDE_ERR_OK;

    char *body = (char *)heap_caps_malloc(CERT_SIZE_MAX, MALLOC_CAP_SPIRAM);
    if (!body) {
        joyinside_log_err("OOM at alloc(%d) cert buffer request cert.", CERT_SIZE_MAX);
        ret = JOYINSIDE_ERR_NO_MEM;
        goto request_dev_cert_end;
    }
    print_mem("request_dev_cert 1");
    memset(body, 0x00, CERT_SIZE_MAX);
    CERT_POST_BODY(body, CERT_SIZE_MAX, token);
    ret = color_default_request(url, body, request_cert_process, NULL);
    print_mem("request_dev_cert 2");
    joyinside_log_debug(">>>> request dev cert end result: %d.", ret);

request_dev_cert_end:
    if (body) {
        heap_caps_free(body);
    }
    print_mem("request_dev_cert 3");
    return ret;
}


static int public_config_process(unsigned char *response, int len, void *params)
{
    int ret = JOYINSIDE_OK;
    cJSON *root = NULL;

    root = cJSON_ParseWithLengthOpts((const char *)response, len, NULL, 0);
    if (root == NULL || !cJSON_IsObject(root)) {
        joyinside_log_err("Failed to parse JSON");
        ret = -JOYINSIDE_ERR_FAIL;
        goto post_public_config_cb_end;
    }

    cJSON *code = cJSON_GetObjectItem(root, "code");
    if ( code == NULL || !cJSON_IsString(code) ) {
        joyinside_log_err("Failed to get code field");
        ret = -JOYINSIDE_ERR_FAIL;
        goto post_public_config_cb_end;
    }

    if ( !code->valuestring || 
        strncasecmp(code->valuestring, "SUCCESS", strlen(code->valuestring)) != 0 ) {
        joyinside_log_err("Post config the url isn't SUCCESS, it's %s", code->valuestring);
        ret = -JOYINSIDE_ERR_FAIL;
        goto post_public_config_cb_end;
    }

    cJSON *data = cJSON_GetObjectItem(root, "data");
    if (data == NULL || !cJSON_IsObject(data)) {
        joyinside_log_err("Failed to get data field");
        ret = -JOYINSIDE_ERR_FAIL;
        goto post_public_config_cb_end;
    }    

    cJSON *accesspoint_url = cJSON_GetObjectItem(data, ACCESSPOINT_URL);
    if (!accesspoint_url || !cJSON_IsString(accesspoint_url) 
        || !accesspoint_url->valuestring) {
        joyinside_log_err("Failed to get accesspoint url field");
        ret = -JOYINSIDE_ERR_FAIL;
        goto post_public_config_cb_end;
    }

    if (set_info_by_key(JOYINSIDE_KV_ACCESS_POINT_URL, 
            accesspoint_url->valuestring, strlen(accesspoint_url->valuestring)) != 0) {
        joyinside_log_err("Save the accesspont url to flash error.");
        ret = -JOYINSIDE_ERR_FAIL;
        goto post_public_config_cb_end;
    }  

    cJSON *cert_url_obj = cJSON_GetObjectItem(data, CERT_URL);
    if ( !cert_url_obj || !cJSON_IsString(cert_url_obj) ||
        !cert_url_obj->valuestring )  {
            joyinside_log_err("Failed to get cert url field");
        ret = -JOYINSIDE_ERR_FAIL;
        goto post_public_config_cb_end;
    }
    if (params) {
        char **dev_url = (char **)params;
        *dev_url = strdup(cert_url_obj->valuestring);
        joyinside_log_debug("Save the cert url: %s", *dev_url);
    }

    #if 0
    if ( cert_token_get()) {     

        if (request_dev_cert(cert_token_get(), cert_url_obj->valuestring) != JOYINSIDE_OK) {
            joyinside_log_err("Failed to request the dev cert");
            ret = -JOYINSIDE_ERR_FAIL;
            goto post_public_config_cb_end;
        } else {
            joyinside_log_info("Request dev cert success.");
            global_free_token();
            print_mem("Public config request end5.");
        }
    }
    #endif
    print_mem("Public config request end1.");

    ret = JOYINSIDE_OK;

post_public_config_cb_end:

    if (root)  
        cJSON_Delete(root);


    print_mem("Public config request end.");

    return ret;
}

#define CONFIG_POST_BODY "{\"configKeys\": [\"xiot.cert.obtain.url\",\"xiot.accesspoint.cert.url\"]}"

int request_public_config(char *url, char **devcert_url)
{
    int ret = JOYINSIDE_OK;
    char *_t_url = NULL;
    if (!url) {
        _t_url = heap_caps_malloc(URL_SIZE_MAX, MALLOC_CAP_SPIRAM);
        if (!_t_url) {
            joyinside_log_err("OOM at alloc(%d) buffer in request public config.", URL_SIZE_MAX);
        }
        if (get_info_by_key(JOYINSIDE_KV_CONFIG_REQUEST_URL, _t_url, URL_SIZE_MAX)  != JOYINSIDE_OK) {
            joyinside_log_warn("Get public configure url error.");
            ret = JOYINSIDE_ERR_FAIL;
            goto request_public_config_end;
        }
    }
    print_mem(">>>> color_default_request start ....");
    ret = color_default_request(url?url:_t_url, CONFIG_POST_BODY, public_config_process, (void *)devcert_url);
    joyinside_log_debug(">>>>>>>>>>>.333333");
    print_mem(">>>> color defualt ....");

request_public_config_end:
    if (_t_url) {
        heap_caps_free(_t_url);
    }

    return ret;
}


