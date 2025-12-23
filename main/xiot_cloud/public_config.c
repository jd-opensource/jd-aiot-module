#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include <stdint.h>
#include "cJSON.h"
#include "mbedtls/md.h"

#include "joyinside_http.h"
#include "dev_info.h"
#include "joyinside_log.h"
#include "joyinside_kv.h"

#include "joyinside_event.h"
#include "joyinside_time.h"
#include "state.h"

#include "joyinside_err.h"
#include "color_request.h"

#include <esp_heap_caps.h>

#define COLOR_API_URL(buf, len, server, timestamp_str, sign) \
    snprintf(buf, len, "%s&t=%s&sign=%s", server, timestamp_str, sign);


#define IOT_COLOR_GATEWAY_SECRET_KEY              "400bd242e7c543b2a99ef4619fa3e3c5"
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

static int request_cert_process(unsigned char *response, int len, void *params)
{
    int number;
    int json_len;
    char hex_len_str[16];
    cJSON *root = NULL;
    int ret = JOYINSIDE_ERR_OK;
    
    char *json_str = heap_caps_malloc(len, MALLOC_CAP_SPIRAM);
    if (!json_str) {
        joyinside_log_err("Failed to allocate memory for JSON string");
        ret = -JOYINSIDE_ERR_NO_MEM;
        goto request_cert_process_end;
    }
    // 解析数据格式: 十六进制长度 + \r\n + JSON数据 + \r\n + 结束标志
    int result = sscanf((const char *)response, "%15s\r\n%2047[^\r\n]\r\n%d", hex_len_str, json_str, &number);
    if (result != 3) {
        joyinside_log_err("Failed to parse buffer format, expected 3 fields, got %d", result);
        ret = -JOYINSIDE_ERR_FAIL;
        goto request_cert_process_end;
    }
    
    // 将十六进制长度转换为十进制
    json_len = (int)strtol(hex_len_str, NULL, 16);
    joyinside_log_debug("Parsed hex length: %s -> %d bytes, JSON: %.100s...", hex_len_str, json_len, json_str);
    
    // 验证JSON长度
    int actual_json_len = strlen(json_str);
    if (actual_json_len != json_len) {
        joyinside_log_warn("JSON length mismatch: expected %d, actual %d", json_len, actual_json_len);
        // 使用实际长度，但记录警告
        json_len = actual_json_len;
    }

    // 解析JSON数据
    root = cJSON_ParseWithLengthOpts(json_str, json_len, NULL, 0);
    if (root == NULL || !cJSON_IsObject(root)) {
        joyinside_log_err("Failed to parse JSON");
        ret = -JOYINSIDE_ERR_FAIL;
        goto request_cert_process_end;
    }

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

    if (set_info_by_key(JOYINSIDE_KV_DEV_DID, did->valuestring, strlen(did->valuestring)) != JOYINSIDE_OK) {
        joyinside_log_err("Failed to save did field");
        ret = -JOYINSIDE_ERR_FAIL;
        goto request_cert_process_end;
    }

    if (set_info_by_key(JOYINSIDE_KV_DEV_CERT, device_cert->valuestring, strlen(device_cert->valuestring)) != JOYINSIDE_OK) {
        joyinside_log_err("Failed to save cert field");
        ret = -JOYINSIDE_ERR_FAIL;
        goto request_cert_process_end;
    }

    if (set_info_by_key(JOYINSIDE_KV_DEV_PRIVATE_KEY, private_key->valuestring, strlen(private_key->valuestring)) != JOYINSIDE_OK) {
        joyinside_log_err("Failed to save cert field");
        ret = -JOYINSIDE_ERR_FAIL;
        goto request_cert_process_end;
    }
   
    joyinside_log_info("Certificate retrieval completed successfully");
    ret = JOYINSIDE_OK;

request_cert_process_end:
    
    if (root)
        cJSON_Delete(root);
    
    if (json_str) {
        heap_caps_free(json_str);
    }

    return ret;
}


