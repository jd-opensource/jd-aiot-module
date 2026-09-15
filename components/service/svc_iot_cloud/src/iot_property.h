/*
 * iot_property.h — xiot 物模型属性上报。
 * 将设备模块属性（固件与硬件信息、Wi-Fi 连接信息、扬声器）组装为
 * xiot 属性通知并发送。
 */

#pragma once

#ifdef __cplusplus
extern "C"
{
#endif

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
