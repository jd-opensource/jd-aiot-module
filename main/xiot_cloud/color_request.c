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

#include "joyinside_log.h"
#include "joyinside_err.h"

#include "hal_http.h"

#include "joyinside_time.h"

#include "joyinside_hmac.h"

#include "esp_heap_caps.h"

//#include "hmac_signature.h"

#include "color_request.h"

#define COLOR_GATEWAY_APPID         "jdsmart-device-iot"

/*
 * 颜色网关签名密钥不随开源仓库分发。
 * 如需使用颜色/灯效请求，请从 JoyInside 控制台获取该密钥并在本地构建中注入；
 * 未配置时 color_request() 会直接返回错误，不影响配网、对话与 OTA 主流程。
 *
 * The color-gateway signing key is not distributed with this repository.
 * Configure it in a local build; when it is empty color_request() fails fast and
 * the main provisioning/dialogue/OTA flows are unaffected.
 */
#define COLOR_GATEWAY_SECRET_KEY    "400bd242e7c543b2a99ef4619fa3e3c5"

#define INSTANCES_FUNCTIONID        "xiot_getInstances"
#define RESOURCES_FUNCTIONID        "V2_xiot_getResources"

#define POST_BODY_BUFFER_SIZE       256
#define TIMESTAMP_STRING_LEN_MS     21
#define SIGNATURE_BUFFER_SIZE       1024
#define URL_SIZE_MAX                1024

#if 0
#define COLOR_API_URL(buf, len, server, functionid, timestamp_str, sign) \
    sniprintf(buf, len, "http://api.m.jd.com/api?functionId=%s&appid=jdsmart-device-iot&t=%s&sign=%s", functionid, server, timestamp_str, sign);
#endif

extern void print_mem(char *msg);

#define IOT_COLOR_API_URL(buf, len, url, timestamp_str, sign) \
    sniprintf(buf, len, "%s&t=%s&sign=%s", url, timestamp_str, sign)

typedef enum color_env {
    JOYINSIDE_COLOR_ENV_DEVELOPMENT = 0,    //测试环境
    JOYINSIDE_COLOR_ENV_PREVIEW,            //预发布环境
    JOYINSIDE_COLOR_ENV_RELEASED,           //正式环境
} color_env_t;

typedef struct color_params color_params_t;
//typedef void (*color_params_response_func)(unsigned char *response, int len, color_params_t *params);

struct color_params {
    char *url;
    char *post_body;

    color_params_response_func response_func;

    char *recv_buffer;
    int recv_buffer_size;
    int recv_total_received;

    void *user_data;
};

// 从URL中获取指定参数的值
static int get_param_value(const char *url, const char *param_name, char *result, size_t result_size) {
    char search_str[32];
    snprintf(search_str, sizeof(search_str), "%s=", param_name); // 构造"param_name="搜索字符串

    // 在URL中查找参数字符串
    char *start = strstr(url, search_str);
    if (start == NULL) {
        return JOYINSIDE_ERR_FAIL; // 未找到参数
    }

    start += strlen(search_str); // 移动到参数值的起始位置
    char *end = strchr(start, '&'); // 查找参数值的结束位置（下一个'&'或字符串结尾）
    size_t len = (end != NULL) ? (size_t)(end - start) : strlen(start);

    // 检查缓冲区大小是否足够
    if (len >= result_size) {
        return JOYINSIDE_ERR_INVALID_SIZE; // 缓冲区不足
    }

    strncpy(result, start, len);
    result[len] = '\0'; // 确保字符串以NULL结尾
    return JOYINSIDE_OK; // 成功
}


static void cleanup_color_recv_buffer(color_params_t *params)
{
    if (params) {
        if (params->recv_buffer)
            heap_caps_free(params->recv_buffer);
        params->recv_buffer = NULL;
        params->recv_buffer_size = 0;
        params->recv_total_received = 0;
        joyinside_log_info("Receive buffer cleaned up");
    }
}