static int public_config_process(unsigned char *response, int len, void *params)
{
    int number;
    int json_len;
    char hex_len_str[16];
    int ret = JOYINSIDE_OK;
    cJSON *root = NULL;
    char *json_str = NULL, *cert = NULL;
    
    json_str = heap_caps_malloc(len, MALLOC_CAP_SPIRAM);
    if (json_str == NULL) {
        joyinside_log_err("Failed to allocate memory for JSON string");
        ret = -JOYINSIDE_ERR_NO_MEM;
        goto post_public_config_cb_end;
    }
    memset(json_str, 0x00, len);

    // 解析数据格式: 十六进制长度 + \r\n + JSON数据 + \r\n + 结束标志
    int result = sscanf((const char *)response, "%15s\r\n%2047[^\r\n]\r\n%d", hex_len_str, json_str, &number);
    
    if (result != 3) {
        joyinside_log_err("Failed to parse buffer format, expected 3 fields, got %d", result);
        ret = -JOYINSIDE_ERR_FAIL;
        goto post_public_config_cb_end;
    }
    
    // 将十六进制长度转换为十进制
    json_len = (int)strtol(hex_len_str, NULL, 16);
    joyinside_log_debug("Parsed hex length: %s -> %d bytes, JSON: %.100s...", hex_len_str, json_len, json_str);

    int actual_json_len = strlen(json_str);
    if (actual_json_len != json_len) {
        joyinside_log_warn("JSON length mismatch: expected %d, actual %d", json_len, actual_json_len);
        json_len = actual_json_len;
    }

    root = cJSON_ParseWithLengthOpts(json_str, json_len, NULL, 0);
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
    
    if (params) {
        char *token = (char *)params;

        cert = (char *)heap_caps_malloc(CERT_SIZE_MAX, MALLOC_CAP_SPIRAM);
        if (!cert) {
            joyinside_log_err("OOM at alloc(%d) cert buffer in request public configure process callback.", CERT_SIZE_MAX);
            ret = -JOYINSIDE_ERR_NO_MEM;
            goto post_public_config_cb_end;
        }

        if (get_info_by_key(JOYINSIDE_KV_DEV_CERT, cert, CERT_SIZE_MAX) != JOYINSIDE_OK) {
            cJSON *cert_url = cJSON_GetObjectItem(data, CERT_URL);
            if ( !cert_url || !cJSON_IsString(cert_url) || !cert_url->valuestring ) {
                joyinside_log_err("Failed to get cert url field");
                ret = -JOYINSIDE_ERR_FAIL;
                goto post_public_config_cb_end;
            }

            //请求设备证书
            memset(cert, 0x00, CERT_SIZE_MAX);
            //char post_body[POST_BODY_BUFFER_SIZE] = {0};
            CERT_POST_BODY(cert, CERT_SIZE_MAX, token);
            ret = color_default_request(cert_url->valuestring, cert, request_cert_process, NULL);
            if (ret != JOYINSIDE_OK) {
                ret = -JOYINSIDE_ERR_FAIL;
            }

            goto post_public_config_cb_end;
        } 
    }
  
    ret = JOYINSIDE_ERR_OK;

post_public_config_cb_end:

    if (root)  
        cJSON_Delete(root);

    if (cert)
        heap_caps_free(cert);

    if (json_str) 
        heap_caps_free(json_str);

    return ret;
}

#define CONFIG_POST_BODY "{\"configKeys\": [\"xiot.cert.obtain.url\",\"xiot.accesspoint.cert.url\"]}"

int request_public_config(char *url, char *token)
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
    ret = color_default_request(url?url:_t_url, CONFIG_POST_BODY, public_config_process, (void *)token);


request_public_config_end:
    if (_t_url) {
        heap_caps_free(_t_url);
    }

    return ret;
}


