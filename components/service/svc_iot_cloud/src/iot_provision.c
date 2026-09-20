#include "iot_provision.h"

#include <stdlib.h>
#include <stdbool.h>
#include <string.h>

#include "joyinside_log.h"
#include "app_mem.h"
#include "cJSON.h"

#include "app_mem.h"
#include "svc_dev_info.h"
#include "iot_color.h"

#define PROV_KEY_ACCESSPOINT   "xiot.accesspoint.cert.url"
#define PROV_KEY_CERTOBTAIN    "xiot.cert.obtain.url"
#define PROV_CONFIG_BODY       "{\"configKeys\": [\"xiot.cert.obtain.url\",\"xiot.accesspoint.cert.url\"]}"

#define PROV_BUF_SIZE          1280   /* 配置 URL 或证书的工作缓冲区大小。 */
#define PROV_TOKEN_SIZE        128    /* 一次性证书令牌缓冲区大小。 */

/* 日志模块标签。 */
static const char *TAG = "iot_prov";

/**
 * @brief 解析成功响应并返回持有 data 对象的根节点。
 * @param[in] response 响应数据缓冲区。
 * @param[in] len 响应数据长度。
 * @return 成功返回 JSON 根节点，失败返回 NULL。
 */
static cJSON *parse_success_data(unsigned char *response, int len)
{
    /* 解析后的 JSON 根节点。 */
    cJSON *root = cJSON_ParseWithLength((const char *)response, (size_t)len);
    /* 根节点不存在，或根节点不是对象。 */
    if (root == NULL || !cJSON_IsObject(root))
    {
        joyinside_log_err(TAG, "Response is not JSON");
        cJSON_Delete(root);
        return NULL;
    }

    /* 响应状态码字段。 */
    cJSON *code = cJSON_GetObjectItem(root, "code");
    /* 状态码不是字符串、字符串为空，或状态码不是 SUCCESS。 */
    if (!cJSON_IsString(code) || !code->valuestring ||
        strcmp(code->valuestring, "SUCCESS") != 0)
    {
        joyinside_log_err(TAG, "Response code not SUCCESS");
        cJSON_Delete(root);
        return NULL;
    }

    /* 响应业务数据字段。 */
    cJSON *data = cJSON_GetObjectItem(root, "data");
    /* 业务数据字段不是对象。 */
    if (!cJSON_IsObject(data))
    {
        joyinside_log_err(TAG, "Response missing data");
        cJSON_Delete(root);
        return NULL;
    }

    /* 返回持有 data 的根节点，由调用方释放。 */
    return root;
}

/**
 * @brief 解析公共配置并保存接入点与证书申请地址。
 * @param[in] response 公共配置响应数据。
 * @param[in] len 响应数据长度。
 * @param[out] user 接收证书申请地址的 char **。
 * @return 成功返回 0，失败返回 -1。
 */
static int public_config_cb(unsigned char *response, int len, void *user)
{
    /* 证书申请地址输出位置。 */
    char **cert_url_out = (char **)user;
    /* 回调处理结果，默认失败。 */
    int ret = -1;

    /* 持有响应业务数据的 JSON 根节点。 */
    cJSON *root = parse_success_data(response, len);
    /* 响应解析失败。 */
    if (!root)
    {
        return -1;
    }

    /* 公共配置业务数据对象。 */
    cJSON *data = cJSON_GetObjectItem(root, "data");
    /* 接入点地址字段。 */
    cJSON *ap = cJSON_GetObjectItem(data, PROV_KEY_ACCESSPOINT);
    /* 接入点字段不是字符串，或字符串为空。 */
    if (!cJSON_IsString(ap) || !ap->valuestring)
    {
        joyinside_log_err(TAG, "Missing accesspoint url");
        goto done;
    }

    /* 接入点地址写入 Flash 失败。 */
    if (dev_info_set(KV_ACCESS_POINT_URL, ap->valuestring, (int)strlen(ap->valuestring) + 1) != ESP_OK)
    {
        joyinside_log_err(TAG, "Save accesspoint url failed");
        goto done;
    }

    /* 证书申请地址字段。 */
    cJSON *cert_url = cJSON_GetObjectItem(data, PROV_KEY_CERTOBTAIN);
    /* 证书申请地址不是字符串，或字符串为空。 */
    if (!cJSON_IsString(cert_url) || !cert_url->valuestring)
    {
        joyinside_log_err(TAG, "Missing cert obtain url");
        goto done;
    }

    /* 调用方提供了证书申请地址输出位置。 */
    if (cert_url_out)
    {
        *cert_url_out = (char *)app_mem_alloc_psram(strlen(cert_url->valuestring) + 1);
        /* 证书申请地址缓冲区分配成功。 */
        if (*cert_url_out)
        {
            strcpy(*cert_url_out, cert_url->valuestring);
        }
    }
    ret = 0;

done:
    cJSON_Delete(root);
    return ret;
}

/**
 * @brief 校验证书响应并将设备证书材料写入 Flash。
 * @param[in] response 设备证书响应数据。
 * @param[in] len 响应数据长度。
 * @param[in] user 未使用的用户参数。
 * @return 成功返回 0，失败返回 -1。
 */
