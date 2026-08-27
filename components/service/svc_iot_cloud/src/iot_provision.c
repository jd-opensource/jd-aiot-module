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

#define PROV_BUF_SIZE          1280   /* holds config URL / cert (legacy cap 1024) with headroom */
#define PROV_TOKEN_SIZE        128

static const char *TAG = "iot_prov";

static cJSON *parse_success_data(unsigned char *response, int len)
{
    /* 解析响应并校验成功状态及数据对象。 */
    cJSON *root = cJSON_ParseWithLength((const char *)response, (size_t)len);
    if (root == NULL || !cJSON_IsObject(root)) {
        joyinside_log_err(TAG, "Response is not JSON");
        cJSON_Delete(root);
        return NULL;
    }
    cJSON *code = cJSON_GetObjectItem(root, "code");
    if (!cJSON_IsString(code) || !code->valuestring ||
        strcmp(code->valuestring, "SUCCESS") != 0) {
        joyinside_log_err(TAG, "Response code not SUCCESS");
        cJSON_Delete(root);
        return NULL;
    }
    cJSON *data = cJSON_GetObjectItem(root, "data");
    if (!cJSON_IsObject(data)) {
        joyinside_log_err(TAG, "Response missing data");
        cJSON_Delete(root);
        return NULL;
    }
    /* 返回持有 data 的根节点，由调用方释放。 */
    return root;
}

static int public_config_cb(unsigned char *response, int len, void *user)
{
    /* 解析公共配置并保存接入点与证书申请地址。 */
    char **cert_url_out = (char **)user;
    int ret = -1;

    cJSON *root = parse_success_data(response, len);
    if (!root) {
        return -1;
    }
    cJSON *data = cJSON_GetObjectItem(root, "data");

    cJSON *ap = cJSON_GetObjectItem(data, PROV_KEY_ACCESSPOINT);
    if (!cJSON_IsString(ap) || !ap->valuestring) {
        joyinside_log_err(TAG, "Missing accesspoint url");
        goto done;
    }
    if (dev_info_set(KV_ACCESS_POINT_URL, ap->valuestring, (int)strlen(ap->valuestring) + 1) != ESP_OK) {
        joyinside_log_err(TAG, "Save accesspoint url failed");
        goto done;
    }

    cJSON *cert_url = cJSON_GetObjectItem(data, PROV_KEY_CERTOBTAIN);
    if (!cJSON_IsString(cert_url) || !cert_url->valuestring) {
        joyinside_log_err(TAG, "Missing cert obtain url");
        goto done;
    }
    if (cert_url_out) {
        *cert_url_out = (char *)app_mem_alloc_psram(strlen(cert_url->valuestring) + 1);
        if (*cert_url_out) {
            strcpy(*cert_url_out, cert_url->valuestring);
        }
    }
    ret = 0;

done:
    cJSON_Delete(root);
    return ret;
}

static int dev_cert_cb(unsigned char *response, int len, void *user)
{
    /* 校验证书响应并持久化设备证书材料。 */
    (void)user;
    int ret = -1;

    cJSON *root = parse_success_data(response, len);
    if (!root) {
        return -1;
    }
    cJSON *data = cJSON_GetObjectItem(root, "data");

    cJSON *did = cJSON_GetObjectItem(data, "did");
    cJSON *cert = cJSON_GetObjectItem(data, "deviceCertificate");
    cJSON *key = cJSON_GetObjectItem(data, "privateKey");
    if (!cJSON_IsString(did) || !did->valuestring ||
        !cJSON_IsString(cert) || !cert->valuestring ||
        !cJSON_IsString(key) || !key->valuestring) {
        joyinside_log_err(TAG, "Cert response missing did/cert/key");
        goto done;
    }

    if (dev_info_set(KV_DEV_DID, did->valuestring, (int)strlen(did->valuestring) + 1) != ESP_OK ||
        dev_info_set(KV_DEV_CERT, cert->valuestring, (int)strlen(cert->valuestring) + 1) != ESP_OK ||
        dev_info_set(KV_DEV_PRIVATE_KEY, key->valuestring, (int)strlen(key->valuestring) + 1) != ESP_OK) {
        joyinside_log_err(TAG, "Persist device cert material failed");
        goto done;
    }
    joyinside_log_info(TAG, "Device certificate activated");
    ret = 0;

done:
    cJSON_Delete(root);
    return ret;
}

static bool cert_material_present(char *scratch, int scratch_len)
{
    /* 检查证书、私钥和接入点地址是否齐备。 */
    return dev_info_get(KV_DEV_CERT, scratch, scratch_len) == ESP_OK &&
           dev_info_get(KV_DEV_PRIVATE_KEY, scratch, scratch_len) == ESP_OK &&
           dev_info_get(KV_ACCESS_POINT_URL, scratch, scratch_len) == ESP_OK;
}

esp_err_t iot_provision_ensure_cert(void)
{
    /* 分配工作缓冲并优先复用已有证书。 */
    char *scratch = (char *)app_mem_alloc_psram(PROV_BUF_SIZE);
    if (!scratch) {
        return ESP_ERR_NO_MEM;
    }

    esp_err_t status = ESP_OK;

    if (cert_material_present(scratch, PROV_BUF_SIZE)) {
        goto out;
    }

    /* 读取配网凭据并依次获取配置与设备证书。 */
    char cert_token[PROV_TOKEN_SIZE] = {0};
    if (dev_info_get(KV_CONFIG_REQUEST_URL, scratch, PROV_BUF_SIZE) != ESP_OK) {
        joyinside_log_warn(TAG, "No config-request URL; device not provisioned");
        status = ESP_ERR_NOT_FOUND;
        goto out;
    }
    if (dev_info_get(KV_CERT_TOKEN, cert_token, sizeof(cert_token)) != ESP_OK) {
        joyinside_log_warn(TAG, "No cert_token; cannot activate certificate");
        status = ESP_ERR_NOT_FOUND;
        goto out;
    }

    char *cert_url = NULL;
    if (iot_color_request(scratch, PROV_CONFIG_BODY, public_config_cb, &cert_url) != ESP_OK || !cert_url) {
        joyinside_log_err(TAG, "Public config request failed");
        app_mem_free(cert_url);
        status = ESP_FAIL;
        goto out;
    }

    char body[PROV_TOKEN_SIZE + 32];
    snprintf(body, sizeof(body), "{\"certToken\":\"%s\"}", cert_token);
    esp_err_t r = iot_color_request(cert_url, body, dev_cert_cb, NULL);
    free(cert_url);
    if (r != ESP_OK) {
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
