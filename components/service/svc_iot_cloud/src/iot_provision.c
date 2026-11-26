#include "iot_provision.h"

#include <stdlib.h>
#include <stdbool.h>
#include <string.h>

#include "joyinside_log.h"
#include "app_event.h"
#include "app_mem.h"
#include "cJSON.h"

#include "svc_dev_info.h"
#include "iot_color.h"

/* ====================== iot_provision 框架卡 ========================
 * 职责：确保 xiot 设备证书、私钥和接入点地址可用；缺证书用一次性令牌申请，只缺地址直接补。
 *
 *   来源（入口 1）                关键链路（本文件）                        去向（出口 3 类）
 * ① iot_service 的连接任务 ─► iot_provision_ensure_cert
 *      ─► cert_identity_present ─[证书/私钥在]─┬─[地址在]─► 直接返回 ESP_OK
 *      │                                       └─[地址缺]─► provision_refresh_accesspoint
 *      │                                                        └─► 写 Flash（接入点地址）
 *      └─[证书/私钥缺]─► provision_activate ─► provision_activate_cert
 *                                              ├─► iot_color_request ─► public_config_cb
 *                                              │                          └─► 写 Flash（接入点地址）
 *                                              └─► iot_color_request ─► dev_cert_cb
 *                                                                         ├─► 写 Flash（DID/证书/私钥）
 *                                                                         └─► 投递 APP_EVT_CLOUD_CONNECT
 *
 * [证书/私钥在] KV_DEV_CERT、KV_DEV_PRIVATE_KEY 都读得到；接入点地址单独查 KV_ACCESS_POINT_URL
 * 时序：查证书/私钥 → 缺就整轮激活（成功后补投一次云连接）；不缺就查地址 → 缺地址只请求公共配置补回来
 * 文件职责：HTTP 请求在 iot_color.c | 调用方是 iot_service.c 的 connect_task
 * =================================================================== */

/* 公共配置里两个配置项的名字，也是请求体里要的 key。 */
#define PROV_KEY_ACCESSPOINT "xiot.accesspoint.cert.url"
#define PROV_KEY_CERTOBTAIN  "xiot.cert.obtain.url"
#define PROV_CONFIG_BODY     "{\"configKeys\": [\"xiot.cert.obtain.url\",\"xiot.accesspoint.cert.url\"]}"

/* 配置 URL 或证书的工作缓冲区大小，单位字节。 */
#define PROV_BUF_SIZE        1280
/* 一次性证书令牌缓冲区大小，单位字节。 */
#define PROV_TOKEN_SIZE      128
/* 证书申请请求体在令牌之外还要放 {"certToken":"..."} 的固定部分。 */
#define PROV_BODY_EXTRA      32

/* 日志模块标签。 */
static const char *TAG = "iot_prov";

/* ---------------------------- 工具小动作 ---------------------------- */

/**
 * @brief 解析成功响应并返回持有 data 对象的根节点。
 * @param[in] response 响应数据缓冲区。
 * @param[in] len 响应数据长度。
 * @return 成功返回 JSON 根节点，失败返回 NULL。
 */