static int dev_cert_cb(unsigned char *response, int len, void *user)
{
    (void)user;
    /* 回调处理结果，默认失败。 */
    int ret = -1;

    /* 持有证书业务数据的 JSON 根节点。 */
    cJSON *root = parse_success_data(response, len);
    /* 响应解析失败。 */
    if (!root)
    {
        return -1;
    }

    /* 证书响应业务数据对象。 */
    cJSON *data = cJSON_GetObjectItem(root, "data");
    /* 设备标识字段。 */
    cJSON *did = cJSON_GetObjectItem(data, "did");
    /* 设备证书字段。 */
    cJSON *cert = cJSON_GetObjectItem(data, "deviceCertificate");
    /* 设备私钥字段。 */
    cJSON *key = cJSON_GetObjectItem(data, "privateKey");
    /* 标识、证书或私钥不是字符串，或任一字符串为空。 */
    if (!cJSON_IsString(did) || !did->valuestring ||
        !cJSON_IsString(cert) || !cert->valuestring ||
        !cJSON_IsString(key) || !key->valuestring)
    {
        joyinside_log_err(TAG, "Cert response missing did/cert/key");
        goto done;
    }

    /* 设备标识、证书或私钥任一写入 Flash 失败。 */
    if (dev_info_set(KV_DEV_DID, did->valuestring, (int)strlen(did->valuestring) + 1) != ESP_OK ||
        dev_info_set(KV_DEV_CERT, cert->valuestring, (int)strlen(cert->valuestring) + 1) != ESP_OK ||
        dev_info_set(KV_DEV_PRIVATE_KEY, key->valuestring, (int)strlen(key->valuestring) + 1) != ESP_OK)
    {
        joyinside_log_err(TAG, "Write device cert material to Flash failed");
        goto done;
    }
    joyinside_log_info(TAG, "Device certificate activated");
    ret = 0;

done:
    cJSON_Delete(root);
    return ret;
}

/**
 * @brief 检查证书、私钥和接入点地址是否齐备。
 * @param[out] scratch 复用的读取缓冲区。
 * @param[in] scratch_len 读取缓冲区长度。
 * @return 三项材料均存在时返回 true，否则返回 false。
 */
static bool cert_material_present(char *scratch, int scratch_len)
{
    return dev_info_get(KV_DEV_CERT, scratch, scratch_len) == ESP_OK &&
           dev_info_get(KV_DEV_PRIVATE_KEY, scratch, scratch_len) == ESP_OK &&
           dev_info_get(KV_ACCESS_POINT_URL, scratch, scratch_len) == ESP_OK;
}

/**
 * @brief 确保 xiot 设备证书、私钥和接入点地址可用。
 * @return 材料齐备返回 ESP_OK；缺少配网信息、内存不足或请求失败时返回对应错误。
 */
esp_err_t iot_provision_ensure_cert(void)
{
    /* 配置、证书和接入点地址共用的工作缓冲区。 */
    char *scratch = (char *)app_mem_alloc_psram(PROV_BUF_SIZE);
    /* 工作缓冲区分配失败。 */
    if (!scratch)
    {
        return ESP_ERR_NO_MEM;
    }

    /* 激活流程状态，默认成功。 */
    esp_err_t status = ESP_OK;

    /* 证书、私钥和接入点地址均已存在。 */
    if (cert_material_present(scratch, PROV_BUF_SIZE))
    {
        goto out;
    }

    /* 一次性证书令牌。 */
    char cert_token[PROV_TOKEN_SIZE] =
    {
        0
    };
    /* 配置请求地址不存在。 */
    if (dev_info_get(KV_CONFIG_REQUEST_URL, scratch, PROV_BUF_SIZE) != ESP_OK)
    {
        joyinside_log_warn(TAG, "No config-request URL; device not provisioned");
        status = ESP_ERR_NOT_FOUND;
        goto out;
    }

    /* 一次性证书令牌不存在。 */
    if (dev_info_get(KV_CERT_TOKEN, cert_token, sizeof(cert_token)) != ESP_OK)
    {
        joyinside_log_warn(TAG, "No cert_token; cannot activate certificate");
        status = ESP_ERR_NOT_FOUND;
        goto out;
    }

    /* 公共配置返回的证书申请地址。 */
    char *cert_url = NULL;
    /* 公共配置请求失败，或响应未提供证书申请地址。 */
    if (iot_color_request(scratch, PROV_CONFIG_BODY, public_config_cb, &cert_url) != ESP_OK || !cert_url)
    {
        joyinside_log_err(TAG, "Public config request failed");
        app_mem_free(cert_url);
        status = ESP_FAIL;
        goto out;
    }

    /* 设备证书申请请求体。 */
    char body[PROV_TOKEN_SIZE + 32];
    snprintf(body, sizeof(body), "{\"certToken\":\"%s\"}", cert_token);
    /* 设备证书请求结果。 */
    esp_err_t r = iot_color_request(cert_url, body, dev_cert_cb, NULL);
    free(cert_url);
    /* 设备证书请求失败。 */
    if (r != ESP_OK)
    {
        joyinside_log_err(TAG, "Device cert request failed");
        status = ESP_FAIL;
        goto out;
    }

    /* 删除已消费的一次性令牌。 */
    dev_info_del(KV_CERT_TOKEN);

out:
    /* 统一释放工作缓冲并返回结果。 */
    app_mem_free(scratch);
    return status;
}
