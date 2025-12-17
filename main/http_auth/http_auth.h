#ifndef __HTTP_AUTH_H__
#define __HTTP_AUTH_H__

#include "esp_err.h"

// #include "event_definitions.h"

#define COLOR_API_URL(buf, len, server, timestamp_str, sign) \
    sniprintf(buf, len, "%s&t=%s&sign=%s", server, timestamp_str, sign);


#define SECRET_KEY              "400bd242e7c543b2a99ef4619fa3e3c5"
#define APP_ID                  "jdsmart-device-iot"

#define CERT_URL                    "xiot.cert.obtain.url"
#define ACCESSPOINT_URL             "xiot.accesspoint.cert.url"
#define PRODUCT_LAST_RESOURCES_URL  "xiot.product.last.resources.url"
#define AI_DEVICE_REGISTER_URL      "xiot.ai.device.register.url"
#define AI_AUDIO_CONNECT_CONFIG     "xiot.ai.audio.connect.config"

#define CONFIG_POST_BODY        "{\"configKeys\": [\"xiot.cert.obtain.url\",\"xiot.accesspoint.cert.url\",\"xiot.ai.device.register.url\", \"xiot.ai.audio.connect.config\"]}"

#define TIMESTAMP_STRING_LEN_MS     21
#define HEADERS_SIZE_MAX            128
#define URL_SIZE_MAX                1024
#define HTTP_RECV_BUFFER_SIZE       2048

#define SIGNATURE_BUFFER_SIZE       1024
#define HMAC_OUTPUT_SIZE            32

#define HTTP_AUTH_URL_MAX_SIZE      129

typedef struct {
    char cert_url[HTTP_AUTH_URL_MAX_SIZE];
    char accesspoint_url[HTTP_AUTH_URL_MAX_SIZE];
    char botid_url[HTTP_AUTH_URL_MAX_SIZE];
    char public_config_url[HTTP_AUTH_URL_MAX_SIZE];
} public_config_t;

esp_err_t hmac_sha256_sign(const unsigned char *key, size_t key_len, const unsigned char *data, size_t data_len, uint8_t *output);

esp_err_t hmac_md5_sign(const unsigned char *key, size_t key_len, const unsigned char *data, size_t data_len, uint8_t *output);

char* bytes_to_hex(const uint8_t* bytes, int length);

int public_config_post(char *post_body);
int cert_register_post(void);
int botid_register_post(void);

void public_config_url_set(const char *config_url);
void cert_register_url_set(const char *cert_url);
void accesspoint_url_set(const char *accesspoint_url);
void botid_register_url_set(const char *botid_url);

char *public_config_url_get(void);
char *cert_register_url_get(void);
char *accesspoint_url_get(void);
char *botid_register_url_get(void);

int post_public_config(const char *server, const char *body_str);

int botid_register(const char *server);

/**
 * @brief 获取证书，使用HMAC-SHA256签名算法
 *
 * @param cert_token 证书令牌，不能为NULL或空字符串
 * @return int 返回值：
 *         0: 成功
 *        -1: HMAC签名失败
 *        -2: 十六进制转换失败
 *        -3: cert_token参数为空
 *        -4: cert_token为空字符串
 */
int post_cert(const char *server, const char *cert_token);

#endif