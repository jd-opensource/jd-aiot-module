/*
 * iot_property.h — xiot 物模型属性上报。
 * 将设备模块属性（固件与硬件信息、Wi-Fi 连接信息、扬声器）组装为
 * xiot 属性通知并发送。
 */

#pragma once

#include "esp_err.h"
#include "xiot_protocol.h"

#ifdef __cplusplus
extern "C"
{
#endif

    /**
     * @brief 将一组同模块属性合并为一条通知发送。
     * @param[in] client xcp_client 句柄。
     * @param[in] infos 属性标识数组。
     * @param[in] vals 与属性标识逐项对应的属性值数组。
     * @param[in] prop_count 本包包含的属性数量。
     * @return 发送成功返回 ESP_OK；参数、消息构造或发送失败时返回对应错误。
     */
    esp_err_t iot_property_notify_batch(void *client,
                                        xiot_prop_info_t *infos,
                                        xiot_prop_val_t *vals,
                                        int prop_count);

    /**
     * @brief 向 xiot 云端上报本设备的模块属性。
     * @note 可由 xcp_client 消息分派任务或属性上报定时器回调调用；客户端或 DID 不可用时不执行。
     * @param[in] client xcp_client 句柄
     * @return 无。
     */
    void iot_property_module_notify(void *client);

#ifdef __cplusplus
}
#endif
