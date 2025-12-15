#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "joyinside_log.h"
#include "joyinside_err.h"
#include "joyinside_http.h"

#include "joyinside_time.h"

#include "joyinside_hmac.h"

//#include "hmac_signature.h"

#define COLOR_GATEWAY_APPID         "jdsmart-device-iot"
#define SECRET_KEY                  "400bd242e7c543b2a99ef4619fa3e3c5"

#define INSTANCES_FUNCTIONID        "xiot_getInstances"

#define RESOURCES_FUNCTIONID        "V2_xiot_getResources"

#define POST_BODY_BUFFER_SIZE       256
#define TIMESTAMP_STRING_LEN_MS     21
#define SIGNATURE_BUFFER_SIZE       1024

#define COLOR_API_URL(buf, len, server, timestamp_str, sign) \
    sniprintf(buf, len, "%s&t=%s&sign=%s", server, timestamp_str, sign);

#if 0 
#define RESOURCES_BODY(buf, len, pid, resources_name, did, curr_version, lifecycle, appid) \
    do { \
        snprintf((buf), (len), "{\"productID\":%d,\"resourceName\":\"%s\",\"did\":\"%s\",\"currentVersion\":\"%s\", \"lifecycle\":\"%s\",\"appId\":\"%s\"}", \
                pid, resources_name, did?did:"", curr_version?curr_version:"",lifecycle?lifecycle:"",appid?appid:""); \
    } while(0)
#endif
#define RESOURCES_BODY(buf, len, pid, resources_name, did, curr_version, lifecycle, appid) \
    do { \
        snprintf((buf), (len), "{\"list\":[{\"productId\":%d,\"resourceName\":\"%s\",\"currentVersion\":\"%s\", \"lifecycle\":\"%s\"}]}", \
                pid, resources_name, curr_version?curr_version:"",lifecycle?lifecycle:""); \
    } while(0)

typedef enum color_env {
    JOYINSIDE_COLOR_ENV_DEVELOPMENT = 0,    //测试环境
    JOYINSIDE_COLOR_ENV_PREVIEW,            //预发布环境
    JOYINSIDE_COLOR_ENV_RELEASED,           //正式环境
} color_env_t;

typedef struct color_params color_params_t;
typedef void (*color_params_response_func)(unsigned char *response, int len, color_params_t *params);

struct color_params {
    char *appid;
    char *secert;
    char *functionid;
    char *post_body;
    color_env_t env;
    color_params_response_func response_func;

    char *recv_buffer;
    int recv_buffer_size;
    int recv_total_received;

    void *user_data;
};

static void cleanup_color_recv_buffer(color_params_t *params)
{
    if (params->recv_buffer != NULL) {
        free(params->recv_buffer);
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

    color_params_t *params = (color_params_t *)param;

    // 处理分块数据接收
    if (content_length > 0) {
        // 第一次接收数据时初始化缓冲区
        if (params->recv_buffer == NULL) {
            params->recv_buffer_size = content_length + 1; // +1 for null terminator
            params->recv_buffer = (char *)malloc(params->recv_buffer_size);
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
            return 0;
        }

        joyinside_log_info("All data received, processing complete JSON: %d bytes", params->recv_total_received);
        buf = (unsigned char *)params->recv_buffer;
        len = params->recv_total_received;
        

    } else {
        // content_length == 0 表示一次性接收完整数据
        joyinside_log_info("Received complete data in single chunk: %d bytes", len);
        cleanup_color_recv_buffer(params);
    }
    if (params->response_func) {
        params->response_func(buf, len, params->user_data);
    }
    // 清理接收缓冲区内存  
    cleanup_color_recv_buffer(params);
    return 0;
}

joyinside_err_t color_request(color_params_t *params)
{
    if (!params || !params->appid || !params->secert || 
        params->env < JOYINSIDE_COLOR_ENV_DEVELOPMENT || 
        params->env > JOYINSIDE_COLOR_ENV_RELEASED ||
        !params->response_func ) {
            return JOYINSIDE_ERR_INVALID_ARG;
    }
    //const char *appid = COLOR_GATEWAY_APPID;
    //const char *functionid = RESOURCES_FUNCTIONID;

    //char post_body[POST_BODY_BUFFER_SIZE] = {0x00};
    //RESOURCES_BODY(post_body, sizeof(post_body), pid, "firmware", NULL, "0.1.3", "development", NULL);
    joyinside_log_debug("body: %s", params->post_body);

    char timestamp_str[32] = {0x00};
    joyinside_timestamp_ms_str(timestamp_str);

    #if 0
    uint64_t timestamp = joyinside_get_timestamp_ms();
    char timestamp_str[TIMESTAMP_STRING_LEN_MS] = {0x00};
    snprintf(timestamp_str, sizeof(timestamp_str)-1, "%llu", (unsigned long long)timestamp);
    #endif

    joyinside_log_info("Using timestamp: %s", timestamp_str);

    // char buff[SIGNATURE_BUFFER_SIZE] = {0x00};
    char *buff = calloc(1, SIGNATURE_BUFFER_SIZE);
    if (!buff) {
        return JOYINSIDE_ERR_NO_MEM;
    }
    // snprintf(buff, SIGNATURE_BUFFER_SIZE, "%s&%s&%s&%s", appid, post_body, functionid, timestamp_str);
    snprintf(buff, SIGNATURE_BUFFER_SIZE, "%s&%s&%s", params->appid, params->functionid, timestamp_str);
    joyinside_log_err("buff:%s", buff);

    uint8_t output[32];
    joyinside_err_t err = hmac_sha256_sign((const unsigned char *)params->secert, strlen(params->secert), (const unsigned char *)buff, strlen(buff), output);
    if (err != JOYINSIDE_OK) {
        joyinside_log_err("HMAC sign failed, error code: %d", err);
        return err;
    }
    free(buff);

    char *sign = bytes_to_hex(output, sizeof(output));
    if (sign == NULL) {
        joyinside_log_err("Failed to convert bytes to hex");
        return JOYINSIDE_ERR_NO_MEM;
    }

#define COLOR_GATEWAY_URL "http://api.m.jd.com/api?functionId=V2_xiot_getResources&appid=jdsmart-device-iot&"

    joyinside_log_info("sign success: %s", sign);

#define URL_SIZE_MAX                1024
    char *url = malloc(URL_SIZE_MAX);
    if (!url) {
        free(sign);
        return JOYINSIDE_ERR_NO_MEM;
    }
    COLOR_API_URL(url, URL_SIZE_MAX, COLOR_GATEWAY_URL, timestamp_str, sign);
    free(sign);
    const char *headers = "Content-Type: application/json;charset=UTF-8\r\n";
    joyinside_http_post(url, 0, headers, params->post_body, strlen(params->post_body), color_recv_cb, (void *)params);
    free(url);

    return JOYINSIDE_OK;
}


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

int request_ota_version()
{
    char post_body[POST_BODY_BUFFER_SIZE] = {0x00};
    RESOURCES_BODY(post_body, sizeof(post_body), 4895308, "firmware", NULL, "0.1.3", "development", NULL);
    joyinside_log_debug("body: %s", post_body);

    color_params_t params = {
        .appid = COLOR_GATEWAY_APPID,
        .secert = SECRET_KEY,
        .functionid = RESOURCES_FUNCTIONID,
        .response_func = get_version_process_func,
        .post_body = post_body,
    };
    //color_request(4895308);
    color_request(&params);
    return 0;
}
