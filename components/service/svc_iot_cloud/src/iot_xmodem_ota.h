/*
 * iot_xmodem_ota.h — 通过 AT UART 升级外部主机 MCU 固件。
 * 先以 WRITE_OTA_START 通知主机固件就绪，主机请求 READ_OTA_START 后，
 * 通过 drv_at_uart 独占 XMODEM 模式发送镜像。
 *
 * 两种发送模式：
 *  - 固件 <= MCU_FW_LOCAL_MAX_SIZE：先下载至 /mcu，再以 XMODEM-128 发送文件；
 *  - 固件 > MCU_FW_LOCAL_MAX_SIZE：下载数据直接透传至 XMODEM，因 /mcu 无法容纳；
 *    使用 XMODEM-1K（1024 字节块）提升速度。握手帧的 crc32 为 0，因为下载完成前
 *    无法得到镜像 CRC；主机应使用同帧内的 MD5 校验。
 */

#ifndef __IOT_XMODEM_OTA_H__
#define __IOT_XMODEM_OTA_H__

#include <stdbool.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* 不超过该大小的固件暂存于 1M 的 /mcu 分区并从文件发送；更大的固件必须流式透传。 */
#define MCU_FW_LOCAL_MAX_SIZE  (1024 * 1024)

/**
 * @brief 初始化 XMODEM OTA 相关回调。
 * @note 由 svc_iot_cloud 初始化流程调用一次。
 * @return 无返回值。
 */
void iot_xmodem_ota_init(void);

/**
 * @brief 通知外部主机 MCU 固件已就绪。
 * @note 发送 WRITE_OTA_START；由 MCU 本地 OTA 调度任务调用。入队成功后由响应回调释放参数，
 *       入队失败时参数仍归调用方。
 * @param[in] user_data 堆上的 xiot_ota_param_t 指针；成功时所有权转移给本函数
 * @return 入队成功返回 0；参数为空或入队失败返回 -1
 */
int iot_xmodem_ota_start_at_protocol(void *user_data);

/**
 * @brief 启动大于 MCU_FW_LOCAL_MAX_SIZE 固件的流式透传 OTA。
 * @note 启动下载任务向环形缓冲供数，由 XMODEM 经 UART1 消费；WRITE_OTA_START 中 crc32=0，
 *       主机使用帧内 MD5 校验。仅接受大于本地上限的固件。由独立 mcu_stream 调度任务调用，
 *       后续资源由下载任务和 AT 握手流程持有。
 * @param[in] user_data 堆上的 xiot_ota_param_t 指针，返回 0 时转移所有权，返回 -1 时由调用方释放
 * @return 入队成功返回 0；参数、内存、任务创建或入队失败返回 -1
 */
int iot_xmodem_ota_stream_start(void *user_data);

/**
 * @brief 查询外部主机 XMODEM OTA 是否正在进行。
 * @note 从 WRITE_OTA_START 开始直至异步传输结束均返回 true；期间不得启动其他 OTA 或删除 /mcu 镜像。
 * @return true 表示 OTA 正在进行，false 表示当前空闲。
 */
bool iot_xmodem_ota_is_running(void);

#ifdef __cplusplus
}
#endif

#endif /* __IOT_XMODEM_OTA_H__ */
