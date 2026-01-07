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

#include "dev_info.h"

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

extern void print_mem(char *msg);

static int request_cert_process(unsigned char *response, int len, void *params)
{
    print_mem("request_cert_process 1");
    int number;
    int json_len;
    char hex_len_str[16] = {0x00};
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
    joyinside_log_debug("Parsed hex length: %s -> %d bytes, JSON: %.30s...", hex_len_str, json_len, json_str);
    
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
    if (global_set_did(did->valuestring) != JOYINSIDE_OK) {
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
    
    if (json_str) {
        heap_caps_free(json_str);
    }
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
    int number;
    int json_len;
    char hex_len_str[16];
    int ret = JOYINSIDE_OK;
    cJSON *root = NULL;
    char *json_str = NULL;
    
    joyinside_log_debug("public_config_process buf len %d", len);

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
    if ( global_get_cert_token()) {     

        if (request_dev_cert(global_get_cert_token(), cert_url_obj->valuestring) != JOYINSIDE_OK) {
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

    if (json_str) 
        heap_caps_free(json_str);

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


