#include <string.h>
#include "mbedtls/md.h"

#include "http_auth.h"
#include "hal_log.h"
#include "evloop.h"

#include "global.h"
#include "event_definitions.h"
#include "dev_info.h"

public_config_t g_url_config;

void public_config_url_set(const char *config_url)
{
    strcpy(g_url_config.public_config_url, config_url);
    set_config_request_url(config_url);
}
void cert_register_url_set(const char *cert_url)
{
    strcpy(g_url_config.cert_url, cert_url);
}
void accesspoint_url_set(const char *accesspoint_url)
{
    strcpy(g_url_config.accesspoint_url, accesspoint_url);
    global_server_url_set(accesspoint_url);
}
void botid_register_url_set(const char *botid_url)
{
    strcpy(g_url_config.botid_url, botid_url);
}

char *public_config_url_get(void)
{
    if (g_url_config.public_config_url[0] == '\0') {
        get_config_request_url(g_url_config.public_config_url);
    }
    return g_url_config.public_config_url;
}
char *cert_register_url_get(void)
{
    return g_url_config.cert_url;
}
char *accesspoint_url_get(void)
{
    if (g_url_config.accesspoint_url[0] == '\0') {
        strcpy(g_url_config.accesspoint_url, global_server_url_get());
    }
    return g_url_config.accesspoint_url;
}
char *botid_register_url_get(void)
{
    return g_url_config.botid_url;
}


static void botid_register_inloop(void *p)
{
    int ret = botid_register(g_url_config.botid_url);
    if (ret != 0) {
        event_manager_post_event(APP_EVENT_BOTID_POST_FAILED, NULL, 0, portMAX_DELAY);
    }
}

static void cert_register_inloop(void *p)
{
    int ret = post_cert(g_url_config.cert_url, (char *)p);
    if (ret != 0) {
        event_manager_post_event(APP_EVENT_CERT_POST_FAILED, NULL, 0, portMAX_DELAY);
    }
}

static void public_config_inloop(void *p)
{
    int ret = post_public_config(g_url_config.public_config_url, (char *)p);
    if (ret != 0) {
        event_manager_post_event(APP_EVENT_PUBLIC_CONFIG_POST_FAILED, NULL, 0, portMAX_DELAY);
    }
}

int public_config_post(char *post_body)
{
    char *url = public_config_url_get();
    if (url[0] == '\0') {
        hal_log_err("public_config_url is empty");
        // event_manager_post_event(APP_EVENT_PUBLIC_CONFIG_POST_FAILED, NULL, 0, portMAX_DELAY);
        return -1;
    }
    evloop_run(get_global_evloop(), public_config_inloop, NULL, CONFIG_POST_BODY);
    return 0;
}

int cert_register_post(void)
{
    if (g_url_config.public_config_url[0] == '\0') {
        hal_log_err("cert_register_url is empty");
        event_manager_post_event(APP_EVENT_CERT_POST_FAILED, NULL, 0, portMAX_DELAY);
        return -1;
    }
    evloop_run(get_global_evloop(), cert_register_inloop, NULL, global_cert_token_get());
    return 0;
}

int botid_register_post(void)
{
    if (g_url_config.botid_url[0] == '\0') {
        hal_log_err("botid_register_url is empty");
        event_manager_post_event(APP_EVENT_BOTID_POST_FAILED, NULL, 0, portMAX_DELAY);
        return -1;
    }
    evloop_run(get_global_evloop(), botid_register_inloop, NULL, NULL);
    return 0;
}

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