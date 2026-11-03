/* AT 控制协议驱动（UART1，115200）：组帧、校验、拼帧和等响应发送。 */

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

    esp_err_t drv_at_uart_init(const drv_at_uart_config_t *config);

    bool drv_at_uart_send(uint16_t action_id,
                                                uint16_t rsp_action_id,
                                                const uint8_t *payload,
                                                uint16_t len,
                                                uint32_t timeout_ms,
                                                at_uart_rsp_cb_t rsp_cb,
                                                void *user_data);

    bool drv_at_uart_send_guarded(uint16_t action_id,
                                                                uint16_t rsp_action_id,
                                                                const uint8_t *payload,
                                                                uint16_t len,
                                                                uint32_t timeout_ms,
                                                                at_uart_pre_send_cb_t pre_send,
                                                                at_uart_rsp_cb_t rsp_cb,
                                                                void *user_data);

    bool drv_at_uart_raw_send(uint16_t action_id, const uint8_t *payload, uint16_t len);

    void drv_at_uart_flush_tx(void);

    /**
     * @brief 通知 XMODEM 传输结果。
     *
     * 传输结束（成功或失败）时由 RX 任务调用一次，此时驱动已退出 XMODEM 模式。
     *
     * @param[in] success true 表示传输成功；false 表示传输失败。
     * @param[in] ctx 注册完成回调时传入的用户上下文。
     * @return 无返回值。
     */
    typedef void (*at_uart_xmodem_done_cb_t)(bool success, void *ctx);

    void drv_at_uart_set_xmodem_done_cb(at_uart_xmodem_done_cb_t cb, void *ctx);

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

    void drv_at_uart_xmodem_commit(void);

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

    void drv_at_uart_set_raw_passthrough(drv_at_uart_raw_active_cb_t active, drv_at_uart_raw_sink_cb_t sink);

    void drv_at_uart_usj_write_raw(const uint8_t *data, int len);

#ifdef __cplusplus
}
#endif
