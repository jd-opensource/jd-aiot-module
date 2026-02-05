#include <string.h>
#include "mbedtls/md.h"

#include "hal_log.h"
#include "evloop.h"
#include "hal_http.h"

// #include "global.h"
#include "event_definitions.h"
#include "dev_info.h"
#include "hal_time.h"

#include "color_request.h"


#define COLOR_GATEWAY_SECRET_KEY    "400bd242e7c543b2a99ef4619fa3e3c5"
#define COLOR_GATEWAY_APPID         "jdsmart-device-iot"

#define TIMESTAMP_STRING_LEN_MS     21
#define HEADERS_SIZE_MAX            128
#define URL_SIZE_MAX                1024
#define HTTP_RECV_BUFFER_SIZE       2048

#define SIGNATURE_BUFFER_SIZE       1024
#define HMAC_OUTPUT_SIZE            32

#define HTTP_AUTH_URL_MAX_SIZE      129

esp_err_t hmac_sha256_sign(const unsigned char *key, size_t key_len, const unsigned char *data, size_t data_len, uint8_t *output)
{
    mbedtls_md_context_t ctx;
    mbedtls_md_init(&ctx);
    const mbedtls_md_info_t *md_info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (md_info == NULL) {
        hal_log_err("Failed to get MD info for SHA256");
        return ESP_ERR_INVALID_ARG;
    }

    mbedtls_md_setup(&ctx, md_info, 1);
    int ret = mbedtls_md_hmac_starts(&ctx, key, key_len);
    if (ret != 0) {
        hal_log_err("HMAC start failed with error code: %d", ret);
        mbedtls_md_free(&ctx);
        return ESP_FAIL;
    }

    ret = mbedtls_md_hmac_update(&ctx, data, data_len);
    if (ret != 0) {
        hal_log_err("HMAC update failed with error code: %d", ret);
        mbedtls_md_free(&ctx);
        return ESP_FAIL;
    }

    ret = mbedtls_md_hmac_finish(&ctx, output);
    if (ret != 0) {
        hal_log_err("HMAC finish failed with error code: %d", ret);
        mbedtls_md_free(&ctx);
        return ESP_FAIL;
    }

    mbedtls_md_free(&ctx);
    return ESP_OK;
}

esp_err_t hmac_md5_sign(const unsigned char *key, size_t key_len, const unsigned char *data, size_t data_len, uint8_t *output)
{
    mbedtls_md_context_t ctx;
    mbedtls_md_init(&ctx);
    const mbedtls_md_info_t *md_info = mbedtls_md_info_from_type(MBEDTLS_MD_MD5);
    if (md_info == NULL) {
        hal_log_err("Failed to get MD info for SHA256");
        return ESP_ERR_INVALID_ARG;
    }

    mbedtls_md_setup(&ctx, md_info, 1);
    int ret = mbedtls_md_hmac_starts(&ctx, key, key_len);
    if (ret != 0) {
        hal_log_err("HMAC start failed with error code: %d", ret);
        mbedtls_md_free(&ctx);
        return ESP_FAIL;
    }

    ret = mbedtls_md_hmac_update(&ctx, data, data_len);
    if (ret != 0) {
        hal_log_err("HMAC update failed with error code: %d", ret);
        mbedtls_md_free(&ctx);
        return ESP_FAIL;
    }

    ret = mbedtls_md_hmac_finish(&ctx, output);
    if (ret != 0) {
        hal_log_err("HMAC finish failed with error code: %d", ret);
        mbedtls_md_free(&ctx);
        return ESP_FAIL;
    }

    mbedtls_md_free(&ctx);
    return ESP_OK;
}

char* bytes_to_hex(const uint8_t* bytes, int length) 
{
    if(!bytes || length <= 0) return NULL;
    
    const char* hex_chars = "0123456789abcdef";
    char* hex_string = malloc(length * 2 + 1);
    
    if(!hex_string) return NULL;
    
    for(int i = 0; i < length; i++) {
        hex_string[i * 2] = hex_chars[(bytes[i] >> 4) & 0x0F];
        hex_string[i * 2 + 1] = hex_chars[bytes[i] & 0x0F];
    }
    hex_string[length * 2] = '\0';
    
    return hex_string;
}