static cJSON *parse_success_data(unsigned char *response, int len)
{
    /* root 是解析出来的 JSON 根节点。 */
    cJSON *root = cJSON_ParseWithLength((const char *)response, (size_t)len);

    /* 前置条件：响应不是 JSON 对象。 */
    if (root == NULL || !cJSON_IsObject(root))
    {
        joyinside_log_err(TAG, "Response is not JSON");
        cJSON_Delete(root);
        return NULL;
    }

    /* 前置条件：状态码不是 SUCCESS。 */
    cJSON *code = cJSON_GetObjectItem(root, "code");

    if (!cJSON_IsString(code) || !code->valuestring || strcmp(code->valuestring, "SUCCESS") != 0)
    {
        joyinside_log_err(TAG, "Response code not SUCCESS");
        cJSON_Delete(root);
        return NULL;
    }

    /* 前置条件：响应里没有业务数据对象。 */
    cJSON *data = cJSON_GetObjectItem(root, "data");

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
 * @brief 检查设备证书和私钥是否齐备。
 * @param[out] scratch 复用的读取缓冲区。
 * @param[in] scratch_len 读取缓冲区长度。
 * @return 证书和私钥都存在时返回 true，否则返回 false。
 */
static bool cert_identity_present(char *scratch, int scratch_len)
{
    return dev_info_get(KV_DEV_CERT, scratch, scratch_len) == ESP_OK &&
           dev_info_get(KV_DEV_PRIVATE_KEY, scratch, scratch_len) == ESP_OK;
}

/**
 * @brief 从 Flash 读配置请求地址到工作缓冲区。
 * @param[out] scratch 接收配置请求地址的工作缓冲区。
 * @return 读到返回 ESP_OK；没有配置请求地址返回 ESP_ERR_NOT_FOUND。
 */
static esp_err_t provision_load_config_url(char *scratch)
{
    /* 前置条件：没有配置请求地址，说明设备还没配网。 */
    if (dev_info_get(KV_CONFIG_REQUEST_URL, scratch, PROV_BUF_SIZE) != ESP_OK)
    {
        joyinside_log_warn(TAG, "No config-request URL; device not provisioned");
        return ESP_ERR_NOT_FOUND;
    }
    return ESP_OK;
}

/* ---------------------------- 配置解析动作 ---------------------------- */

/* 把接入点地址写进 Flash；字段缺失或写失败返回 -1。 */
static int public_config_save_accesspoint(cJSON *data)
{
    /* ap 是公共配置里的接入点地址字段。 */
    cJSON *ap = cJSON_GetObjectItem(data, PROV_KEY_ACCESSPOINT);

    /* 前置条件：接入点字段不是字符串，或字符串为空。 */
    if (!cJSON_IsString(ap) || !ap->valuestring)
    {
        joyinside_log_err(TAG, "Missing accesspoint url");
        return -1;
    }
    /* 前置条件：写 Flash 失败。 */
    if (dev_info_set(KV_ACCESS_POINT_URL, ap->valuestring, (int)strlen(ap->valuestring) + 1) != ESP_OK)
    {
        joyinside_log_err(TAG, "Save accesspoint url failed");
        return -1;
    }
    return 0;
}

/* 取出证书申请地址；调用方给了输出位置时拷一份过去，分配失败不单独报错。 */
static int public_config_take_cert_url(cJSON *data, char **cert_url_out)
{
    /* 前置条件：调用方只要接入点地址，不用管证书申请地址。 */
    if (!cert_url_out)
    {
        return 0;
    }

    /* cert_url 是公共配置里的证书申请地址字段。 */
    cJSON *cert_url = cJSON_GetObjectItem(data, PROV_KEY_CERTOBTAIN);

    /* 前置条件：证书申请地址不是字符串，或字符串为空。 */
    if (!cJSON_IsString(cert_url) || !cert_url->valuestring)
    {
        joyinside_log_err(TAG, "Missing cert obtain url");
        return -1;
    }

    *cert_url_out = (char *)app_mem_alloc_psram(strlen(cert_url->valuestring) + 1);
    /* 分配到了才拷贝；分配失败时调用方按"没有申请地址"处理。 */
    if (*cert_url_out)
    {
        strcpy(*cert_url_out, cert_url->valuestring);
    }
    return 0;
}

/* 从公共配置里取接入点地址和证书申请地址；任一缺失返回 -1。 */
static int public_config_apply(cJSON *root, char **cert_url_out)
{
    /* data 是公共配置响应里的业务数据对象。 */
    cJSON *data = cJSON_GetObjectItem(root, "data");

    if (public_config_save_accesspoint(data) != 0)
    {
        return -1;
    }
    return public_config_take_cert_url(data, cert_url_out);
}

/* 把设备标识、证书、私钥写进 Flash；字段缺失或写失败返回 -1。 */
static int dev_cert_save_material(cJSON *root)
{
    /* data 是证书响应里的业务数据对象。 */
    cJSON *data = cJSON_GetObjectItem(root, "data");
    /* did、cert、key 分别是设备标识、设备证书、设备私钥字段。 */
    cJSON *did = cJSON_GetObjectItem(data, "did");
    cJSON *cert = cJSON_GetObjectItem(data, "deviceCertificate");
    cJSON *key = cJSON_GetObjectItem(data, "privateKey");

    /* 前置条件：三样里有任一项不是字符串，或字符串为空。 */
    if (!cJSON_IsString(did) || !did->valuestring
        || !cJSON_IsString(cert) || !cert->valuestring
        || !cJSON_IsString(key) || !key->valuestring)
    {
        joyinside_log_err(TAG, "Cert response missing did/cert/key");
        return -1;
    }
    /* 前置条件：三样里任一项写 Flash 失败。 */
    if (dev_info_set(KV_DEV_DID, did->valuestring, (int)strlen(did->valuestring) + 1) != ESP_OK
        || dev_info_set(KV_DEV_CERT, cert->valuestring, (int)strlen(cert->valuestring) + 1) != ESP_OK
        || dev_info_set(KV_DEV_PRIVATE_KEY, key->valuestring, (int)strlen(key->valuestring) + 1) != ESP_OK)
    {
        joyinside_log_err(TAG, "Write device cert material to Flash failed");
        return -1;
    }
    joyinside_log_info(TAG, "Device certificate activated");
    return 0;
}

/* ---------------------------- HTTP 回调 ---------------------------- */

/**
 * @brief 解析公共配置并保存接入点与证书申请地址。
 * @param[in] response 公共配置响应数据。
 * @param[in] len 响应数据长度。
 * @param[out] user 接收证书申请地址的 char **。
 * @return 成功返回 0，失败返回 -1。
 */
static int public_config_cb(unsigned char *response, int len, void *user)
{
    /* cert_url_out 是调用方给证书申请地址留的输出位置。 */
    char **cert_url_out = (char **)user;
    /* root 是持有响应业务数据的 JSON 根节点。 */
    cJSON *root = parse_success_data(response, len);

    /* 前置条件：响应解析失败。 */
    if (!root)
    {
        return -1;
    }

    /* 第 1 步：接入点地址写 Flash，第 2 步：取出证书申请地址。 */
    int ret = public_config_apply(root, cert_url_out);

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

    /* root 是持有证书业务数据的 JSON 根节点。 */
    cJSON *root = parse_success_data(response, len);

    /* 前置条件：响应解析失败。 */
    if (!root)
    {
        return -1;
    }

    /* 第 1 步：三样材料一起写 Flash。 */
    int ret = dev_cert_save_material(root);

    cJSON_Delete(root);
    return ret;
}

/* ---------------------------- 地址补齐与激活流程 ---------------------------- */

/* 证书和私钥都在、只缺接入点地址：单独请求公共配置补上，不用一次性令牌。 */
static esp_err_t provision_refresh_accesspoint(char *scratch)
{
    /* err 是读取配置请求地址的结果。 */
    esp_err_t err = provision_load_config_url(scratch);

    /* 前置条件：没有配置请求地址，补不了接入点地址。 */
    if (err != ESP_OK)
    {
        return err;
    }
    /* 前置条件：公共配置请求失败，接入点地址没写进 Flash。 */
    if (iot_color_request(scratch, PROV_CONFIG_BODY, public_config_cb, NULL) != ESP_OK)
    {
        joyinside_log_err(TAG, "Refresh accesspoint url failed");
        return ESP_FAIL;
    }
    joyinside_log_info(TAG, "Accesspoint url refreshed");
    return ESP_OK;
}

/* 带一次性令牌申请设备证书；请求失败返回 ESP_FAIL。 */
static esp_err_t provision_request_dev_cert(const char *cert_url, const char *cert_token)
{
    /* body 是设备证书申请请求体。 */
    char body[PROV_TOKEN_SIZE + PROV_BODY_EXTRA];

    snprintf(body, sizeof(body), "{\"certToken\":\"%s\"}", cert_token);

    /* 前置条件：设备证书请求失败。 */
    if (iot_color_request(cert_url, body, dev_cert_cb, NULL) != ESP_OK)
    {
        joyinside_log_err(TAG, "Device cert request failed");
        return ESP_FAIL;
    }
    return ESP_OK;
}

/* 先要公共配置拿到证书申请地址，再用令牌申请设备证书。 */
static esp_err_t provision_activate_cert(const char *config_url, const char *cert_token)
{
    /* cert_url 是公共配置返回的证书申请地址，用完就释放。 */
    char *cert_url = NULL;
    /* err 是证书申请的结果。 */
    esp_err_t err = ESP_OK;

    /* 前置条件：公共配置请求失败，或响应没给证书申请地址。 */
    if (iot_color_request(config_url, PROV_CONFIG_BODY, public_config_cb, &cert_url) != ESP_OK || !cert_url)
    {
        joyinside_log_err(TAG, "Public config request failed");
        app_mem_free(cert_url);
        return ESP_FAIL;
    }

    /* 第 1 步：用令牌申请设备证书，回调里写 Flash。 */
    err = provision_request_dev_cert(cert_url, cert_token);

    free(cert_url);
    return err;
}

/* 用一次性令牌走完两个请求，成功后把令牌从 Flash 删掉。 */
static esp_err_t provision_activate(char *scratch)
{
    /* cert_token 是从 Flash 读到的一次性证书令牌。 */
    char cert_token[PROV_TOKEN_SIZE] =
    {
        0
    };

    /* 前置条件：没有配置请求地址，说明设备还没配网。 */
    if (provision_load_config_url(scratch) != ESP_OK)
    {
        return ESP_ERR_NOT_FOUND;
    }
    /* 前置条件：没有一次性令牌，激活不了证书。 */
    if (dev_info_get(KV_CERT_TOKEN, cert_token, sizeof(cert_token)) != ESP_OK)
    {
        joyinside_log_warn(TAG, "No cert_token; cannot activate certificate");
        return ESP_ERR_NOT_FOUND;
    }

    /* 第 1 步：拿申请地址并申请证书。 */
    esp_err_t err = provision_activate_cert(scratch, cert_token);

    if (err != ESP_OK)
    {
        return err;
    }
    /* 第 2 步：令牌已经用掉，从 Flash 删掉。 */
    dev_info_del(KV_CERT_TOKEN);

    /* 第 3 步：DID 刚写入 Flash，补投一次云连接，让等待设备标识的 AI 云立刻重试取 botid；
       投递失败不影响本次激活结果，AI 云还有退避重试兜底。 */
    if (app_event_post(APP_EVT_CLOUD_CONNECT) != ESP_OK)
    {
        joyinside_log_warn(TAG, "Repost cloud connect failed; AI cloud retries by backoff");
    }
    return ESP_OK;
}

/* ---------------------------- 对外 API ---------------------------- */

/**
 * @brief 确保 xiot 设备证书、私钥和接入点地址可用，证书私钥齐全时只补缺的接入点地址。
 * @return 材料齐备返回 ESP_OK；缺少配网信息、内存不足或请求失败时返回对应错误。
 * @note 证书本次才激活时，会补投一次 APP_EVT_CLOUD_CONNECT，让依赖设备标识的 AI 云立刻重试。
 */
esp_err_t iot_provision_ensure_cert(void)
{
    /* scratch 是配置请求、证书和接入点地址共用的工作缓冲区。 */
    char *scratch = (char *)app_mem_alloc_psram(PROV_BUF_SIZE);
    /* status 是本次确保材料的结果。 */
    esp_err_t status = ESP_OK;

    /* 前置条件：工作缓冲区申请不到。 */
    if (!scratch)
    {
        return ESP_ERR_NO_MEM;
    }
    /* 前置条件：证书和私钥都在时，只补缺的接入点地址。 */
    if (cert_identity_present(scratch, PROV_BUF_SIZE))
    {
        /* 前置条件：接入点地址也在，三项材料齐了，不用再请求。 */
        if (dev_info_get(KV_ACCESS_POINT_URL, scratch, PROV_BUF_SIZE) == ESP_OK)
        {
            app_mem_free(scratch);
            return ESP_OK;
        }
        status = provision_refresh_accesspoint(scratch);
        app_mem_free(scratch);
        return status;
    }

    /* 第 1 步：证书或私钥缺失，按配网信息整轮激活。 */
    status = provision_activate(scratch);

    /* 收尾：工作缓冲区统一在这里释放。 */
    app_mem_free(scratch);
    return status;
}
