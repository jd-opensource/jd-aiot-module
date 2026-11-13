#include "iot_cloud.h"

#include <stdint.h>
#include <string.h>

#include "joyinside_log.h"

#include "app_mem.h"
#include "svc_dev_info.h"
#include "xcp_client.h"
#include "iot_msg.h"

/* =========================== iot_cloud 框架卡 ===========================
 * 职责：用设备身份材料创建 xcp_client，启动或停止 xiot 控制链路的工作线程。
 *
 *   来源（入口 2）                    关键链路（本文件）                    去向（出口 2）
 * ① iot_service.c 启动 ─► iot_cloud_start ─[工作线程已在跑]─► 直接成功
 *                               ├─[客户端对象已保留]─► iot_start_again ──► 起工作线程 ─► 云连接
 *                               └─► iot_start_first_time ─┬─► 读 Flash 身份材料
 *                                                         ├─► 拼接入地址、建客户端、注册回调
 *                                                         └─► 起工作线程 ─► 云连接
 * ② iot_service.c 暂停 ─► iot_cloud_stop ─► 停工作线程 ─► 清"已启动/已连接"标记
 *
 * [前置条件] 首次启动要能从 Flash 读到证书、私钥、接入地址、DID 和 PID。
 * 时序：分配常驻缓冲区 → 读身份材料 → 拼接入地址 → 建客户端 → 起线程 → 标记已启动
 * 文件职责：iot_cloud.c 客户端启停与身份材料 | iot_msg.c 下行消息分派 | iot_service.c 服务注册
 * ======================================================================== */

/* xcp_client 只保存 cert/key/url 指针并在自己的线程里使用，所以这块内存要留到客户端销毁。 */
#define IOT_DEV_CERT_MAX            1024
#define IOT_DEV_KEY_MAX             512
#define IOT_URL_MAX                 256
#define IOT_BUF_SIZE                (IOT_DEV_CERT_MAX + IOT_DEV_KEY_MAX + IOT_URL_MAX)
#define IOT_FEATURE_VERSION_DEFAULT 1

/* 三段身份材料在常驻缓冲区里的起始下标。 */
#define IOT_CERT_OFFSET             0
#define IOT_KEY_OFFSET              (IOT_CERT_OFFSET + IOT_DEV_CERT_MAX)
#define IOT_URL_OFFSET              (IOT_KEY_OFFSET + IOT_DEV_KEY_MAX)

/* 云连接模块日志标签。 */
static const char *TAG = "iot_cloud";

static void *s_ctx;                 /* xcp_client 句柄；首次启动创建，暂停时保留供恢复复用。 */
static char *s_buf;                 /* 客户端引用的常驻身份材料缓冲区，保留到客户端销毁。 */
static bool s_started;              /* 客户端工作线程是否已启动；暂停后为 false。 */
static bool s_connected;            /* 链路握手是否完成，由 iot_msg 的连接回调更新。 */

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

/* 读一项设备信息，读不到返回 false。 */
static bool iot_read_kv(const char *key, char *dst, size_t size)
{
    return dev_info_get(key, dst, size) == ESP_OK;
}

/* 设备没有配网时打印一次告警，并返回统一的"找不到"错误。 */
static esp_err_t iot_material_absent(void)
{
    joyinside_log_warn(TAG, "xiot cert material absent; device not provisioned for control cloud");
    return ESP_ERR_NOT_FOUND;
}

/* 从 Flash 读证书、私钥、接入地址到常驻缓冲区，三项缺任何一项都结束启动。 */
static esp_err_t iot_load_material(char *block)
{
    char *cert = block + IOT_CERT_OFFSET; /* 设备证书写入区。 */
    char *key = block + IOT_KEY_OFFSET;   /* 设备私钥写入区。 */
    char *url = block + IOT_URL_OFFSET;   /* 接入地址写入区。 */

    if (!iot_read_kv(KV_DEV_CERT, cert, IOT_DEV_CERT_MAX))
    {
        return iot_material_absent();
    }
    if (!iot_read_kv(KV_DEV_PRIVATE_KEY, key, IOT_DEV_KEY_MAX))
    {
        return iot_material_absent();
    }
    if (!iot_read_kv(KV_ACCESS_POINT_URL, url, IOT_URL_MAX))
    {
        return iot_material_absent();
    }
    return ESP_OK;
}

/* 读 DID、PID 和特性版本；特性版本可以不配，缺失时用默认值。 */
static esp_err_t iot_load_device_params(char *did, size_t did_size, uint32_t *pid,
                                        uint8_t *feature_version)
{
    /* DID 参与拼接入地址，读不到就结束启动。 */
    if (dev_info_get(KV_DEV_DID, did, did_size) != ESP_OK)
    {
        joyinside_log_warn(TAG, "No DID; cannot connect xiot cloud");
        return ESP_ERR_NOT_FOUND;
    }

    /* PID 参与拼接入地址，读不到就结束启动。 */
    if (dev_info_get(KV_DEV_PID, (char *)pid, sizeof(*pid)) != ESP_OK)
    {
        joyinside_log_warn(TAG, "No PID; cannot connect xiot cloud");
        return ESP_ERR_NOT_FOUND;
    }

    /* 特性版本读不到时按默认值处理，不影响连云。 */
    if (dev_info_get(KV_DEV_FEATURE_VERSION, (char *)feature_version, sizeof(*feature_version)) != ESP_OK)
    {
        joyinside_log_warn(TAG, "No feature version; using default 1");
        *feature_version = IOT_FEATURE_VERSION_DEFAULT;
    }
    return ESP_OK;
}

