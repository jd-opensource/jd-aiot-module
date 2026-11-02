/*
 * drv_at_uart.h — AT 控制协议驱动（UART1，115200）。
 *
 * 负责传输层（组帧/校验/RX 拼帧/等待响应的 TX）；
 * 命令语义由所属方的异步分发回调处理。
 * 帧：'A' 'T' | ver(2) | action_id(2) | payload_len(2) | payload | chksum(1)。
 * 同时负责：USB-JTAG 镜像、独占 XMODEM TX 模式、US673 LOTA 透传。
 */

#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

#define AT_UART_PAYLOAD_MAX          500 /*!< 每帧允许携带的最大负载字节数 */

    /**
     * @brief 等待命令响应时调用的回调。
     *
     * 每次发送仅调用一次：收到期望响应动作 ID 对应帧时传入响应负载，
     * 超时时传入 (NULL, 0)。持有 @p user_data 的调用方须在此释放，避免超时路径泄漏。
     *
     * @param[in] payload 响应负载；超时时为 NULL，仅在回调期间有效。
     * @param[in] len 响应负载字节数；超时时为 0。
     * @param[in] user_data 发送命令时传入的用户上下文。
     * @return 无返回值。
     */
    typedef void (*at_uart_rsp_cb_t)(const uint8_t *payload, uint16_t len, void *user_data);

    /**
     * @brief 对已排队命令执行发送前最终检查。
     *
     * AT TX 任务写帧前立即调用。返回 false 将取消命令，并以 (NULL, 0)
     * 完成响应回调。
     *
     * @param[in] user_data 发送命令时传入的用户上下文。
     * @return true 表示允许发送；false 表示取消发送。
     */
    typedef bool (*at_uart_pre_send_cb_t)(void *user_data);

    /**
     * @brief 分发主动上报帧或未匹配帧。
     *
     * @param[in] action_id 帧动作 ID。
     * @param[in] payload 帧负载，仅在回调期间有效。
     * @param[in] len 帧负载字节数。
     * @param[in] ctx 驱动初始化时配置的用户上下文。
     * @return 无返回值。
     */
    typedef void (*at_uart_async_cb_t)(uint16_t action_id, const uint8_t *payload, uint16_t len, void *ctx);

    /**
     * @brief AT UART 驱动配置。
     */
    typedef struct
    {
        at_uart_async_cb_t async_cb; /*!< 主动上报帧或未匹配帧的分发回调，可为 NULL。 */
        void *ctx;                   /*!< 传递给异步分发回调的用户上下文。 */
    } drv_at_uart_config_t;

    /**
     * @brief 安装 UART1 并启动 RX、TX 任务。
     *
     * @param[in] config 驱动配置，可按实现约定传入 NULL。
     * @return ESP_OK 表示初始化成功；ESP_ERR_INVALID_STATE 表示状态不允许；
     *         ESP_ERR_NO_MEM 表示内存不足；ESP_FAIL 表示其他初始化失败。
     */
    esp_err_t drv_at_uart_init(const drv_at_uart_config_t *config);

    /**
     * @brief 发送命令并可选等待匹配响应。
     *
     * @p rsp_cb 仅调用一次：收到匹配 @p rsp_action_id 的帧时调用，
     * 超时时以 (NULL, 0) 调用。
     *
     * @param[in] action_id 待发送帧的动作 ID。
     * @param[in] rsp_action_id 期望匹配的响应动作 ID。
     * @param[in] payload 待发送负载，可按长度约定传入 NULL。
     * @param[in] len 待发送负载字节数。
     * @param[in] timeout_ms 等待匹配响应的超时时间，单位为毫秒。
     * @param[in] rsp_cb 响应或超时回调，可按调用约定传入 NULL。
     * @param[in] user_data 传递给响应回调的用户上下文。
     * @return true 表示成功入队；false 表示参数或驱动状态不允许，或队列提交失败。
     */
    bool drv_at_uart_send(uint16_t action_id,
                                                uint16_t rsp_action_id,
                                                const uint8_t *payload,
                                                uint16_t len,
                                                uint32_t timeout_ms,
                                                at_uart_rsp_cb_t rsp_cb,
                                                void *user_data);

    /**
     * @brief 仅在发送前检查仍允许时发送命令。
     *
     * 响应约定同 drv_at_uart_send()。若 @p pre_send 取消已排队命令，
     * @p rsp_cb 将以 (NULL, 0) 调用一次。
     *
     * @param[in] action_id 待发送帧的动作 ID。
     * @param[in] rsp_action_id 期望匹配的响应动作 ID。
     * @param[in] payload 待发送负载，可按长度约定传入 NULL。
     * @param[in] len 待发送负载字节数。
     * @param[in] timeout_ms 等待匹配响应的超时时间，单位为毫秒。
     * @param[in] pre_send TX 写帧前执行的最终检查回调。
     * @param[in] rsp_cb 响应、超时或取消回调，可按调用约定传入 NULL。
     * @param[in] user_data 传递给发送前检查和响应回调的用户上下文。
     * @return true 表示成功入队；false 表示参数或驱动状态不允许，或队列提交失败。
     */
    bool drv_at_uart_send_guarded(uint16_t action_id,
                                                                uint16_t rsp_action_id,
                                                                const uint8_t *payload,
                                                                uint16_t len,
                                                                uint32_t timeout_ms,
                                                                at_uart_pre_send_cb_t pre_send,
                                                                at_uart_rsp_cb_t rsp_cb,
                                                                void *user_data);

    /**
     * @brief 发送无需跟踪响应的帧。
     *
     * XMODEM 传输期间禁止发送，避免主动 AT 帧破坏 XMODEM 字节流。
     *
     * @param[in] action_id 待发送帧的动作 ID。
     * @param[in] payload 待发送负载，可按长度约定传入 NULL。
     * @param[in] len 待发送负载字节数。
     * @return true 表示发送成功；false 表示参数或驱动状态不允许，或底层发送失败。
     */
    bool drv_at_uart_raw_send(uint16_t action_id, const uint8_t *payload, uint16_t len);

    /**
     * @brief 阻塞至 AT UART 中所有已排队 TX 字节均已发出。
     *
     * drv_at_uart_raw_send() 仅将数据复制到 TX 环形缓冲区；若刚发送的帧必须在
     * UART 时钟停止前完整上线路，则调用本函数。
     *
     * @return 无返回值。
     */
    void drv_at_uart_flush_tx(void);

    /**
     * @brief 通知 XMODEM 传输结果。
     *
     * 传输进入终态时由 RX 任务调用一次，此时驱动已退出 XMODEM 模式。
     *
     * @param[in] success true 表示传输成功；false 表示传输失败。
     * @param[in] ctx 注册完成回调时传入的用户上下文。
     * @return 无返回值。
     */
    typedef void (*at_uart_xmodem_done_cb_t)(bool success, void *ctx);

    /**
     * @brief 注册 XMODEM 完成回调。
     *
     * @param[in] cb 完成处理函数，NULL 表示清除回调。
     * @param[in] ctx 传递给完成处理函数的用户上下文。
     * @return 无返回值。
     */
    void drv_at_uart_set_xmodem_done_cb(at_uart_xmodem_done_cb_t cb, void *ctx);

    /**
     * @brief 准备 XMODEM 文件传输，但先不独占 UART。
     *
     * 打开镜像并使能发送器，但保持 AT 模式，使调用方仍可发送启动响应帧后再提交。
     * 不再提交的准备操作须调用 drv_at_uart_xmodem_abort() 撤销。
     *
     * @param[in] fireware_path 按需读取的固件镜像文件路径。
     * @param[in] fireware_size 固件镜像字节数。
     * @param[in] block_size XMODEM_BLOCK_SIZE（128）或 XMODEM_BLOCK_SIZE_1K（1024）。
     * @return ESP_OK 表示准备成功，随后可提交；ESP_ERR_INVALID_STATE 表示状态不允许；
     *         ESP_FAIL 表示准备失败且保持 AT 模式。
     */
    esp_err_t drv_at_uart_xmodem_prepare(const char *fireware_path, size_t fireware_size, size_t block_size);

    /**
     * @brief 为已准备的 XMODEM 传输提供流式数据块。
     *
     * 回调不得阻塞。
     *
     * @param[in] offset 数据块在镜像中的字节偏移。
     * @param[out] buffer 待填充的数据块缓冲区。
     * @param[in] len 应填充的字节数，始终为完整数据块长度。
     * @param[in] ctx 准备流式传输时传入的用户上下文。
     * @return XMODEM_BLOCK_READY 表示数据已填充；XMODEM_BLOCK_PENDING 表示数据尚未就绪；
     *         XMODEM_BLOCK_ERROR 表示数据源失败。
     */
    typedef int (*at_uart_xmodem_stream_cb_t)(uint32_t offset, uint8_t *buffer, size_t len, void *ctx);

    /**
     * @brief 准备从回调获取数据块的 XMODEM 传输。
     *
     * 准备、提交和中止约定同 drv_at_uart_xmodem_prepare()，但不打开文件；
     * 每个数据块由 @p cb 拉取，适用于固件过大而无法放入本地分区的流式升级。
     *
     * @param[in] fireware_size 固件镜像字节数。
     * @param[in] block_size XMODEM_BLOCK_SIZE（128）或 XMODEM_BLOCK_SIZE_1K（1024）。
     * @param[in] cb 数据块来源回调；NULL 表示禁用流式路径。
     * @param[in] ctx 传递给数据块来源回调的用户上下文。
     * @return ESP_OK 表示准备成功，随后可提交；ESP_ERR_INVALID_STATE 表示状态不允许；
     *         ESP_FAIL 表示准备失败且保持 AT 模式。
     */
    esp_err_t drv_at_uart_xmodem_prepare_stream(size_t fireware_size,
                                                size_t block_size,
                                                at_uart_xmodem_stream_cb_t cb,
                                                void *ctx);

    /**
     * @brief 提交已准备的 XMODEM 传输并独占 UART。
     *
     * 等 TX 发完以确保启动响应完整上线，清空 RX，并将 RX 任务切换到独占传输模式；
     * 完成回调触发前禁止 AT 发送。仅可在准备成功后调用。
     *
     * @return 无返回值。
     */
    void drv_at_uart_xmodem_commit(void);

    /**
     * @brief 中止已准备但未提交的 XMODEM 传输。
     *
     * 关闭 drv_at_uart_xmodem_prepare() 打开的发送器；无准备操作时不执行任何动作。
     *
     * @return 无返回值。
     */
    void drv_at_uart_xmodem_abort(void);

    /* ── US673 LOTA 桥接（原始透传）─────────────────────────────────────────────
     *
     * 通过原生 USB 链路桥接 PC 固件工具与 US673：启用期间，USB-JTAG RX 任务将 PC 原始字节
     * 转发到接收端（US673 驱动的 UART2）；反向由 US673 驱动写入
     * drv_at_uart_usj_write_raw()。所属服务负责连接两端。
     */

    /**
     * @brief 判断原始透传当前是否启用。
     *
     * @return true 表示启用原始透传；false 表示保持 AT 帧处理。
     */
    typedef bool (*drv_at_uart_raw_active_cb_t)(void);

    /**
     * @brief 接收原始透传中的 PC 字节。
     *
     * @param[in] data PC 发送的原始字节数据。
     * @param[in] len 原始字节数。
     * @return 无返回值。
     */
    typedef void (*drv_at_uart_raw_sink_cb_t)(const uint8_t *data, int len);

    /**
     * @brief 注册原始透传状态判断和字节接收回调。
     *
     * @param[in] active 原始透传状态判断回调；返回 true 时将 USB-JTAG 字节路由到 @p sink，
     *                   NULL 表示禁用原始透传。
     * @param[in] sink PC 原始字节接收回调；NULL 表示禁用原始透传。
     * @return 无返回值。
     */
    void drv_at_uart_set_raw_passthrough(drv_at_uart_raw_active_cb_t active, drv_at_uart_raw_sink_cb_t sink);

    /**
     * @brief 直接向 USB-JTAG 写入 US673 原始字节。
     *
     * 不添加 AT 帧。未安装 USB-JTAG 镜像时不执行任何动作。
     *
     * @param[in] data 待写入 USB-JTAG 的原始字节数据。
     * @param[in] len 待写入的字节数。
     * @return 无返回值。
     */
    void drv_at_uart_usj_write_raw(const uint8_t *data, int len);

#ifdef __cplusplus
}
#endif
