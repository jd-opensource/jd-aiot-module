/*
 * AI 云端鉴权：依次执行签名、getToken、注册以配置 botid，并写入 Flash。
 * HTTPS 调用会阻塞，须由服务任务执行。
 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

    /**
     * @brief 确保 NVS 中已有 botid，缺失时执行配置流程
     *
     * @note 已存储时直接返回，否则依次执行签名、getToken 和注册。
     *
     * @return ESP_OK、ESP_ERR_INVALID_STATE（身份未配置）或 ESP_FAIL
     */
    esp_err_t ai_auth_ensure_botid(void);

#ifdef __cplusplus
}
#endif