#include "hal_err.h"

struct color_params {
    char *url;
    char *post_body;
    char *header;

    color_params_response_func response_func;

    char *recv_buffer;
    int recv_buffer_size;
    int recv_total_received;

    void *user_data;
};
typedef struct color_params color_params_t;

static int get_param_value(const char *url, const char *param_name, char *result, size_t result_size) {
    char search_str[32];
    snprintf(search_str, sizeof(search_str), "%s=", param_name); // 构造"param_name="搜索字符串

    // 在URL中查找参数字符串
    char *start = strstr(url, search_str);
    if (start == NULL) {
        return HAL_ERR_FAIL; // 未找到参数
    }

    start += strlen(search_str); // 移动到参数值的起始位置
    char *end = strchr(start, '&'); // 查找参数值的结束位置（下一个'&'或字符串结尾）
    size_t len = (end != NULL) ? (size_t)(end - start) : strlen(start);

    // 检查缓冲区大小是否足够
    if (len >= result_size) {
        return HAL_ERR_INVALID_SIZE; // 缓冲区不足
    }

    strncpy(result, start, len);
    result[len] = '\0'; // 确保字符串以NULL结尾
    return HAL_OK; // 成功
}

static void cleanup_color_recv_buffer(color_params_t *params)
{
    if (params) {
        if (params->recv_buffer)
            free(params->recv_buffer);
        params->recv_buffer = NULL;
        params->recv_buffer_size = 0;
        params->recv_total_received = 0;
        hal_log_info("Receive buffer cleaned up");
    }
}

static int color_recv_cb(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    hal_log_info("Received data: len=%d, offset=%d, content_length=%d", len, offset, content_length);
    hal_log_info("Received chunk: %.*s", len, (char *)buf);
    // print_mem("color_recv_cb");

    color_params_t *params = (color_params_t *)param;

    // 处理分块数据接收
    if (content_length > 0) {
        // 第一次接收数据时初始化缓冲区
        if (params->recv_buffer == NULL) {
            params->recv_buffer_size = content_length + 1; // +1 for null terminator
            params->recv_buffer = (char *)malloc(params->recv_buffer_size);
            if (params->recv_buffer == NULL) {
                hal_log_err("Failed to allocate memory for receive buffer (%d bytes)", params->recv_buffer_size);
                return -1;
            }
            memset(params->recv_buffer, 0, params->recv_buffer_size);
            params->recv_total_received = 0;
            hal_log_info("Allocated receive buffer: %d bytes", params->recv_buffer_size);
        }

        // 检查缓冲区空间是否足够
        if (params->recv_total_received + len > content_length) {
            hal_log_err("Buffer overflow: received=%d, len=%d, content_length=%d",
                       params->recv_total_received, len, content_length);
            cleanup_color_recv_buffer(params);
            return -1;
        }

        // 将接收到的数据拷贝到缓冲区
        memcpy(params->recv_buffer + params->recv_total_received, buf, len);
        params->recv_total_received += len;

        hal_log_info("Data copied to buffer: total_received=%d/%d",
                    params->recv_total_received, content_length);

        // 如果还有数据未接收完，继续等待
        if (params->recv_total_received < content_length) {
            hal_log_info("Waiting for more data: %d/%d bytes received",
                        params->recv_total_received, content_length);
            return HAL_ERR_BUSY;
        }

        hal_log_info("All data received, processing complete JSON: %d bytes", params->recv_total_received);
        buf = (unsigned char *)params->recv_buffer;
        len = params->recv_total_received;
        

    } else {
        // content_length == 0 表示一次性接收完整数据
        hal_log_info("Received complete data in single chunk: %d bytes", len);
        cleanup_color_recv_buffer(params);
    }
    
    int ret = HAL_OK;
    if (params->response_func) {
        ret = params->response_func(buf, len, params->user_data);
    }
    // 清理接收缓冲区内存  
    cleanup_color_recv_buffer(params);

    return ret;
}

