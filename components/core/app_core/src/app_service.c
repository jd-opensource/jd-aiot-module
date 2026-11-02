#include "app_service.h"
#include "joyinside_err.h"

#include <string.h>

#include "joyinside_log.h"

#define APP_SERVICE_MAX                           16

static const char *TAG = "app_service";           /* 日志模块标签。 */
static app_service_t s_services[APP_SERVICE_MAX]; /* 已注册服务描述符表。 */
static size_t s_count;                            /* 已注册服务数量。 */

/**
 * @brief 注册服务描述符。
 * @param[in] svc 待浅拷贝的服务描述符。
 * @return 成功返回 ESP_OK，否则返回参数或容量错误。
 */
esp_err_t app_service_register(const app_service_t *svc)
{
    /* 服务描述符或服务名称为空时无法登记。 */
    if (svc == NULL || svc->name == NULL)
    {
        joyinside_log_err(TAG, "Register failed: svc or name is NULL");
        return ESP_ERR_INVALID_ARG;
    }

    /* 已注册数量达到表容量时拒绝新增服务。 */
    if (s_count >= APP_SERVICE_MAX)
    {
        joyinside_log_err(TAG, "Register '%s': registry full (%d)", svc->name, APP_SERVICE_MAX);
        return JOYINSIDE_ERR_REGISTRY_FULL;
    }
    s_services[s_count] = *svc;
    s_count++;
    joyinside_log_info(TAG, "Register '%s': service added", svc->name);
    return ESP_OK;
}

/**
 * @brief 按注册顺序初始化所有服务。
 * @return 全部成功返回 ESP_OK，任一失败返回 ESP_FAIL。
 */
esp_err_t app_service_init_all(void)
{
    esp_err_t result = ESP_OK; /* 所有服务初始化的汇总结果。 */

    /* 逐项初始化所有已注册服务。 */
    for (size_t i = 0; i < s_count; i++) /* 当前服务索引。 */
    {
        /* 当前服务未提供初始化回调时跳过。 */
        if (s_services[i].init == NULL)
        {
            continue;
        }
        esp_err_t err = s_services[i].init(s_services[i].ctx); /* 当前服务初始化结果。 */

        /* 当前服务初始化失败时记录失败但继续后续服务。 */
        if (err != ESP_OK)
        {
            joyinside_log_err(TAG, "Init '%s' failed: %s", s_services[i].name, esp_err_to_name(err));
            result = ESP_FAIL;
        }
    }
    return result;
}

/**
 * @brief 按注册顺序启动所有服务。
 * @return 全部成功返回 ESP_OK，任一失败返回 ESP_FAIL。
 */
esp_err_t app_service_start_all(void)
{
    esp_err_t result = ESP_OK; /* 所有服务启动的汇总结果。 */

    /* 逐项启动所有已注册服务。 */
    for (size_t i = 0; i < s_count; i++) /* 当前服务索引。 */
    {
        /* 当前服务未提供启动回调时跳过。 */
        if (s_services[i].start == NULL)
        {
            continue;
        }
        esp_err_t err = s_services[i].start(s_services[i].ctx); /* 当前服务启动结果。 */

        /* 当前服务启动失败时记录失败但继续后续服务。 */
        if (err != ESP_OK)
        {
            joyinside_log_err(TAG, "Start '%s' failed: %s", s_services[i].name, esp_err_to_name(err));
            result = ESP_FAIL;
        }
    }
    return result;
}

/**
 * @brief 按注册逆序停止所有服务。
 * @return 全部成功返回 ESP_OK，任一失败返回 ESP_FAIL。
 */
esp_err_t app_service_stop_all(void)
{
    esp_err_t result = ESP_OK; /* 所有服务停止的汇总结果。 */

    /* 按注册逆序停止所有服务。 */
    for (size_t i = s_count; i > 0; i--) /* 当前服务的后一索引。 */
    {
        app_service_t *svc = &s_services[i - 1]; /* 当前待停止服务。 */

        /* 当前服务未提供停止回调时跳过。 */
        if (svc->stop == NULL)
        {
            continue;
        }
        esp_err_t err = svc->stop(svc->ctx); /* 当前服务停止结果。 */

        /* 当前服务停止失败时记录失败但继续后续服务。 */
        if (err != ESP_OK)
        {
            joyinside_log_err(TAG, "Stop '%s' failed: %s", svc->name, esp_err_to_name(err));
            result = ESP_FAIL;
        }
    }
    return result;
}

/**
 * @brief 按名称查找已注册服务。
 * @param[in] name 待查找服务名称。
 * @return 匹配的服务描述符；未找到或名称为空时返回 NULL。
 */
const app_service_t *app_service_find(const char *name)
{
    /* 名称为空时无法执行匹配。 */
    if (name == NULL)
    {
        return NULL;
    }

    /* 逐项查找名称匹配的服务。 */
    for (size_t i = 0; i < s_count; i++) /* 当前服务索引。 */
    {
        /* 当前服务名称与目标名称相同时返回描述符。 */
        if (strcmp(s_services[i].name, name) == 0)
        {
            return &s_services[i];
        }
    }
    return NULL;
}
