/*
 * iot_spec.h — xiot 物模型与 AT 控制面的桥接接口。
 * 下行云端请求由本机处理或转发至 MCU 主机；上行主机报告转换为 xiot 消息。
 * 相关逻辑运行于 xcp 工作线程和 AT UART 接收任务。
 */

#pragma once

#include <stdint.h>

#include "xcp_client.h"

#ifdef __cplusplus
extern "C"
{
#endif

    /**
     * @brief 创建全量通知轮询定时器并注册上行 AT 处理器。
     * @note 由 svc_iot_cloud 初始化流程调用一次。
     * @return 无。
     */
    void iot_spec_init(void);

    /**
     * @brief 处理云端读取属性 IQ 请求。
     * @note 在 xcp_client 工作线程运行；MCU 属性由主机回调应答。
     * @param[in] id      回复中原样返回的 IQ 标识
     * @param[in] params  已解析的属性读取参数
     * @return 无。
     */
    void iot_spec_prop_read(const char *id, xiot_query_read_prop_params_t *params);

    /**
     * @brief 处理云端写入属性 IQ 请求。
     * @param[in] id      回复中原样返回的 IQ 标识
     * @param[in] params  已解析的属性写入参数
     * @return 无。
     */
    void iot_spec_prop_write(const char *id, xiot_query_write_prop_params_t *params);

    /**
     * @brief 处理非 OTA 服务的云端动作调用 IQ 请求。
     * @note OTA（AC_SRV_OTA）由调用方处理；其他动作转发至 MCU 主机。
     * @param[in] id      回复中原样返回的 IQ 标识
     * @param[in] params  已解析的动作调用参数
     * @return 无。
     */
    void iot_spec_invoke_action(const char *id, xiot_query_action_params_t *params);

    /**
     * @brief 重置请求 MCU 主机上报全部属性的单次定时器。
     * @note 在连接建立及属性通知后调用，用于退避或重试。
     * @param[in] timeout_sec 距下次全量属性请求的秒数
     * @return 无。
     */
    void iot_spec_arm_notify_all(int32_t timeout_sec);

#ifdef __cplusplus
}
#endif
