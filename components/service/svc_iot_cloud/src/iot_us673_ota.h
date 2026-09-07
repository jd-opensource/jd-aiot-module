/*
 * iot_us673_ota.h — 通过 CIAS（UART2）升级 US673 固件。
 * 将 us673_ota 分区镜像逐帧通过 CIAS 0x05xx 推送至 US673，成功后重启。
 * 传输运行于独立工作任务。
 */

#ifndef __IOT_US673_OTA_H__
#define __IOT_US673_OTA_H__

#include <stdint.h>
#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 向 drv_us673 注册 CIAS OTA 入站帧处理器。
 * @note 在任何 OTA 触发前，由服务初始化流程调用一次。
 */
void iot_us673_ota_init(void);

/**
 * @brief 通过 CIAS 向 US673 推送 us673_ota 分区。
 * @note 签名匹配 joyinside_ota 的 us673_ota_start_fn；创建工作任务后立即返回，推送结束后设备重启。
 * @param[in] mcu_size 组合包头记录的 US673 固件字节数
 * @return 工作任务接管通道后返回 ESP_OK，否则返回启动错误
 */
esp_err_t iot_us673_ota_start(uint32_t mcu_size);

/**
 * @brief 查询 US673 CIAS OTA 是否正在进行。
 * @note 与 joyinside_ota_is_running() 配合，在整个组合 OTA 生命周期内拒绝重复请求。
 */
bool iot_us673_ota_is_running(void);

#ifdef __cplusplus
}
#endif

#endif /* __IOT_US673_OTA_H__ */