hal_err_t color_request(color_params_t *params)
{
    if (!params || !params->url ||
        !params->response_func ) {
            return HAL_ERR_INVALID_ARG;
    }

    // hal_log_debug(">body: %s", params->post_body);

    int ret = HAL_OK;
    char *buff = NULL, *sign = NULL, *url = NULL;
    char functionid[64] = {0x00}, appid[64] = {0x00}; 

    char timestamp_str[32] = {0x00};
    hal_timestamp_ms_str(timestamp_str);
    hal_log_debug("Using timestamp: %s", timestamp_str);       

    buff = malloc(SIGNATURE_BUFFER_SIZE);
    if (!buff) {
        hal_log_err("OOM at alloc(%d) signature buffer.", SIGNATURE_BUFFER_SIZE);
        ret = HAL_ERR_NO_MEM;
        goto color_request_end;
    }
    memset(buff, 0x00, SIGNATURE_BUFFER_SIZE);
    
    if (get_param_value(params->url, "functionId", functionid, sizeof(functionid)) != HAL_OK) {
        hal_log_err("Can't find the functionId in the url.");
        ret = HAL_ERR_INVALID_ARG;
        goto color_request_end;
    }

    if (get_param_value(params->url, "appid", appid, sizeof(appid)) != HAL_OK) {
        hal_log_err("Can't find the appid in the url.");
        ret = HAL_ERR_INVALID_ARG;
        goto color_request_end;
    }

    if (strncasecmp(appid, COLOR_GATEWAY_APPID, sizeof(appid)) != 0) {
        hal_log_err("The color gateway appid error. It's %s, not iot appid.", appid);
        ret = HAL_ERR_INVALID_ARG;
        goto color_request_end;
    }
    
    snprintf(buff, SIGNATURE_BUFFER_SIZE, "%s&%s&%s", appid, functionid, timestamp_str);
    hal_log_debug("signature data: %s", buff);

    uint8_t output[32] = {0x00};
    ret = hmac_sha256_sign((const unsigned char *)COLOR_GATEWAY_SECRET_KEY, 
                            strlen(COLOR_GATEWAY_SECRET_KEY), 
                            (const unsigned char *)buff, strlen(buff), output);
    if (ret != HAL_OK) {
        hal_log_err("hmac_sha256_sign error.");
        goto color_request_end;
    }

    //This step can free the buff

    sign = bytes_to_hex(output, sizeof(output));
    if (sign == NULL) {
        hal_log_err("Failed to convert bytes to hex");
        ret = HAL_ERR_NO_MEM;
        goto color_request_end;
    }

    hal_log_info("sign success: %s", sign);

    url = malloc(URL_SIZE_MAX);
    if (!url) {
        hal_log_err("OOM at alloc(%d) url buffer in color request.", URL_SIZE_MAX);
        ret = HAL_ERR_NO_MEM;
        goto color_request_end;
    }
    memset(url, 0x00, URL_SIZE_MAX);
    COLOR_API_URL(url, URL_SIZE_MAX, params->url, timestamp_str, sign);
    const char *headers = "Content-Type: application/json;charset=UTF-8\r\n";
    ret = hal_http_post(url, 0, params->header?params->header:headers, params->post_body, params->post_body?strlen(params->post_body):0, color_recv_cb, (void *)params);
    if (ret != 0) {
        ret = HAL_ERR_FAIL;
    } else {
        ret = HAL_OK;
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

esp_err_t color_default_request(char *url, char *body, char *header, color_params_response_func response_func, void *user_ptr)
{
    hal_log_debug("color gateway post url: %s", url);
    // hal_log_debug("body: %s", body);

    color_params_t params = {
        .url = url,
        .response_func = response_func,
        .post_body = body,
        .header = header,
        .user_data = user_ptr,
        .recv_buffer = NULL,
        .recv_buffer_size = 0,
        .recv_total_received = 0,
    };

    return color_request(&params);

}