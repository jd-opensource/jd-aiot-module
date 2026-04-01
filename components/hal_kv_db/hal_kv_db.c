#include "esp_system.h"
#include "nvs_flash.h"
#include "nvs.h"

#include "hal_log.h"
#include <string.h>

#define NAMESPACE       "nvs"


void hal_kv_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        // NVS partition was truncated and needs to be erased
        // Retry nvs_flash_init
        hal_log_warn("nvs no_free_pages or new_version_found, reset!");
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK( err );
}

int hal_kv_set(const char *key, const void *val, int len)
{
    //hal_log_verbose("key:%s, val:", key);
    //hal_log_printf_hex(HAL_LOG_LEVEL_VERBOSE, val, len);

    nvs_handle_t handle;
    esp_err_t err;
    // ESP_ERROR_CHECK(nvs_open(NAMESPACE, NVS_READWRITE, &handle));
    err = nvs_open(NAMESPACE, NVS_READWRITE, &handle);
    if ( err != ESP_OK) return err;

    err = nvs_set_blob(handle, key, val, len);
    if (err != ESP_OK) return err;
    err = nvs_commit(handle);
    if (err != ESP_OK) return err;

    nvs_close(handle);
    return err;
}

int hal_kv_get(const char *key, void *buf, int *len)
{
    //hal_log_verbose("key:%s, len=%d", key, *len);

    nvs_handle_t handle;
    esp_err_t err;
    size_t required_size = 0;
    // ESP_ERROR_CHECK(nvs_open(NAMESPACE, NVS_READWRITE, &handle));
    err = nvs_open(NAMESPACE, NVS_READWRITE, &handle);
    if ( err != ESP_OK) return err;

    err = nvs_get_blob(handle, key, NULL, &required_size);
    if (err != ESP_OK) {
        //hal_log_warn("key:%s not found", key);
    } else if ((required_size == 0) || (required_size > *len)) {
        err = ESP_ERR_NVS_NOT_ENOUGH_SPACE;
        //hal_log_warn("key:%s required_size=%d, len=%d", key, required_size, *len);
    } else {
        err = nvs_get_blob(handle, key, buf, &required_size);
        *len = required_size;
        //hal_log_verbose("get len=%d, val:", required_size);
        //hal_log_printf_hex(HAL_LOG_LEVEL_VERBOSE, buf, required_size);
    }
    nvs_close(handle);
    return err;
}

int hal_kv_del(const char *key)
{
    //hal_log_verbose("key:%s", key);

    nvs_handle_t handle;
    esp_err_t err;
    // ESP_ERROR_CHECK(nvs_open(NAMESPACE, NVS_READWRITE, &handle));
    err = nvs_open(NAMESPACE, NVS_READWRITE, &handle);
    if ( err != ESP_OK) return err;

    err = nvs_erase_key(handle, key);
    nvs_close(handle);
    if (err != ESP_OK) {
        // hal_log_debug("key:%s del fail", key);
    }
    return err;
}

void hal_kv_partition_init(const char *partition)
{
    esp_err_t err = nvs_flash_init_partition(partition);
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        hal_log_warn("nva no_free_pages or new_version_found, reset!");
        ESP_ERROR_CHECK(nvs_flash_erase_partition(partition));
        err = nvs_flash_init_partition(partition);
    }
    ESP_ERROR_CHECK(err);
}

int hal_kv_custom_set(const char *partition, const char *namespace_name, const char *key, const void *val, int len)
{
    //hal_log_verbose("key:%s, val:", key);
    //hal_log_printf_hex(HAL_LOG_LEVEL_VERBOSE, val, len);

    nvs_handle_t handle;
    esp_err_t err;
    // ESP_ERROR_CHECK(nvs_open_from_partition(partition, namespace_name, NVS_READWRITE, &handle));
    err = nvs_open_from_partition(partition, namespace_name, NVS_READWRITE, &handle);
    if ( err != ESP_OK) return err;
    
    err = nvs_set_blob(handle, key, val, len);
    if (err != ESP_OK) return err;
    err = nvs_commit(handle);
    if (err != ESP_OK) return err;

    nvs_close(handle);
    return err;
}
int hal_kv_custom_get(const char *partition, const char *namespace_name, const char *key, void *buf, int *len)
{
    //hal_log_verbose("key:%s, len=%d", key, *len);

    nvs_handle_t handle;
    esp_err_t err;
    size_t required_size = 0;
    // ESP_ERROR_CHECK(nvs_open_from_partition(partition, namespace_name, NVS_READWRITE, &handle));
    err = nvs_open_from_partition(partition, namespace_name, NVS_READWRITE, &handle);
    if ( err != ESP_OK) return err;

    err = nvs_get_blob(handle, key, NULL, &required_size);
    if (err != ESP_OK) {
        //hal_log_warn("key:%s not found", key);
    } else if ((required_size == 0) || (required_size > *len)) {
        err = ESP_ERR_NVS_NOT_ENOUGH_SPACE;
        //hal_log_warn("key:%s required_size=%d, len=%d", key, required_size, *len);
    } else {
        err = nvs_get_blob(handle, key, buf, &required_size);
        *len = required_size;
        //hal_log_verbose("get len=%d, val:", required_size);
        //hal_log_printf_hex(HAL_LOG_LEVEL_VERBOSE, buf, required_size);
    }
    nvs_close(handle);
    return err;
}
int hal_kv_custom_del(const char *partition, const char *namespace_name, const char *key)
{
    //hal_log_verbose("key:%s", key);

    nvs_handle_t handle;
    esp_err_t err;
    // ESP_ERROR_CHECK(nvs_open_from_partition(partition, namespace_name, NVS_READWRITE, &handle));
    err = nvs_open_from_partition(partition, namespace_name, NVS_READWRITE, &handle);
    if ( err != ESP_OK) return err;

    err = nvs_erase_key(handle, key);
    nvs_close(handle);
    if (err != ESP_OK) {
        // hal_log_debug("key:%s del fail", key);
    }
    return err;
}
