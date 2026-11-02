/*
 * iot_cloud.h — 基于 xcp_client 的 xiot 控制链路生命周期管理。
 * 从 NVS 读取 cert/key/url，构造连接 URL 并启动 xcp_client；
 * 客户端在本次启动期间由自身工作线程执行重连。
 */

#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

    /**
     * @brief 幂等启动 xiot 控制链路。
     * @note  应由任务调用，不应由事件回调调用；重复调用不执行操作。
     * @return ESP_OK、ESP_ERR_NOT_FOUND（未配网）、ESP_ERR_NO_MEM 或 ESP_FAIL。
     */
    esp_err_t iot_cloud_start(void);

    /**
     * @brief 停止客户端线程并清除 started/connected 状态。
     * @note 保留 xcp_client 对象及其引用的证书、私钥和 URL 缓冲，恢复时可直接重启，
     *       避免声学测试每次退出都重新分配和装载身份材料。
     * @return 无返回值。
     */
    void iot_cloud_stop(void);

    /**
     * @brief 查询 xcp_client 工作线程是否已启动。
     * @note  仅表示客户端正在运行，不表示链路已连接；暂停期间即使对象仍保留也返回 false。
     * @return true 表示工作线程已启动，false 表示工作线程未启动。
     */
    bool iot_cloud_is_started(void);

    /**
     * @brief 获取当前 xcp_client 句柄，首次成功启动前返回 NULL。
     * @note 句柄在暂停期间仍保留；调用方不得据此判断工作线程或链路状态。
     * @return xcp_client 句柄；尚未创建时返回 NULL。
     */
    void *iot_cloud_get_client(void);

    /**
     * @brief 查询控制链路是否已连接。
     * @note  与 iot_cloud_is_started() 不同；状态由 iot_cloud_set_connected() 更新。
     * @return true 表示链路已连接，false 表示链路已断开。
     */
    bool iot_cloud_is_connected(void);

    /**
     * @brief 记录控制链路连接状态。
     * @param[in] connected 非零表示 xcp 链路已连接。
     * @return 无返回值。
     */
    void iot_cloud_set_connected(bool connected);

#ifdef __cplusplus
}
#endif