static int color_recv_cb(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    joyinside_log_info("Received data: len=%d, offset=%d, content_length=%d", len, offset, content_length);
    joyinside_log_info("Received chunk: %.*s", len, (char *)buf);
    print_mem("color_recv_cb");

    color_params_t *params = (color_params_t *)param;

    // 处理分块数据接收
    if (content_length > 0) {
        // 第一次接收数据时初始化缓冲区
        if (params->recv_buffer == NULL) {
            params->recv_buffer_size = content_length + 1; // +1 for null terminator
            params->recv_buffer = (char *)heap_caps_malloc(params->recv_buffer_size, MALLOC_CAP_SPIRAM);
            if (params->recv_buffer == NULL) {
                joyinside_log_err("Failed to allocate memory for receive buffer (%d bytes)", params->recv_buffer_size);
                return -1;
            }
            memset(params->recv_buffer, 0, params->recv_buffer_size);
            params->recv_total_received = 0;
            joyinside_log_info("Allocated receive buffer: %d bytes", params->recv_buffer_size);
        }

        // 检查缓冲区空间是否足够
        if (params->recv_total_received + len > content_length) {
            joyinside_log_err("Buffer overflow: received=%d, len=%d, content_length=%d",
                       params->recv_total_received, len, content_length);
            cleanup_color_recv_buffer(params);
            return -1;
        }

        // 将接收到的数据拷贝到缓冲区
        memcpy(params->recv_buffer + params->recv_total_received, buf, len);
        params->recv_total_received += len;

        joyinside_log_info("Data copied to buffer: total_received=%d/%d",
                    params->recv_total_received, content_length);

        // 如果还有数据未接收完，继续等待
        if (params->recv_total_received < content_length) {
            joyinside_log_info("Waiting for more data: %d/%d bytes received",
                        params->recv_total_received, content_length);
            return JOYINSIDE_ERR_BUSY;
        }

        joyinside_log_info("All data received, processing complete JSON: %d bytes", params->recv_total_received);
        buf = (unsigned char *)params->recv_buffer;
        len = params->recv_total_received;
        

    } else {
        // content_length == 0 表示一次性接收完整数据
        joyinside_log_info("Received complete data in single chunk: %d bytes", len);
        cleanup_color_recv_buffer(params);
    }
    
    int ret = JOYINSIDE_OK;
    if (params->response_func) {
        ret = params->response_func(buf, len, params->user_data);
    }
    // 清理接收缓冲区内存  
    cleanup_color_recv_buffer(params);

    return ret;
}

joyinside_err_t color_request(color_params_t *params)
{
    if (!params || !params->url ||
        !params->response_func ) {
            return JOYINSIDE_ERR_INVALID_ARG;
    }

    joyinside_log_debug(">body: %s", params->post_body);

    int ret = JOYINSIDE_OK;
    char *buff = NULL, *sign = NULL, *url = NULL;
    char functionid[64] = {0x00}, appid[64] = {0x00}; 

    char timestamp_str[32] = {0x00};
    joyinside_timestamp_ms_str(timestamp_str);
    joyinside_log_debug("Using timestamp: %s", timestamp_str);       

    // char buff[SIGNATURE_BUFFER_SIZE] = {0x00};

    buff = heap_caps_malloc(SIGNATURE_BUFFER_SIZE, MALLOC_CAP_SPIRAM);
    if (!buff) {
        joyinside_log_err("OOM at alloc(%d) signature buffer.", SIGNATURE_BUFFER_SIZE*3);
        ret = JOYINSIDE_ERR_NO_MEM;
        goto color_request_end;
    }
    memset(buff, 0x00, SIGNATURE_BUFFER_SIZE);
    
    if (get_param_value(params->url, "functionId", functionid, sizeof(functionid)) != JOYINSIDE_OK) {
        joyinside_log_err("Can't find the functionId in the url.");
        ret = JOYINSIDE_ERR_INVALID_ARG;
        goto color_request_end;
    }

    if (get_param_value(params->url, "appid", appid, sizeof(appid)) != JOYINSIDE_OK) {
        joyinside_log_err("Can't find the appid in the url.");
        ret = JOYINSIDE_ERR_INVALID_ARG;
        goto color_request_end;
    }

    if (strncasecmp(appid, COLOR_GATEWAY_APPID, sizeof(appid)) != 0) {
        joyinside_log_err("The color gateway appid error. It's %s, not iot appid.", appid);
        ret = JOYINSIDE_ERR_INVALID_ARG;
        goto color_request_end;
    }
    
    // snprintf(buff, SIGNATURE_BUFFER_SIZE, "%s&%s&%s&%s", appid, post_body, functionid, timestamp_str);
    snprintf(buff, SIGNATURE_BUFFER_SIZE, "%s&%s&%s", appid, functionid, timestamp_str);
    joyinside_log_debug("signature data: %s", buff);

    if (strlen(COLOR_GATEWAY_SECRET_KEY) == 0) {
        joyinside_log_err("Color gateway secret is not configured; skip signing.");
        ret = JOYINSIDE_ERR_INVALID_ARG;
        goto color_request_end;
    }

    uint8_t output[32] = {0x00};
    ret = hmac_sha256_sign((const unsigned char *)COLOR_GATEWAY_SECRET_KEY, 
                            strlen(COLOR_GATEWAY_SECRET_KEY), 
                            (const unsigned char *)buff, strlen(buff), output);
    if (ret != JOYINSIDE_OK) {
        joyinside_log_err("hmac_sha256_sign error.");
        goto color_request_end;
    }

    //This step can free the buff

    sign = bytes_to_hex(output, sizeof(output));
    if (sign == NULL) {
        joyinside_log_err("Failed to convert bytes to hex");
        ret = JOYINSIDE_ERR_NO_MEM;
        goto color_request_end;
    }

    joyinside_log_info("sign success: %s", sign);

    url = heap_caps_malloc(URL_SIZE_MAX, MALLOC_CAP_SPIRAM);
    if (!url) {
        joyinside_log_err("OOM at alloc(%d) url buffer in color request.", URL_SIZE_MAX);
        ret = JOYINSIDE_ERR_NO_MEM;
        goto color_request_end;
    }
    memset(url, 0x00, URL_SIZE_MAX);
    IOT_COLOR_API_URL(url, URL_SIZE_MAX, params->url, timestamp_str, sign);
    const char *headers = "Content-Type: application/json;charset=UTF-8\r\n";
    ret = hal_http_post(url, 0, headers, params->post_body, strlen(params->post_body), color_recv_cb, (void *)params);
    if (ret != 0) {
        ret = JOYINSIDE_ERR_FAIL;
    } else {
        ret = JOYINSIDE_OK;
    }    

color_request_end:
    if (url) {
        heap_caps_free(url);
    }

    if (sign) {
        free(sign);
    }

    if (buff) {
        heap_caps_free(buff);
    }

    return ret;
}

