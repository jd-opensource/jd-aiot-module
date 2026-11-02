/*
 * iot_color.h — xiot 的京东“color gateway”签名 HTTP POST 辅助接口。
 * 为 color gateway 端点追加时间戳和 HMAC-SHA256 签名，
 * 并将响应正文交给调用方回调处理。
 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

    /**
     * @brief 处理 color gateway 的响应数据。
     * @param[in] response 当前响应数据缓冲区。
     * @param[in] len 当前响应数据长度。
     * @param[in] user_data 调用请求时传入的不透明用户数据。
     * @return 由调用方定义；底层 HTTP 接收流程不使用该返回值。
     */
    typedef int (*iot_color_resp_func_t)(unsigned char *response, int len, void *user_data);

    /**
     * @brief 向京东 color gateway URL 发起签名 POST 请求。
     * @param[in] url 端点 URL，查询参数必须包含 functionId= 和 appid=。
     * @param[in] body JSON 请求正文。
     * @param[in] resp 接收重组响应正文的回调。
     * @param[in] user 传给 resp 的不透明指针。
     * @return HTTP 请求成功时返回 ESP_OK；回调返回值不影响结果；参数、内存或传输失败返回对应错误
     */
    esp_err_t iot_color_request(const char *url, const char *body, iot_color_resp_func_t resp, void *user);

#ifdef __cplusplus
}
#endif
