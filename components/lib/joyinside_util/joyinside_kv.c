
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_system.h"
#include "nvs_flash.h"
#include "nvs.h"

#include "joyinside_log.h"
#include "esp_err.h"

#include "joyinside_kv.h"

#define NAMESPACE "storage"

static const char *TAG = "kv";

void joyinside_kv_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        // NVS partition was truncated and needs to be erased
        // Retry nvs_flash_init
        joyinside_log_warn(TAG, "nvs no_free_pages or new_version_found, reset!");
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    joyinside_log_info(TAG, "kv init result: %d", err);
    ESP_ERROR_CHECK( err );
}

esp_err_t joyinside_kv_set(const char *key, const void *val, int len)
{
    return joyinside_kv_custom_set(NAMESPACE, key, val, len);
}

esp_err_t joyinside_kv_get(const char *key, void *buf, int *len)
{
    //joyinside_log_verbose("key:%s, len=%d", key, *len);
    return joyinside_kv_custom_get(NAMESPACE, key, buf, len);
}

esp_err_t joyinside_kv_del(const char *key)
{
#ifdef JOYINSIDE_KV_DEBUG
    joyinside_log_info(TAG, "kv del key:%s", key);
#endif
    return joyinside_kv_custom_del(NAMESPACE, key);
}

esp_err_t joyinside_kv_custom_set(const char *namespace_name, const char *key, const void *val, int len)
{
    //joyinside_log_verbose("key:%s, val:", key);
    //joyinside_log_printf_hex(joyinside_LOG_LEVEL_VERBOSE, val, len);

    nvs_handle_t handle;
    esp_err_t err;
    ESP_ERROR_CHECK(nvs_open(namespace_name, NVS_READWRITE, &handle));
    err = nvs_set_blob(handle, key, val, len);
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    if (err != ESP_OK) {
        joyinside_log_warn(TAG, "key:%s set fail. err = %d", key, err);
    }
    return err;
}
esp_err_t joyinside_kv_custom_get(const char *namespace_name, const char *key, void *buf, int *len)
{
    //joyinside_log_verbose("key:%s, len=%d", key, *len);

    nvs_handle_t handle;
    esp_err_t err;
    size_t required_size = 0;
    err = nvs_open(namespace_name, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "nvs open error: %d", err);
        return err;
    }
    err = nvs_get_blob(handle, key, NULL, &required_size);
    if (err != ESP_OK) {
        joyinside_log_warn(TAG, "key:%s not found", key);
    } else if ((required_size == 0) || (required_size > (size_t)*len)) {
        err = ESP_ERR_NVS_NOT_ENOUGH_SPACE;
        *len = (int)required_size;   /* 回写所需大小,标准 NVS 用法 (review K1) */
        joyinside_log_warn(TAG, "key:%s required_size=%d, len=%d", key, required_size, *len);
    } else {
        err = nvs_get_blob(handle, key, buf, &required_size);
        *len = required_size;
        joyinside_log_info(TAG, "get len=%d, val:", required_size);
        //joyinside_log_printf_hex(joyinside_LOG_LEVEL_VERBOSE, buf, required_size);
    }
    nvs_close(handle);
    return err;
}
esp_err_t joyinside_kv_custom_del(const char *namespace_name, const char *key)
{
    //joyinside_log_verbose("key:%s", key);
    nvs_handle_t handle;
    esp_err_t err;
    ESP_ERROR_CHECK(nvs_open(namespace_name, NVS_READWRITE, &handle));
    err = nvs_erase_key(handle, key);
    nvs_close(handle);
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
        /* NOT_FOUND 是正常语义; 其他错误(NVS 损坏等)不能吞掉 (review K3) */
        joyinside_log_warn(TAG, "key:%s del fail. err = %d", key, err);
    }
    return err;
}

esp_err_t joyinside_kv_erase(void)
{
    return nvs_flash_erase();
}
