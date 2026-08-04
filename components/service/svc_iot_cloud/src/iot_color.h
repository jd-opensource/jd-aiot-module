/*
 * iot_color.h — JD "color gateway" signed HTTP POST helper for xiot.
 * Posts to color-gateway endpoints, appending timestamp + HMAC-SHA256
 * signature, and hands the response body to a caller callback.
 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Response callback: full response body + length + user pointer. Return 0 on
   success; a non-zero return is propagated back as a request failure. */
typedef int (*iot_color_resp_func_t)(unsigned char *response, int len, void *user_data);

/**
 * @brief  Signed POST to a JD color-gateway URL
 * @param[in]  url    Endpoint URL; must carry functionId= and appid= query params
 * @param[in]  body   JSON request body
 * @param[in]  resp   Response callback (receives the reassembled body)
 * @param[in]  user   Opaque pointer passed to resp
 * @return ESP_OK on HTTP success and resp()==0; ESP_FAIL / ESP_ERR_* otherwise
 */
esp_err_t iot_color_request(const char *url, const char *body, iot_color_resp_func_t resp, void *user);

#ifdef __cplusplus
}
#endif
