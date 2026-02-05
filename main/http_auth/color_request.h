#ifndef __HTTP_AUTH_H__
#define __HTTP_AUTH_H__

#include "esp_err.h"

#include "event_definitions.h"

#define CERT_URL                    "xiot.cert.obtain.url"
#define ACCESSPOINT_URL             "xiot.accesspoint.cert.url"
#define PRODUCT_LAST_RESOURCES_URL  "xiot.product.last.resources.url"
#define AI_DEVICE_REGISTER_URL      "xiot.ai.device.register.url"
#define AI_AUDIO_CONNECT_CONFIG     "xiot.ai.audio.connect.config"

#define CONFIG_POST_BODY        "{\"configKeys\": [\"xiot.cert.obtain.url\",\"xiot.accesspoint.cert.url\",\"xiot.ai.device.register.url\", \"xiot.ai.audio.connect.config\"]}"


#define COLOR_API_URL(buf, len, server, timestamp_str, sign) \
    sniprintf(buf, len, "%s&t=%s&sign=%s", server, timestamp_str, sign);

esp_err_t hmac_sha256_sign(const unsigned char *key, size_t key_len, const unsigned char *data, size_t data_len, uint8_t *output);

esp_err_t hmac_md5_sign(const unsigned char *key, size_t key_len, const unsigned char *data, size_t data_len, uint8_t *output);

char* bytes_to_hex(const uint8_t* bytes, int length);


typedef int (*color_params_response_func)(unsigned char *response, int len, void *user_ptr);

esp_err_t color_default_request(char *url, char *body, char *header, color_params_response_func response_func, void *user_data);


#endif