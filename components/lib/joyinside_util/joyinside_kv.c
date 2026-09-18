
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
        // Truncated NVS: erase and retry init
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
        *len = (int)required_size;   /* report required size, standard NVS usage */
        joyinside_log_warn(TAG, "key:%s required_size=%d, len=%d", key, required_size, *len);
    } else {
        err = nvs_get_blob(handle, key, buf, &required_size);
        *len = required_size;
        joyinside_log_info(TAG, "get len=%d, val:", required_size);
    }
    nvs_close(handle);
    return err;
}
/**
 * @brief 删除指定命名空间中的键并提交到 NVS。
 * @param namespace_name NVS 命名空间名称。
 * @param key 待删除的键名。
 * @return 删除并提交成功返回 ESP_OK，键不存在或操作失败返回对应错误码。
 */
esp_err_t joyinside_kv_custom_del(const char *namespace_name, const char *key)
{
    nvs_handle_t handle;
    esp_err_t err;
    ESP_ERROR_CHECK(nvs_open(namespace_name, NVS_READWRITE, &handle));
    err = nvs_erase_key(handle, key);
    /* 删除成功时提交变更，确保关闭句柄或重启后删除仍然生效。 */
    if (err == ESP_OK)
    {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    /* 键不存在属于幂等删除；其他删除或提交错误需要记录。 */
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND)
    {
        joyinside_log_warn(TAG, "key:%s del fail. err = %d", key, err);
    }
    return err;
}

esp_err_t joyinside_kv_erase(void)
{
    return nvs_flash_erase();
}
