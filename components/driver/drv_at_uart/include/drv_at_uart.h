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
extern "C" {
#endif

#define AT_UART_PAYLOAD_MAX  500   /*!< 每帧最大 payload 字节数 */

/**
 * @brief  等待命令响应时使用的回调
 *
 * @note   每次发送仅调用一次：收到 rsp_action_id 对应帧时传入响应 payload，
 *         超时时传入 (NULL, 0)。持有 user_data 的调用方须在此释放，避免超时路径泄漏。
 */
typedef void (*at_uart_rsp_cb_t)(const uint8_t *payload, uint16_t len, void *user_data);

/**
 * @brief  对已排队命令执行可选的发送前最终检查
 *
 * @note   AT TX 任务写帧前立即调用。返回 false 将取消命令，并以 (NULL, 0)
 *         完成 rsp_cb。
 */
typedef bool (*at_uart_pre_send_cb_t)(void *user_data);

/**
 * @brief  分发主动上报帧或未匹配帧的异步回调
 *
 * @param[in]  action_id  帧动作 ID
 * @param[in]  payload    帧 payload（仅在回调期间有效）
 * @param[in]  len        payload 长度
 * @param[in]  ctx        drv_at_uart_config_t 中的 ctx
 */
typedef void (*at_uart_async_cb_t)(uint16_t action_id, const uint8_t *payload, uint16_t len, void *ctx);

/**
 * @brief  驱动配置
 */
typedef struct {
    at_uart_async_cb_t async_cb;   /*!< 未匹配帧的分发回调，可为 NULL */
    void              *ctx;        /*!< 传给 async_cb */
} drv_at_uart_config_t;

/**
 * @brief  安装 UART1 并启动 RX、TX 任务
 *
 * @return  ESP_OK、ESP_ERR_INVALID_STATE、ESP_ERR_NO_MEM 或 ESP_FAIL
 */
esp_err_t drv_at_uart_init(const drv_at_uart_config_t *config);

/**
 * @brief  发送命令并可选等待匹配响应
 *
 * @note   rsp_cb 仅调用一次：收到匹配 rsp_action_id 的帧时调用，
 *         超时时以 (NULL, 0) 调用。
 *
 * @return  成功入队返回 true；长度非法或队列满返回 false
 */
bool drv_at_uart_send(uint16_t action_id, uint16_t rsp_action_id, const uint8_t *payload,
                      uint16_t len, uint32_t timeout_ms, at_uart_rsp_cb_t rsp_cb, void *user_data);

/**
 * @brief  仅当 @p pre_send 在 TX 时仍允许才发送命令
 *
 * @note   响应约定同 drv_at_uart_send()。若 @p pre_send 取消已排队命令，
 *         rsp_cb 将以 (NULL, 0) 调用一次。
 */
bool drv_at_uart_send_guarded(uint16_t action_id, uint16_t rsp_action_id,
                              const uint8_t *payload, uint16_t len,
                              uint32_t timeout_ms, at_uart_pre_send_cb_t pre_send,
                              at_uart_rsp_cb_t rsp_cb, void *user_data);

/**
 * @brief  发送无需跟踪响应的帧
 *
 * @note   XMODEM 传输期间禁止发送（返回 false），避免主动 AT 帧破坏 XMODEM 字节流。
 *
 * @return  发送成功返回 true；长度非法或处于 XMODEM 模式返回 false
 */
bool drv_at_uart_raw_send(uint16_t action_id, const uint8_t *payload, uint16_t len);

/**
 * @brief  阻塞至 AT UART 中所有已排队 TX 字节均已发出
 *
 * @note   raw_send() 仅复制到 TX 环形缓冲区；若刚发送的帧必须在 UART 时钟停止前
 *         完整上线路，则调用本函数（如 esp_deep_sleep_start() 前，避免截断 SLEEP 响应）。
 */
void drv_at_uart_flush_tx(void);

/**
 * @brief  XMODEM 传输完成回调
 *
 * @note   传输进入终态时由 RX 任务调用一次（此时驱动已退出 XMODEM 模式）；
 *         供云端层上报 OTA 结果，以实现依赖倒置。
 */
typedef void (*at_uart_xmodem_done_cb_t)(bool success, void *ctx);

/**
 * @brief  注册 XMODEM 完成回调
 *
 * @param[in]  cb   完成处理函数，NULL 表示清除
 * @param[in]  ctx  回传给 @p cb 的不透明指针
 */
void drv_at_uart_set_xmodem_done_cb(at_uart_xmodem_done_cb_t cb, void *ctx);

/**
 * @brief  准备 XMODEM 传输，但暂不接管 UART
 *
 * @note   打开镜像并使能发送器，但保持 AT 模式，使调用方仍可发送启动响应帧后再提交。
 *         不再提交的准备操作须调用 drv_at_uart_xmodem_abort() 撤销。
 *
 * @param[in]  fireware_path   镜像文件（按需读取）
 * @param[in]  fireware_size   镜像字节数
 * @param[in]  block_size      XMODEM_BLOCK_SIZE (128) 或 XMODEM_BLOCK_SIZE_1K (1024)
 *
 * @return  ESP_OK（随后调用 drv_at_uart_xmodem_commit()）、ESP_ERR_INVALID_STATE 或 ESP_FAIL（保持 AT 模式）
 */
esp_err_t drv_at_uart_xmodem_prepare(const char *fireware_path, size_t fireware_size, size_t block_size);

/**
 * @brief  为已准备的 XMODEM 传输提供流式数据块
 *
 * @note   向 @p buffer 填入 @p len 字节并返回 XMODEM_BLOCK_READY；流数据尚未就绪时
 *         返回 XMODEM_BLOCK_PENDING，数据源失败时返回 XMODEM_BLOCK_ERROR。回调不得阻塞。
 *
 * @param[in]  offset   数据块在镜像中的字节偏移
 * @param[out] buffer   待填充的数据块缓冲区
 * @param[in]  len      填充字节数（始终为完整数据块）
 * @param[in]  ctx      drv_at_uart_xmodem_prepare_stream() 传入的不透明上下文
 * @return xmodem_block_result_t
 */
typedef int (*at_uart_xmodem_stream_cb_t)(uint32_t offset, uint8_t *buffer, size_t len, void *ctx);

/**
 * @brief  准备从回调获取数据块的 XMODEM 传输
 *
 * @note   准备/提交/中止约定同 drv_at_uart_xmodem_prepare()，但不打开文件，
 *         每个数据块由 @p cb 拉取。用于升级透传：固件过大无法放入本地分区时，
 *         直接从网络下载流式传输数据块。
 *
 * @param[in]  fireware_size   镜像字节数
 * @param[in]  block_size      XMODEM_BLOCK_SIZE (128) 或 XMODEM_BLOCK_SIZE_1K (1024)
 * @param[in]  cb              数据块来源；NULL 表示禁用流式路径
 * @param[in]  ctx             回传给 @p cb
 *
 * @return  ESP_OK（随后调用 drv_at_uart_xmodem_commit()）、ESP_ERR_INVALID_STATE 或 ESP_FAIL（保持 AT 模式）
 */
esp_err_t drv_at_uart_xmodem_prepare_stream(size_t fireware_size, size_t block_size,
                                            at_uart_xmodem_stream_cb_t cb, void *ctx);

/**
 * @brief  提交已准备的 XMODEM 传输并接管 UART
 *
 * @note   排空 TX（确保启动响应完整上线路）、清空 RX，并将 RX 任务切换到独占传输模式；
 *         完成回调触发前禁止 AT 发送。仅可在准备成功后调用。
 */
void drv_at_uart_xmodem_commit(void);

/**
 * @brief  中止已准备但未提交的 XMODEM 传输
 *
 * @note   关闭 drv_at_uart_xmodem_prepare() 打开的发送器；无准备操作时不执行任何动作。
 */
void drv_at_uart_xmodem_abort(void);

/* ── US673 LOTA 桥接（原始透传）─────────────────────────────────────────────
 *
 * 通过原生 USB 链路桥接 PC 固件工具与 US673：启用期间，USB-JTAG RX 任务将 PC 原始字节
 * 转发到接收端（US673 驱动的 UART2）；反向由 US673 驱动写入
 * drv_at_uart_usj_write_raw()。所属服务负责连接两端。
 */

/**
 * @brief  判断原始透传当前是否启用
 */
typedef bool (*drv_at_uart_raw_active_cb_t)(void);

/**
 * @brief  原始透传启用时接收 PC 原始字节
 */
typedef void (*drv_at_uart_raw_sink_cb_t)(const uint8_t *data, int len);

/**
 * @brief  注册原始透传状态判断和字节接收回调
 *
 * @param[in]  active  返回 true 时将 USB-JTAG 字节原样路由到 @p sink；NULL 表示禁用
 * @param[in]  sink    接收 PC 原始字节；NULL 表示禁用
 */
void drv_at_uart_set_raw_passthrough(drv_at_uart_raw_active_cb_t active, drv_at_uart_raw_sink_cb_t sink);

/**
 * @brief  直接向 USB-JTAG 写入原始字节（US673->PC 桥接方向）
 *
 * @note   不添加 AT 帧。未安装 USB-JTAG 镜像时不执行任何动作。
 *
 * @param[in]  data  待写入字节
 * @param[in]  len   字节数
 */
void drv_at_uart_usj_write_raw(const uint8_t *data, int len);

#ifdef __cplusplus
}
#endif
