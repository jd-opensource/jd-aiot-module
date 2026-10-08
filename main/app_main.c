#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "joyinside_log.h"
#include "version.h"
#include "esp_spiffs.h"

#include "app_runtime.h"
#include "app_service.h"
#include "app_system.h"
#include "svc_dev_info.h"
#include "svc_wifi.h"
#include "svc_ble.h"
#include "svc_audio.h"
#include "svc_audio_record.h"
#include "svc_near_wake.h"
#include "at_uart_service.h"
#include "ai_cloud.h"
#include "iot_service.h"
#include "svc_monitor.h"

static const char *TAG = "app_main";

/* 挂载应用使用的数据 SPIFFS 分区："voice"（只读提示音镜像，挂在 /v，
   供 drv_us673 提示音播放使用）和 "mcu"（可写，挂在 /mcu，是外部主机固件
   下载到 XMODEM 桥接之前的落盘区域）。挂载失败仅记录日志，不致命。
   移植自参考工程的 flash_mount_init()；属于设备的本地（服务启动前）初始化层。 */
static void flash_mount_init(void)
{
    esp_vfs_spiffs_conf_t voice_conf = {
        .base_path = "/v",
        .partition_label = "voice",
        .max_files = 5,
        .format_if_mount_failed = false,
    };
    esp_err_t ret = esp_vfs_spiffs_register(&voice_conf);
    if (ret != ESP_OK) {
        joyinside_log_err(TAG, "Failed to mount voice SPIFFS (%s)", esp_err_to_name(ret));
    }

    esp_vfs_spiffs_conf_t mcu_conf = {
        .base_path = "/mcu",
        .partition_label = "mcu",
        .max_files = 3,
        .format_if_mount_failed = true,
    };
    ret = esp_vfs_spiffs_register(&mcu_conf);
    if (ret != ESP_OK) {
        joyinside_log_err(TAG, "Failed to mount mcu SPIFFS (%s)", esp_err_to_name(ret));
        return;
    }

    size_t total = 0, used = 0;
    if (esp_spiffs_info(voice_conf.partition_label, &total, &used) == ESP_OK) {
        joyinside_log_info(TAG, "Partition %s: total=%d used=%d free=%d",
                 voice_conf.partition_label, (int)total, (int)used, (int)(total - used));
    }
    if (esp_spiffs_info(mcu_conf.partition_label, &total, &used) == ESP_OK) {
        joyinside_log_info(TAG, "Partition %s: total=%d used=%d free=%d",
                 mcu_conf.partition_label, (int)total, (int)used, (int)(total - used));
    }
}

void app_main(void)
{
    /* 日志下限设为 VERBOSE，所有级别（V/D/I/W/E）都会打印。如需单独静音
       某个模块，请使用 joyinside_log_set_level_tag(tag, level)，不要改动
       这个全局下限。 */
    joyinside_log_set_level(JOYINSIDE_LOG_LEVEL_VERBOSE);
    /* 屏蔽 ESP-IDF 自身啰嗦的组件日志（nvs/wifi-D/esp_netif/...），
       只保留项目业务日志的详细输出。见 joyinside_log.c。 */
    joyinside_log_silence_idf_noise();

    joyinside_log_info(TAG, "+------------------------------------------------+");
    joyinside_log_info(TAG, "|              JOYINSIDE DEVICE                  |");
    joyinside_log_info(TAG, "+------------------------------------------------+");
    joyinside_log_info(TAG, "| Firmware Version : %-27s |", FIRM_VERSION);
    joyinside_log_info(TAG, "| Hardware OEM    : %-27s |", HW_OEM);
    joyinside_log_info(TAG, "| Hardware Version : %-27s |", HW_VERSION);
    joyinside_log_info(TAG, "+------------------------------------------------+");
    joyinside_log_info(TAG, "Boot 'joyinside': starting runtime");

    ESP_ERROR_CHECK(app_runtime_init());

    /* 本地初始化：在服务启动前挂载数据文件系统（提示音播放和 OTA 下载
       都需要用到）。 */
    flash_mount_init();

    /* 读取 Flash 中保存的模组工作模式：0 为正式工作，1 为非远程控制模式，
       非远程控制模式按 0x0205 协议要求关闭语音、关闭 WIFI，只接收串口指令。
       未写入过或读取失败时 run_mode 保持 0，按正式工作处理。 */
    int run_mode = 0;
    dev_info_get(KV_DEV_RUN_MODE, (char *)&run_mode, sizeof(run_mode));

    /* 服务接线：由应用决定存在哪些服务。注册顺序即为初始化/启动顺序。 */
    app_service_register(app_system_service());
    app_service_register(svc_dev_info_service());
    /* 正式工作模式才装载联网、配网与语音业务。 */
    if (run_mode == 0)
    {
        app_service_register(svc_wifi_service());
        app_service_register(svc_ble_service());
        app_service_register(svc_audio_service());
    }
    app_service_register(svc_at_uart_service());
    /* 正式工作模式才装载对话、云连接与录音测试业务。 */
    if (run_mode == 0)
    {
        /* 录音测试服务依赖Wi-Fi、AT和基础音频均已就绪，因此在三者之后注册。 */
        app_service_register(audio_record_service());
        app_service_register(svc_near_wake_service());
        app_service_register(ai_cloud_service());
        app_service_register(iot_service());
    }
    app_service_register(svc_monitor_service());  /* 被动诊断服务：最后注册 */

    app_runtime_run();  /* 不会返回 */
}
