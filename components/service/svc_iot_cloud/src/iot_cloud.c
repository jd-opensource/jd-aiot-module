#include "iot_cloud.h"

#include <stdint.h>
#include <string.h>

#include "joyinside_log.h"

#include "app_mem.h"
#include "svc_dev_info.h"
#include "xcp_client.h"
#include "iot_msg.h"

/* cert/key/url 使用常驻 PSRAM 块：xcp_client 仅保存这些指针并在自身线程中使用，
   因此该内存块的生命周期必须覆盖客户端。 */
#define IOT_DEV_CERT_MAX   1024
#define IOT_DEV_KEY_MAX    512
#define IOT_URL_MAX        256
#define IOT_BUF_SIZE       (IOT_DEV_CERT_MAX + IOT_DEV_KEY_MAX + IOT_URL_MAX)
#define IOT_DID_MAX        64

static const char *TAG = "iot_cloud";

static void *s_ctx;      /* xcp_client 句柄；首次启动创建，暂停时保留供恢复复用 */
static char *s_buf;      /* 客户端引用的常驻 cert/key/url 内存块，生命周期与 s_ctx 一致 */
static bool s_started;   /* 客户端工作线程已启动；暂停 stop 后为 false */
static bool s_connected; /* 链路握手完成状态，由 iot_msg 的连接回调更新 */

bool iot_cloud_is_started(void)
{
    /* 返回云客户端启动状态。 */
    return s_started;
}

void *iot_cloud_get_client(void)
{
    /* 返回云客户端句柄。 */
    return s_ctx;
}

bool iot_cloud_is_connected(void)
{
    /* 返回云链路连接状态。 */
    return s_connected;
}

void iot_cloud_set_connected(bool connected)
{
    /* 更新云链路连接状态。 */
    s_connected = connected;
}

/**
 * @brief 停止云客户端工作线程并清除运行态。
 * @return 无返回值。
 */
void iot_cloud_stop(void)
{
    /* 句柄已创建时停止工作线程；空句柄无需处理。 */
    if (s_ctx)
    {
        xcp_client_stop(s_ctx);
    }
    /* stop 返回后线程已经 join，统一清除“已启动”和“已连接”两个运行态事实。 */
    s_connected = false;
    s_started = false;
}

/**
 * @brief 幂等启动或恢复云客户端工作线程。
 * @return ESP_OK 表示启动成功；ESP_ERR_NOT_FOUND 表示身份配置缺失；
 *         ESP_ERR_NO_MEM 表示内存不足；ESP_FAIL 表示客户端线程启动失败。
 */
esp_err_t iot_cloud_start(void)
{
    /* 检查重复启动并分配持久连接参数。 */
    if (s_started) {
        return ESP_OK;
    }
    /* 客户端对象已保留时仅恢复工作线程。 */
    if (s_ctx)
    {
        /* 工作线程恢复失败时向调用方返回启动失败。 */
        if (xcp_client_start(s_ctx) != 0)
        {
            return ESP_FAIL;
        }
        s_started = true;
        return ESP_OK;
    }

    s_buf = (char *)app_mem_alloc_psram(IOT_BUF_SIZE);
    if (!s_buf) {
        joyinside_log_err(TAG, "OOM allocating %d-byte cert buffer", IOT_BUF_SIZE);
        return ESP_ERR_NO_MEM;
    }
    memset(s_buf, 0, IOT_BUF_SIZE);

    /* 读取设备身份与证书配置。 */
    char *cert = s_buf;
    char *key  = s_buf + IOT_DEV_CERT_MAX;
    char *url  = s_buf + IOT_DEV_CERT_MAX + IOT_DEV_KEY_MAX;

    esp_err_t status = ESP_ERR_NOT_FOUND;

    if (dev_info_get(KV_DEV_CERT, cert, IOT_DEV_CERT_MAX) != ESP_OK ||
        dev_info_get(KV_DEV_PRIVATE_KEY, key, IOT_DEV_KEY_MAX) != ESP_OK ||
        dev_info_get(KV_ACCESS_POINT_URL, url, IOT_URL_MAX) != ESP_OK) {
        joyinside_log_warn(TAG, "xiot cert material absent; device not provisioned for control cloud");
        goto fail;
    }

    char did[IOT_DID_MAX] = {0};
    if (dev_info_get(KV_DEV_DID, did, sizeof(did)) != ESP_OK) {
        joyinside_log_warn(TAG, "No DID; cannot connect xiot cloud");
        goto fail;
    }

    uint32_t pid = 0;
    if (dev_info_get(KV_DEV_PID, (char *)&pid, sizeof(pid)) != ESP_OK) {
        joyinside_log_warn(TAG, "No PID; cannot connect xiot cloud");
        goto fail;
    }

    /* 未配置时使用默认特性版本 1。 */
    uint8_t feature_version = 1;
    if (dev_info_get(KV_DEV_FEATURE_VERSION, (char *)&feature_version, sizeof(feature_version)) != ESP_OK) {
        joyinside_log_warn(TAG, "No feature version; using default 1");
        feature_version = 1;
    }

    size_t used = strlen(url);
    snprintf(url + used, IOT_URL_MAX - used, "/%s/%u/%u", did, (unsigned)pid, (unsigned)feature_version);
    joyinside_log_info(TAG, "Connect xiot cloud url: %s", url);

    /* feature_version 的地址暂作 dev_type，客户端创建时立即复制。 */
    /* 创建并启动云客户端。 */
    s_ctx = xcp_client_new(did, (const char *)&feature_version, cert, key);
    if (!s_ctx) {
        joyinside_log_err(TAG, "xcp_client_new failed");
        status = ESP_ERR_NO_MEM;
        goto fail;
    }

    xcp_client_set_url(s_ctx, url, 0);
    xcp_client_register_notify(s_ctx, iot_msg_dispatch, iot_connect_cb, s_ctx);
    if (xcp_client_start(s_ctx) != 0) {
        joyinside_log_err(TAG, "xcp_client_start failed");
        xcp_client_delete(s_ctx);
        s_ctx = NULL;
        status = ESP_FAIL;
        goto fail;
    }

    s_started = true;
    return ESP_OK;

fail:
    /* 失败时释放持久缓冲区。 */
    app_mem_free(s_buf);
    s_buf = NULL;
    return status;
}
