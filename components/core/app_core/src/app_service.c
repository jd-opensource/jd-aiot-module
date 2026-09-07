#include "app_service.h"
#include "joyinside_err.h"

#include <string.h>

#include "joyinside_log.h"

#define APP_SERVICE_MAX  16

static const char *TAG = "app_service";
static app_service_t s_services[APP_SERVICE_MAX];
static size_t s_count;

/* 注册服务描述符。 */
esp_err_t app_service_register(const app_service_t *svc)
{
    if (svc == NULL || svc->name == NULL) {
        joyinside_log_err(TAG, "Register failed: svc or name is NULL");
        return ESP_ERR_INVALID_ARG;
    }
    if (s_count >= APP_SERVICE_MAX) {
        joyinside_log_err(TAG, "Register '%s': registry full (%d)", svc->name, APP_SERVICE_MAX);
        return JOYINSIDE_ERR_REGISTRY_FULL;
    }
    s_services[s_count] = *svc;
    s_count++;
    joyinside_log_info(TAG, "Register '%s': service added", svc->name);
    return ESP_OK;
}

/* 按注册顺序初始化所有服务。 */
esp_err_t app_service_init_all(void)
{
    esp_err_t result = ESP_OK;
    for (size_t i = 0; i < s_count; i++) {
        if (s_services[i].init == NULL) {
            continue;
        }
        esp_err_t err = s_services[i].init(s_services[i].ctx);
        if (err != ESP_OK) {
            joyinside_log_err(TAG, "Init '%s' failed: %s", s_services[i].name, esp_err_to_name(err));
            result = ESP_FAIL;
        }
    }
    return result;
}

/* 按注册顺序启动所有服务。 */
esp_err_t app_service_start_all(void)
{
    esp_err_t result = ESP_OK;
    for (size_t i = 0; i < s_count; i++) {
        if (s_services[i].start == NULL) {
            continue;
        }
        esp_err_t err = s_services[i].start(s_services[i].ctx);
        if (err != ESP_OK) {
            joyinside_log_err(TAG, "Start '%s' failed: %s", s_services[i].name, esp_err_to_name(err));
            result = ESP_FAIL;
        }
    }
    return result;
}

/* 按注册逆序停止所有服务。 */
esp_err_t app_service_stop_all(void)
{
    esp_err_t result = ESP_OK;
    for (size_t i = s_count; i > 0; i--) {
        app_service_t *svc = &s_services[i - 1];
        if (svc->stop == NULL) {
            continue;
        }
        esp_err_t err = svc->stop(svc->ctx);
        if (err != ESP_OK) {
            joyinside_log_err(TAG, "Stop '%s' failed: %s", svc->name, esp_err_to_name(err));
            result = ESP_FAIL;
        }
    }
    return result;
}

/* 按名称查找已注册服务。 */
const app_service_t *app_service_find(const char *name)
{
    if (name == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < s_count; i++) {
        if (strcmp(s_services[i].name, name) == 0) {
            return &s_services[i];
        }
    }
    return NULL;
}
