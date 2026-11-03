/* xiot color gateway 的签名 HTTP POST 辅助接口。 */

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

    esp_err_t iot_color_request(const char *url, const char *body, iot_color_resp_func_t resp, void *user);

#ifdef __cplusplus
}
#endif