/* 在接入地址后追加设备路径：/<did>/<pid>/<特性版本>。 */
static void iot_build_url(char *url, const char *did, uint32_t pid, uint8_t feature_version)
{
    size_t used = strlen(url); /* 接入地址当前长度，用来定位追加位置。 */

    snprintf(url + used, IOT_URL_MAX - used, "/%s/%u/%u", did, (unsigned)pid,
             (unsigned)feature_version);
    joyinside_log_info(TAG, "Connect xiot cloud url: %s", url);
}

/* 分配并清零常驻身份材料缓冲区，失败返回 NULL。 */
static char *iot_buf_alloc(void)
{
    char *block = (char *)app_mem_alloc_psram(IOT_BUF_SIZE); /* 证书、私钥、接入地址共用这块内存。 */

    if (!block)
    {
        joyinside_log_err(TAG, "OOM allocating %d-byte cert buffer", IOT_BUF_SIZE);
        return NULL;
    }
    memset(block, 0, IOT_BUF_SIZE);
    return block;
}

/* 释放常驻身份材料缓冲区。 */
static void iot_buf_release(void)
{
    if (s_buf)
    {
        app_mem_free(s_buf);
        s_buf = NULL;
    }
}

/* 首次启动失败：释放常驻缓冲区，把错误码带回调用方。 */
static esp_err_t iot_start_fail(esp_err_t status)
{
    iot_buf_release();
    return status;
}

/* 恢复暂停时保留的客户端对象，只重起工作线程。 */
static esp_err_t iot_start_again(void)
{
    /* 工作线程起不来时把失败原样带回。 */
    if (xcp_client_start(s_ctx) != 0)
    {
        return ESP_FAIL;
    }

    s_started = true;
    return ESP_OK;
}

/* 建客户端、注册回调和起工作线程；起不来要销毁句柄，避免下次被当成可恢复的客户端。 */
static esp_err_t iot_connect_client(const char *did, uint8_t *feature_version)
{
    /* 第 1 步：建客户端，注册下行消息和连接状态回调。
     * dev_type 只在 XCP_KEY_PAIR_MODE 下参与握手，语义是设备型号 URN；当前模式不编译该分支。
     * 这里把特性版本格式化成真实字符串，避免把单字节地址当 C 字符串交给 strdup。 */
    char dev_type[8];
    snprintf(dev_type, sizeof(dev_type), "%u", (unsigned)feature_version);
    s_ctx = xcp_client_new(did, dev_type, s_buf + IOT_CERT_OFFSET,
                           s_buf + IOT_KEY_OFFSET);
    if (!s_ctx)
    {
        joyinside_log_err(TAG, "xcp_client_new failed");
        return ESP_ERR_NO_MEM;
    }
    xcp_client_set_url(s_ctx, s_buf + IOT_URL_OFFSET, 0);
    xcp_client_register_notify(s_ctx, iot_msg_dispatch, iot_connect_cb, s_ctx);

    /* 第 2 步：起工作线程。 */
    if (xcp_client_start(s_ctx) != 0)
    {
        joyinside_log_err(TAG, "xcp_client_start failed");
        xcp_client_delete(s_ctx);
        s_ctx = NULL;
        return ESP_FAIL;
    }
    return ESP_OK;
}

/* 首次启动：读身份材料 → 拼地址 → 建客户端 → 注册回调 → 起线程，失败时释放缓冲区。 */
static esp_err_t iot_start_first_time(void)
{
    char did[DEV_DID_MAX_LEN] = { 0 };                     /* 设备唯一标识，xcp_client_new 会立即复制。 */
    uint32_t pid = 0;                                      /* 设备产品标识，拼进接入地址。 */
    uint8_t feature_version = IOT_FEATURE_VERSION_DEFAULT; /* 特性版本，未配置时用默认值。 */
    esp_err_t status = ESP_OK;                             /* 启动结果，失败时由 iot_start_fail 带出。 */

    /* 第 1 步：分配常驻缓冲区，读证书、私钥和接入地址。 */
    s_buf = iot_buf_alloc();
    if (!s_buf)
    {
        return ESP_ERR_NO_MEM;
    }
    status = iot_load_material(s_buf);
    if (status != ESP_OK)
    {
        return iot_start_fail(status);
    }

    /* 第 2 步：读 DID、PID 和特性版本。 */
    status = iot_load_device_params(did, sizeof(did), &pid, &feature_version);
    if (status != ESP_OK)
    {
        return iot_start_fail(status);
    }

    /* 第 3 步：拼出带设备路径的接入地址。 */
    iot_build_url(s_buf + IOT_URL_OFFSET, did, pid, feature_version);

    /* 第 4 步：建客户端、注册回调并起工作线程，失败时释放常驻缓冲区。 */
    status = iot_connect_client(did, &feature_version);
    if (status != ESP_OK)
    {
        return iot_start_fail(status);
    }

    /* 第 5 步：标记工作线程已启动。 */
    s_started = true;
    return ESP_OK;
}

/**
 * @brief 停止云客户端工作线程并清除运行标记。
 * @return 无返回值。
 */
void iot_cloud_stop(void)
{
    /* 句柄已创建时停止工作线程；空句柄无需处理。 */
    if (s_ctx)
    {
        xcp_client_stop(s_ctx);
    }

    /* stop 返回后线程已经退出，统一清除"已启动""已连接"两个标记。 */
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
    /* 重复启动：工作线程已经在跑时直接返回成功。 */
    if (s_started)
    {
        return ESP_OK;
    }

    /* 客户端对象在暂停时保留，这里只重起工作线程。 */
    if (s_ctx)
    {
        return iot_start_again();
    }

    return iot_start_first_time();
}