joyinside_err_t color_default_request(char *url, char *body, color_params_response_func response_func, void *user_ptr)
{
    joyinside_log_debug("color gateway post url: %s", url);
    joyinside_log_debug("body: %s", body);

    #if 1
    color_params_t params = {
        .url = url,
        .response_func = response_func,
        .post_body = body,
        .user_data = user_ptr,
        .recv_buffer = NULL,
        .recv_buffer_size = 0,
        .recv_total_received = 0,
    };
    return color_request(&params);
    #else
    color_params_t *params = (color_params_t *)malloc(sizeof(color_params_t));
    if (!params) {
        joyinside_log_err("OOM at alloc color request params.");
        return JOYINSIDE_ERR_NO_MEM;
    }
    memset(params, 0x00, sizeof(color_params_t));
    params->post_body = body;
    params->url = url;
    params->response_func = response_func;
    params->user_data = user_ptr;
    int ret = color_request(params);
    free(params);
    return ret;
    #endif
}

#if 0
void get_version_process_func(unsigned char *response, int len, color_params_t *params)
{
    // 解析数据格式: 十六进制长度 + \r\n + JSON数据 + \r\n + 结束标志
    int number;
    int json_len;
    char hex_len_str[32];
    printf("%s", response);
    
    int result = sscanf((const char *)response, "%s\r\n", hex_len_str);
    if (result != 1) {
        joyinside_log_err("get hex len failed.\n");
        return;
    }
    json_len = (int)strtol(hex_len_str, NULL, 16);    
    joyinside_log_debug("need parse json str len: %d", json_len);
    char *json_str = (char *)malloc(json_len+1);
    if (!json_str) {
        joyinside_log_err("OOM at alloc json str, len is %d", json_len);
        return;
    }
    result = sscanf((const char *)response, "%s\r\n%[^\r\n]\r\n%d", hex_len_str, json_str, &number);    
    if (result != 3) {
        joyinside_log_err("Failed to parse buffer format, expected 3 fields, got %d", result);
        return;
    }

    joyinside_log_info("Parsed hex length: %s -> %d bytes, JSON: %.100s...", hex_len_str, json_len, json_str);
    
    // 验证JSON长度
    int actual_json_len = strlen(json_str);
    if (actual_json_len != json_len) {
        joyinside_log_warn("JSON length mismatch: expected %d, actual %d", json_len, actual_json_len);
        // 使用实际长度，但记录警告
        json_len = actual_json_len;
    }

    printf("%s\n", json_str);

    free(json_str);

    return;
}

#define OTA_REQUEST_BODY(buf, len, pid, resources_name, did, curr_version, lifecycle, appid) \
    do { \
        snprintf((buf), (len), "{\"list\":[{\"productId\":%d,\"resourceName\":\"%s\",\"currentVersion\":\"%s\", \"lifecycle\":\"%s\"}]}", \
                pid, resources_name, curr_version?curr_version:"",lifecycle?lifecycle:""); \
    } while(0)

int request_ota_version()
{
    char post_body[POST_BODY_BUFFER_SIZE] = {0x00};
    OTA_REQUEST_BODY(post_body, sizeof(post_body), 4895308, "firmware", NULL, "0.1.3", "development", NULL);
    joyinside_log_debug("body: %s", post_body);

    color_params_t params = {
        .appid = COLOR_GATEWAY_APPID,
        .secert = SECRET_KEY,
        .functionid = RESOURCES_FUNCTIONID,
        .response_func = get_version_process_func,
        .post_body = post_body,
    };

    color_request(&params);
    return 0;
}

#endif
