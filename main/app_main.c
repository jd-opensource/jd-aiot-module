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

/* ============================ 固件入口 框架卡 ============================
 * 职责：开机后按固定顺序配置日志、挂载 SPIFFS、注册服务，再把控制权交给应用运行时
 *
 *   来源（入口 1）        关键链路（本模块）                            去向（出口 4）
 * ① 上电启动 ─► app_main ─┬─► app_main_configure_log ──────────────────► 日志
 *                        ├─► app_main_print_banner ────────────────────► 日志
 *                        ├─► app_runtime_init ─────────────────────────► 应用运行时
 *                        ├─► flash_mount_init ─────────────────────────► SPIFFS /v 与 /mcu
 *                        ├─► app_main_read_run_mode ─► app_main_register_services ─► 服务注册表
 *                        └─► app_runtime_run（不返回）
 *
 * [前置条件] 无；app_main 由 ESP-IDF 启动流程直接调用
 * 时序：配置日志 → 打印版本 → app_runtime_init → 挂载 SPIFFS → 读工作模式
 *       → 注册服务 → app_runtime_run
 * 文件职责：app_main.c 开机流程
 * ====================================================================== */

static const char *TAG = "app_main";

/* 挂载应用使用的数据 SPIFFS 分区："voice"（只读提示音镜像，挂在 /v，给 drv_us673
 * 播放提示音用）和 "mcu"（可写，挂在 /mcu，是外部主机固件走 XMODEM 桥接之前先落盘的地方）。
 * 挂载失败只记日志，不影响启动。 */
static void flash_mount_init(void)
{
    esp_vfs_spiffs_conf_t voice_conf = {
        .base_path = "/v",
        .partition_label = "voice",
        .max_files = 5,
        .format_if_mount_failed = false,
    };
    esp_err_t ret = esp_vfs_spiffs_register(&voice_conf);
    if (ret != ESP_OK)
    {
        joyinside_log_err(TAG, "Failed to mount voice SPIFFS (%s)", esp_err_to_name(ret));
    }

    esp_vfs_spiffs_conf_t mcu_conf = {
        .base_path = "/mcu",
        .partition_label = "mcu",
        .max_files = 3,
        .format_if_mount_failed = true,
    };
    ret = esp_vfs_spiffs_register(&mcu_conf);
    if (ret != ESP_OK)
    {
        joyinside_log_err(TAG, "Failed to mount mcu SPIFFS (%s)", esp_err_to_name(ret));
        return;
    }

    size_t total = 0, used = 0;
    if (esp_spiffs_info(voice_conf.partition_label, &total, &used) == ESP_OK)
    {
        joyinside_log_info(TAG, "Partition %s: total=%d used=%d free=%d",
                 voice_conf.partition_label, (int)total, (int)used, (int)(total - used));
    }
    if (esp_spiffs_info(mcu_conf.partition_label, &total, &used) == ESP_OK)
    {
        joyinside_log_info(TAG, "Partition %s: total=%d used=%d free=%d",
                 mcu_conf.partition_label, (int)total, (int)used, (int)(total - used));
    }
}

/* 设置日志级别并屏蔽 ESP-IDF 自身的噪声日志。 */
static void app_main_configure_log(void)
{
    /* 日志下限设为 VERBOSE，所有级别（V/D/I/W/E）都会打印。要单独静音某个模块，
     * 用 joyinside_log_set_level_tag(tag, level)，不要改这个全局下限。 */
    joyinside_log_set_level(JOYINSIDE_LOG_LEVEL_VERBOSE);

    /* 屏蔽 ESP-IDF 自身啰嗦的组件日志（nvs/wifi-D/esp_netif 等），只留业务日志。 */
    joyinside_log_silence_idf_noise();
}

/* 打印固件版本横幅。 */
static void app_main_print_banner(void)
{
    joyinside_log_info(TAG, "+------------------------------------------------+");
    joyinside_log_info(TAG, "|              JOYINSIDE DEVICE                  |");
    joyinside_log_info(TAG, "+------------------------------------------------+");
    joyinside_log_info(TAG, "| Firmware Version : %-27s |", FIRM_VERSION);
    joyinside_log_info(TAG, "| Hardware OEM    : %-27s |", HW_OEM);
    joyinside_log_info(TAG, "| Hardware Version : %-27s |", HW_VERSION);
    joyinside_log_info(TAG, "+------------------------------------------------+");
    joyinside_log_info(TAG, "Boot 'joyinside': starting runtime");
}

/* 读取 Flash 里保存的模组工作模式。0 是正式工作，1 是非远程控制模式
 * （按 0x0205 协议要关语音、关 WiFi，只收串口指令）；没写过或读失败时按 0 处理。 */
static int app_main_read_run_mode(void)
{
    int run_mode = 0;

    dev_info_get(KV_DEV_RUN_MODE, (char *)&run_mode, sizeof(run_mode));
    return run_mode;
}

/* 注册全部服务；注册顺序就是初始化和启动顺序，不能改。 */
static void app_main_register_services(int run_mode)
{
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
        /* 录音测试服务依赖 WiFi、AT 和基础音频都已就绪，所以排在三者之后。 */
        app_service_register(audio_record_service());
        app_service_register(svc_near_wake_service());
        app_service_register(ai_cloud_service());
        app_service_register(iot_service());
    }

    /* 被动诊断服务最后注册。 */
    app_service_register(svc_monitor_service());
}

void app_main(void)
{
    app_main_configure_log();
    app_main_print_banner();

    ESP_ERROR_CHECK(app_runtime_init());

    /* 本地初始化：服务启动前先把数据文件系统挂上。 */
    flash_mount_init();

    /* 服务接线：先读 Flash 里保存的工作模式，再按顺序注册服务。 */
    int run_mode = app_main_read_run_mode(); /* 模组工作模式，0 为正式工作，1 为只收串口指令 */
    app_main_register_services(run_mode);

    app_runtime_run();  /* 不会返回 */
}
