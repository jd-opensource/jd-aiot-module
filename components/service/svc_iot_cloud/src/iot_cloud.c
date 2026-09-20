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
#define IOT_DEV_CERT_MAX 1024
#define IOT_DEV_KEY_MAX 512
#define IOT_URL_MAX 256
#define IOT_BUF_SIZE (IOT_DEV_CERT_MAX + IOT_DEV_KEY_MAX + IOT_URL_MAX)
#define IOT_DID_MAX 64

/* 云连接模块日志标签。 */
static const char *TAG = "iot_cloud";

static void *s_ctx;      /* xcp_client 句柄；首次启动创建，暂停时保留供恢复复用。 */
static char *s_buf;      /* 客户端引用的常驻 cert/key/url 内存块，生命周期与 s_ctx 一致。 */
static bool s_started;   /* 客户端工作线程是否已启动；暂停后为 false。 */
static bool s_connected; /* 链路握手是否完成，由 iot_msg 的连接回调更新。 */

/**
 * @brief 查询云客户端工作线程是否已启动。
 * @return true 表示已启动；false 表示未启动。
 */
bool iot_cloud_is_started(void)
{
    return s_started;
}

/**
 * @brief 获取云客户端句柄。
 * @return 已创建的客户端句柄；尚未创建时返回 NULL。
 */
void *iot_cloud_get_client(void)
{
    return s_ctx;
}

/**
 * @brief 查询云链路是否已连接。
 * @return true 表示已连接；false 表示未连接。
 */
bool iot_cloud_is_connected(void)
{
    return s_connected;
}

/**
 * @brief 更新云链路连接状态。
 * @param[in] connected true 表示已连接；false 表示已断开。
 * @return 无返回值。
 */
void iot_cloud_set_connected(bool connected)
{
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

    /* stop 返回后线程已经 join，统一清除“已启动”和“已连接”状态。 */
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
    /* 已启动时直接返回，避免重复创建工作线程。 */
    if (s_started)
    {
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

    /* 常驻参数缓冲区分配失败时结束启动。 */
    if (!s_buf)
    {
        joyinside_log_err(TAG, "OOM allocating %d-byte cert buffer", IOT_BUF_SIZE);
        return ESP_ERR_NO_MEM;
    }

    memset(s_buf, 0, IOT_BUF_SIZE);

    /* cert 指向缓冲区内的设备证书区域。 */
    char *cert = s_buf;
    /* key 指向缓冲区内的设备私钥区域。 */
    char *key = s_buf + IOT_DEV_CERT_MAX;
    /* url 指向缓冲区内的接入地址区域。 */
    char *url = s_buf + IOT_DEV_CERT_MAX + IOT_DEV_KEY_MAX;

    /* status 保存失败路径返回给调用方的错误码。 */
    esp_err_t status = ESP_ERR_NOT_FOUND;

    /* 子条件：证书、私钥或接入地址任一项读取失败。 */
    if (dev_info_get(KV_DEV_CERT, cert, IOT_DEV_CERT_MAX) != ESP_OK ||
        dev_info_get(KV_DEV_PRIVATE_KEY, key, IOT_DEV_KEY_MAX) != ESP_OK ||
        dev_info_get(KV_ACCESS_POINT_URL, url, IOT_URL_MAX) != ESP_OK)
    {
        joyinside_log_warn(TAG, "xiot cert material absent; device not provisioned for control cloud");
        goto fail;
    }

    /* did 保存设备唯一标识。 */
    char did[IOT_DID_MAX] =
    {
        0
    };

    /* DID 读取失败时无法构造云连接地址。 */
    if (dev_info_get(KV_DEV_DID, did, sizeof(did)) != ESP_OK)
    {
        joyinside_log_warn(TAG, "No DID; cannot connect xiot cloud");
        goto fail;
    }

    /* pid 保存设备产品标识。 */
    uint32_t pid = 0;

    /* PID 读取失败时无法构造云连接地址。 */
    if (dev_info_get(KV_DEV_PID, (char *)&pid, sizeof(pid)) != ESP_OK)
    {
        joyinside_log_warn(TAG, "No PID; cannot connect xiot cloud");
        goto fail;
    }

    /* feature_version 保存设备特性版本，未配置时使用默认值 1。 */
    uint8_t feature_version = 1;

    /* 特性版本读取失败时保留默认值。 */
    if (dev_info_get(KV_DEV_FEATURE_VERSION, (char *)&feature_version, sizeof(feature_version)) != ESP_OK)
    {
        joyinside_log_warn(TAG, "No feature version; using default 1");
        feature_version = 1;
    }

    /* used 保存接入地址当前长度，用于追加设备路径。 */
    size_t used = strlen(url);
    snprintf(url + used, IOT_URL_MAX - used, "/%s/%u/%u", did, (unsigned)pid, (unsigned)feature_version);
    joyinside_log_info(TAG, "Connect xiot cloud url: %s", url);

    /* feature_version 的地址暂作 dev_type，客户端创建时立即复制。 */
    s_ctx = xcp_client_new(did, (const char *)&feature_version, cert, key);

    /* 客户端对象创建失败时按内存不足处理。 */
    if (!s_ctx)
    {
        joyinside_log_err(TAG, "xcp_client_new failed");
        status = ESP_ERR_NO_MEM;
        goto fail;
    }

    xcp_client_set_url(s_ctx, url, 0);
    xcp_client_register_notify(s_ctx, iot_msg_dispatch, iot_connect_cb, s_ctx);

    /* 客户端线程启动失败时销毁对象并进入统一失败清理。 */
    if (xcp_client_start(s_ctx) != 0)
    {
        joyinside_log_err(TAG, "xcp_client_start failed");
        xcp_client_delete(s_ctx);
        s_ctx = NULL;
        status = ESP_FAIL;
        goto fail;
    }

    s_started = true;
    return ESP_OK;

fail:
    /* 失败时释放长期使用缓冲区。 */
    app_mem_free(s_buf);
    s_buf = NULL;
    return status;
}
