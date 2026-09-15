/*
 * at_uart_service.h — AT UART 服务公共接口。
 * 本服务独占 drv_at_uart，并为其他服务负责的命令提供回调注册入口。
 * 命令表分别位于 at_commands.c 和 at_factory.c。
 */

#pragma once

#include "app_service.h"
#include "drv_at_uart.h"

#ifdef __cplusplus
extern "C"
{
#endif

/**
 * @brief 获取用于注册的服务生命周期描述符。
 * @return AT UART 服务的静态生命周期描述符。
 */
const app_service_t *svc_at_uart_service(void);

/**
 * @brief 注册 MCU 主机上行物模型帧处理器。
 *
 * svc_iot_cloud 负责桥接，但帧由本服务接收。属性变更、事件触发和属性通知
 * （0x0301～0x0303）转发给 @p cb；传入 NULL 可清除处理器。
 *
 * @param[in] cb 在 drv_at_uart 接收任务中调用的处理器，或 NULL。
 * @param[in] ctx 回传给 @p cb 的不透明指针。
 * @return 无返回值。
 */
void svc_at_uart_set_spec_handler(at_uart_async_cb_t cb, void *ctx);

/**
 * @brief 注册 MCU 主机 READ_OTA_START 请求处理器。
 *
 * 与物模型处理器相同，该回调作为依赖注入入口；READ_OTA_START（0x0802）
 * 转发给 @p cb，传入 NULL 可清除处理器。
 *
 * @param[in] cb 在 drv_at_uart 接收任务中调用的处理器，或 NULL。
 * @param[in] ctx 回传给 @p cb 的不透明指针。
 * @return 无返回值。
 */
void svc_at_uart_set_ota_handler(at_uart_async_cb_t cb, void *ctx);

/**
 * @brief 注册对话及音频联动命令处理器。
 *
 * 对话和音频命令（0x0405/0x0406/0x0409/0x040a/0x040b/0x040E）转发给
 * @p cb，由回调自行发送 AT 响应；传入 NULL 可清除处理器。
 *
 * @param[in] cb 在 drv_at_uart 接收任务中调用的处理器，或 NULL。
 * @param[in] ctx 回传给 @p cb 的不透明指针。
 * @return 无返回值。
 */
void svc_at_uart_set_dialogue_handler(at_uart_async_cb_t cb, void *ctx);

/** 产测（0x0Fxx）使用的 US673 操作回调集。 */
typedef struct
{
    int (*factory_audio)(int mode, void *ctx);       /*!< 切换产测音频模式：0=关闭，1=1kHz，2=静音，3=回环。 */
    int (*play_prompt)(const char *uri, void *ctx);  /*!< 按 URI 播放提示音。 */
    void (*us673_passthrough)(void *ctx);            /*!< 进入 US673 LOTA 透传桥接。 */
    void (*set_dialogue_mode)(int mode, void *ctx);  /*!< 设置对话模式：0=单轮，1=多轮。 */
} svc_at_uart_factory_ops_t;

/**
 * @brief 注册产测 US673 操作回调。
 * @param[in] ops 回调集，内部复制；传入 NULL 可清除。
 * @param[in] ctx 回传给各回调的不透明指针。
 * @return 无返回值。
 */
void svc_at_uart_set_factory_ops(const svc_at_uart_factory_ops_t *ops, void *ctx);

#ifdef __cplusplus
}
#endif
