/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#include "esp_log_level.h"
#include "joyinside_err.h"
#include "joyinside_log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <dirent.h>
#include <unistd.h>
#include <errno.h>

#include <esp_err.h>
#include <esp_system.h>
#include <nvs_flash.h>
#include <esp_mac.h>
#include <esp_partition.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"

//#include "joyinside_player.h"
#include "audio.h"

#include "esp_efuse.h"

#include "esp_spiffs.h"
#include "esp_ota_ops.h"
#include "esp_image_format.h"

#define _USE_MATH_DEFINES
#include <math.h>
#define _USE_MATH_DEFINES

#include "joyinside_event.h"
#include "joyinside_kv.h"

#include "state.h"

#include "wifi_manager.h"

//#include "esp_board_init.h"
#include "board.h"
#include "lcd_nv3002b.h"

#include "joyinside.h"

#include "joyinside_timer.h"
#include "joyinside_time.h"

#include "battery.h"
#include "cloud.h"
#include "dev_info.h"
#include "timestamp_calc.h"
#include "voiceprint.h"

#include "uart_handler.h"
#include "protocol.h"
#include "device_timer.h"

#include "opus_encodec_decodec.h"

#include "resource_download.h"

#include "version.h"

#include "joyinside_book.h"
#include "prox_wakeup_udp.h"
#include "rms_config.h"

#include "joyinside_global.h"
#include "cron_alarm.h"
#include "spec_protocol.h"


#include "hal_log.h"

#include "esp_console.h"

#define JOYINSIDE_WAKEUP_EVENT  0x10000

void ntp_init();
void ntp_restart(void);

extern bool app_audio_asr_prompt();

static void wifi_scan_timer_start(void);
static void wifi_scan_timer_stop(void);
static void all_log_set(int log_level);
static void console_repl_start(void);

#define ERROR_MAX_CONT         9
//static int post_error_cont = 0;
//static void *g_cloud = NULL;

#define CHAT_TIMEOUT (15*1000)          //15s
#ifdef CONFIG_VENDOR_XIANGSHAN
#undef CHAT_TIMEOUT
#define CHAT_TIMEOUT (2*60*1000)          //2m
#endif

extern int joyinside_cloud_tts_rb_reset();

void audio_chat_exit(int voice_notify)
{
    if (!chat_status_get()) {
        return;
    }
    joyinside_log_info("Voice chat exit.");

    chat_capture_set(false);
    chat_status_set(false);

    if(_global->chat_timer) {
        joyinside_timer_stop(_global->chat_timer); 
    }

    #if 1
    if (joyinside_book_is_process()) {
        joyinside_log_debug(">>>>> book continue");
        voice_notify = -1;
        audio_wakeup_book_continue();
    }
    #endif

    #if 0
    if (!joyinside_book_is_download()) {        
        joyinside_cloud_chat_audio_finish();
        joyinside_cloud_chat_interrupt();
    }
    #endif

    if (voice_notify >= 0) {
        app_audio_play_reset();
        _global->notify_voice_num = voice_notify;
        joyinside_set_event(JOYINSIDE_EVENT_CHAT_EXIT);
    }
}

static void chat_timeout(joyinside_timer_t *timer, void *param)
{
    if (!chat_status_get()) {
        return;
    }
    joyinside_log_debug("Chat time out.");
    if (joyinside_book_is_download() || joyinside_book_is_playing()) {        
        audio_chat_exit(-1);
        return;
    }
    
    int voice_notify = 0;
    if (chat_persistent_dialogue_get() <= 0) {
        voice_notify = -1;
    }
    audio_chat_exit(voice_notify);
}

#ifdef CONFIG_VENDOR_MEILING
#include "voice_exit_0_16k.h"
#endif

static bool file_exists(const char* path) {
    struct stat st;
    return (stat(path, &st) == 0);
}

static void flash_mount_init()
{
    esp_vfs_spiffs_conf_t voice_conf = {
        .base_path = "/v",              // 文件系统的挂载点
        .partition_label = "voice",         // 使用分区表中第一个子类型为 'spiffs' 的分区
        .max_files = 5,                     // 同时打开的最大文件数
        .format_if_mount_failed = false,    // 如果挂载失败，自动格式化分区
    };

    // 挂载SPIFFS分区
    esp_err_t ret = esp_vfs_spiffs_register(&voice_conf);
    if (ret != ESP_OK) {
        joyinside_log_err("Failed to mount voice SPIFFS (%s)", esp_err_to_name(ret));
        return;
    }

    esp_vfs_spiffs_conf_t mcu_conf = {
        .base_path = "/mcu",              // 文件系统的挂载点
        .partition_label = "mcu",         // 使用分区表中第一个子类型为 'spiffs' 的分区
        .max_files = 3,                     // 同时打开的最大文件数
        .format_if_mount_failed = true,    // 如果挂载失败，自动格式化分区
    };

    // 挂载SPIFFS分区
    ret = esp_vfs_spiffs_register(&mcu_conf);
    if (ret != ESP_OK) {
        joyinside_log_err("Failed to mount mcu SPIFFS (%s)", esp_err_to_name(ret));
        return;
    }

    // 可选：获取分区信息并打印
    size_t total = 0, used = 0;
    ret = esp_spiffs_info(voice_conf.partition_label, &total, &used);
    if (ret == ESP_OK) {
        joyinside_log_info("Partition %s size: total: %d, used: %d, free: %d",
                           voice_conf.partition_label,
                           total,
                           used,
                           total - used);
    }
    ret = esp_spiffs_info(mcu_conf.partition_label, &total, &used);
    if (ret == ESP_OK) {
        joyinside_log_info("Partition %s size: total: %d, used: %d, free: %d",
                           mcu_conf.partition_label,
                           total,
                           used,
                           total - used);
    }

#ifdef CONFIG_VENDOR_MEILING
    int need_write = 0;
    FILE *fp = fopen("/v/d/voice_exit_0.wav", "r");
    if (!fp) {
        joyinside_log_info("Not find the voice_exit_0.");
        need_write = 1;
    } else {
        struct stat st = {0x00};
        fstat(fileno(fp), &st);
        if (st.st_size != voice_exit_0_wav_len) {
            joyinside_log_info("The voice_exit_0 is %ld, not the fireware len %ld", 
                    st.st_size, voice_exit_0_wav_len);
            need_write = 1;
        }
        fclose(fp);
    }

    if (!need_write) {
        return;
    }    

    joyinside_log_info("Not find the voice exit wav, need write to flash.");
    fp = fopen("/v/d/voice_exit_0.wav", "wb");
    int len = voice_exit_0_wav_len, w = 0;
    while (len > w) {
        w += fwrite(voice_exit_0_wav + w, 1, 32, fp);
    }
    fclose(fp);
#endif

    return;
}

static void wake_up_process(int state, void *arg)
{
    //Clear the input data
    //app_audio_record_reset();
    //Clear the output data
    protocol_write_wakeup_status();
    alarm_play_stop();

    if (wifi_manager_is_connected()) {
        if (joyinside_cloud_is_connected()) {
            goto wifi_and_joyinside_cloud_ready;
        } else {
            int ret = joyinside_cloud_connect();
            if (ret == JOYINSIDE_OK || ret == JOYINSIDE_ERR_BUSY) {
                 goto wifi_and_joyinside_cloud_ready;
            } else {
                joyinside_log_debug(">>>>joyinside cloud connect failed.");
                goto wifi_or_cloud_failed;
            }
        }
    } else {
        joyinside_log_debug(">>>>Wifi not connect.");
        goto wifi_or_cloud_failed;
    }

wifi_and_joyinside_cloud_ready:
    if (joyinside_book_is_download() || joyinside_book_is_playing()) {
        audio_book_stop();
    }

    app_audio_play_reset();
    reset_chat_wakeup_timer();

    if (chat_status_get()) {
        joyinside_cloud_chat_audio_finish();
        joyinside_cloud_chat_interrupt();
        if (file_exists("/v/d/I_here2.wav")) {
            app_audio_play_prompt_wav("file://v/d/I_here2.wav");
        } else if (file_exists("/v/d/I_here.wav")) {
            app_audio_play_prompt_wav("file://v/d/I_here.wav");
        } else {
            joyinside_log_err("Not the I_here and I_here2 wav files");
        }
        
    } else {
        joyinside_cloud_chat_update();
        chat_status_set(true);       
        app_audio_play_prompt_wav("file://v/d/I_comeon.wav");
    }  
    return;

wifi_or_cloud_failed:
    app_audio_play_prompt_wav("file://v/d/wifi_connect_failed.wav");
    audio_chat_exit(-1);
    return;
}

const uint32_t caps[] = {
    MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT,
    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
};

void print_mem(char *msg)
{
    joyinside_log_info("%s meminfo: free(internal: %u, %u %u), largets(%u), stack(%u).", msg,
            heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
            heap_caps_get_free_size(MALLOC_CAP_8BIT), 
            esp_get_free_heap_size(),
            heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
            uxTaskGetStackHighWaterMark(NULL));
    joyinside_log_info("%s meminfo: min(%u, %u), largest(%u, %u)", msg,
        heap_caps_get_minimum_free_size(caps[0]),
        heap_caps_get_minimum_free_size(caps[1]),
        heap_caps_get_largest_free_block(caps[0]),
        heap_caps_get_largest_free_block(caps[1]));   
}

#define GLOBAL_TIMER_RESET_SEC 10
static void global_timer(joyinside_timer_t *timer, void *param)
{
    req_notify_all(GLOBAL_TIMER_RESET_SEC);
    joyinside_timer_reset(timer, 10*1000);
}

/* 系统监控任务:独立低优先级任务周期打印内存统计。
 * 重要:严禁在此调用 print_task(esp_gmf_oal_sys_get_real_time_stats)。
 * 该统计函数内部有大量超宽 UTF-8 表格 ESP_LOGI,格式化栈消耗极大,
 * 即便 24K 栈也会被撑爆(CANARY 报 sys_mon 栈溢出);且栈溢出会踩坏
 * 相邻 PSRAM 堆元数据,表现为 print_mem 遍历堆时 LoadProhibited(曾被
 * 误判为 heap corruption)。CPU 统计属纯调试功能,非生产必需,故移除。
 * 仅保留轻量安全的 print_mem。 */
extern void print_tasks_info(void);
extern void print_socket_info(void);
static void sys_monitor_task(void *param)
{
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(10 * 1000));
        print_mem("monitor");
        //print_tasks_info();
            print_socket_info();
    }
    vTaskDeleteWithCaps(NULL);
    return;
}

static void joyinside_info_check(int event, void *params)
{
    info_status_t state = devinfo_check();
    switch ( state ) {
    case JOYINSIDE_INFO_STATE_SUCCESS:
        joyinside_log_info("The devinfo all ready, start to connect wifi and cloud.");
        joyinside_set_event(JOYINSIDE_EVENT_START_WIFI_CONNECT);
        //system_status_set(JOYINSIDE_SYSTEM_STATUES_CONFIGED_NOT_WIFI);
        break;

    case JOYINSIDE_INFO_STATE_NOT_WIFI:
        joyinside_log_info("The devinfo not the wifi infomart. start ble configure.");
        joyinside_set_event(JOYINSIDE_EVENT_START_BLE);
        //system_status_set(JOYINSIDE_SYSTEM_STATUES_NOT_CONFIG);
        break;

    case JOYINSIDE_INFO_STATE_NOT_XIOT_INFO: //need bind or disable XioT
        joyinside_log_info("Not find the xiot info.");
        joyinside_set_event(JOYINSIDE_EVENT_START_BLE);
        //system_status_set(JOYINSIDE_SYSTEM_STATUES_NOT_CONFIG);
        break;

    case JOYINSIDE_INFO_STATE_NOT_JOYINSIDE_INFO:
    case JOYINSIDE_INFO_STATE_NOT_XIOT_PID:
        joyinside_log_info("The system not has the runing info. Wait uart info.");
        system_status_set(JOYINSIDE_SYSTEM_STATUS_WAIT_UART_INFO);
        break;
#if 0
    case JOYINSIDE_INFO_STATE_NOT_BOTID:
        joyinside_log_info("Not find the botid, start to proper init.");
        joyinside_set_event(JOYINSIDE_EVENT_PROPARE_INIT);
        break;
#endif
    case JOYINSIDE_INFO_STATE_NOT_DID:
    case JOYINSIDE_INFO_STATE_UNKONW:
    default:
        joyinside_log_err("Error in info check(%d), Please check the system log. And restart it.", state);
        board_enable(false);
        esp_restart();
        break;    
    }
    return;
}

static void wifi_connect_start(int event, void *params)
{
    //afe_init(afe_status_process, NULL);
    wifi_manager_init();  
    joyinside_cloud_init(NULL, NULL);
    joyinside_iot_cloud_init();    

    prox_wakeup_udp_init();

    if (wifi_manager_is_connected() || wifi_manager_is_connecting()) {
        return;
    }
    if (_global->fisrt)
        app_audio_play_prompt_wav("file://v/d/wifi_connecting.wav");

    char ssid[WIFI_SSID_MAX_LEN + 1] = {0x00}, psk[WIFI_PASSWORD_MAX_LEN + 1] = {0x00};
    if (get_info_by_key(JOYINSIDE_KV_SSID, ssid, sizeof(ssid)) != JOYINSIDE_OK) {
        joyinside_log_warn("Get the wifi ssid error int wifi connect start.");
        joyinside_set_event(JOYINSIDE_EVENT_INFO_CHECK);
        return;
    }
    int ret = get_info_by_key(JOYINSIDE_KV_PSK, psk, sizeof(psk));
    ssid[WIFI_SSID_MAX_LEN] = '\0';
    psk[WIFI_PASSWORD_MAX_LEN] = '\0';
    
    //TBD. check the connect reset to set the event.
    wifi_manager_connect(ssid, (ret == JOYINSIDE_OK) ? psk : NULL);

    system_status_set(JOYINSIDE_SYSTEM_STATUES_CONFIGED_NOT_WIFI);

    return;
}

static void wifi_connect_stop(int event, void *params)
{
    joyinside_log_info("Stop the wifi connect.");
    wifi_manager_disconnect();
    return;
}

extern void ble_stop();
void ble_config_timeout(joyinside_timer_t *t, void *p)
{
    joyinside_log_err(" BLE configure timeout.");
    system_status_set(JOYINSIDE_SYSYTEM_STATUES_UNKONW);

    //ble_stop();
    joyinside_set_event(JOYINSIDE_EVENT_STOP_BLE);
    joyinside_timer_stop(t);

    app_audio_play_prompt_wav("file://v/d/wifi_connect_failed.wav");
    
}

extern void ble_start(unsigned char mac[6], char *did, uint32_t pid, uint16_t model_id, joyinside_timer_t *timer);
static void ble_config_start(int event, void *params)
{
    if (_global->state == JOYINSIDE_SYSTEM_STATUES_NOT_CONFIG) {
        return;
    }
    wifi_scan_timer_start();
    app_audio_play_prompt_wav("file://v/d/please_connect.wav");

    print_mem("ble start 1");
    unsigned char btmac[6] = {0x00};
    ESP_ERROR_CHECK(esp_read_mac(btmac, ESP_MAC_BT));
    uint32_t pid = 0;
    uint16_t model_id = 0;
    if (get_info_by_key(JOYINSIDE_KV_DEV_PID, (char *)&pid, sizeof(pid)) != JOYINSIDE_OK) {
        joyinside_log_err("Get device pid in start ble configure.");
    }
    if (get_info_by_key(JOYINSIDE_KV_DEV_MODEL_ID, (char *)&model_id, sizeof(model_id)) != JOYINSIDE_OK ) {
        joyinside_log_warn("Get device model id error.");
    }
    #define CONFIG_TIMEOUT_SEC (30*60)
    joyinside_timer_t *config_timer = joyinside_timer_create("conf_timer", CONFIG_TIMEOUT_SEC * 1000, ble_config_timeout, NULL);
    if (!config_timer) {
        joyinside_log_err("Create config timeout timer failed.");
    }

    ble_start(btmac, did_get(), pid, model_id, config_timer);
    print_mem("ble start 2");
    system_status_set(JOYINSIDE_SYSTEM_STATUES_NOT_CONFIG);
    _global->fisrt = 1;
    return;
}

static void ble_config_stop(int event, void *params)
{
    joyinside_log_info("Stop ble server.");
    wifi_scan_timer_stop();
    ble_stop();
    return;
}

static void net_ready(int event, void *params)
{
    if (event == JOYINSIDE_EVENT_NTP_SYNC_SUCCESS) {
        protocol_write_time(NULL, 0, NULL);
    } else {
        ntp_restart();
        #define TIMESTAMP_LIMIT 1750219200 //2025.6.18 12:00:00
        uint64_t timestamp = joyinside_get_timestamp_sec();
        if (timestamp < TIMESTAMP_LIMIT) {
            joyinside_log_warn("Not the time, wait the ntp time.");   
            return;
        }
    } 

    if (_global->state == JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_CLOUDED ||
        _global->state >= JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_AND_INIT) {
        //do nothing.
        joyinside_log_debug("net ready but not do something, status: %d", _global->state);
        return;
    }

    cron_alarm_init();
    
    //WIFI Ready
    system_status_set(JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_AND_INIT);
    joyinside_set_event(JOYINSIDE_EVENT_PROPARE_INIT);
    return;
}

static void connect_cloud()
{
    if (joyinside_iot_cloud_is_connected()) {
        return;
    }
    system_status_set(JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_NOT_CLOUD);
    //Start to connect IOT
    if (joyinside_iot_cloud_start() != JOYINSIDE_OK) {
        joyinside_set_event(JOYINSIDE_EVENT_INFO_CHECK);
    }

    //Start to connect JoyInside AI cloud
    int ret = joyinside_cloud_connect();
    if (ret == JOYINSIDE_ERR_INVALID_ARG) {
        joyinside_set_event(JOYINSIDE_EVENT_INFO_CHECK); 
    } 
}

#define REQUESET_TRY_MAX 5
#define TMP_MAX_LEN 1024
extern int request_public_config(char *url, char **devcert_url);
extern int request_dev_cert(char *token, char *url);
extern int request_botid(char *acccesskey_id, char *accesskey_secert, char *did, char *vendorid);
void prepare_init_task(void *p)
{
    int n_event = -1, try_times = 0;;
    char *dev_cert_url = NULL;
    char *tmp = (char *)heap_caps_malloc(TMP_MAX_LEN, MALLOC_CAP_SPIRAM);
    if ( !tmp ) {
        joyinside_log_err("OOM at alloc(%d) url buffer int prepare init.", TMP_MAX_LEN);
        //usleep(10);
        vTaskDelay(pdMS_TO_TICKS(500));
        n_event = JOYINSIDE_EVENT_PROPARE_INIT;
        goto prepare_init_task_end;
    }

    //request iot info
    if ((get_info_by_key(JOYINSIDE_KV_ACCESS_POINT_URL, tmp, TMP_MAX_LEN) != JOYINSIDE_OK) ||
        (get_info_by_key(JOYINSIDE_KV_DEV_DID, tmp, TMP_MAX_LEN) != JOYINSIDE_OK) ||
        (get_info_by_key(JOYINSIDE_KV_DEV_CERT, tmp, TMP_MAX_LEN) != JOYINSIDE_OK) ||
        (get_info_by_key(JOYINSIDE_KV_DEV_PRIVATE_KEY, tmp, TMP_MAX_LEN) != JOYINSIDE_OK)) {

            memset(tmp, 0x00, TMP_MAX_LEN);
        if (get_info_by_key(JOYINSIDE_KV_CONFIG_REQUEST_URL, tmp, TMP_MAX_LEN) != JOYINSIDE_OK) {
            joyinside_log_err("Get config request url error.");
            n_event = JOYINSIDE_EVENT_INFO_CHECK;//not find bind info, jump the info check
            goto prepare_init_task_end;
        }
        print_mem("init task");
        try_times = 0;
        while ( try_times++ < REQUESET_TRY_MAX) {
            if (request_public_config(tmp, &dev_cert_url) == JOYINSIDE_OK ) {
                break;
            }
            joyinside_log_err("Request public config %d times error.", try_times);
        }
        if (dev_cert_url == NULL) {
            joyinside_log_err("Request public config error.");
            n_event = JOYINSIDE_EVENT_AI_CLOUD_CONNECT_ERR;
            goto prepare_init_task_end;
        }
        joyinside_log_info("Request dev_cert_url: %s", dev_cert_url?dev_cert_url:"NULL");

        if (dev_cert_url && cert_token_get()) {
            joyinside_log_debug("Need to request dev cert.");
            if (request_dev_cert(cert_token_get(), dev_cert_url) != JOYINSIDE_OK) {
                joyinside_log_err("Failed to request the dev cert");
                n_event = JOYINSIDE_EVENT_PROPARE_INIT;
                goto prepare_init_task_end;
            }
        } else {
            joyinside_log_err("not the dev_cert_url or token.");
            n_event = JOYINSIDE_EVENT_PROPARE_INIT;//not find bind info, jump the info check
            goto prepare_init_task_end;
        }

        print_mem("init task2");
    }
    #if 1
    //request bot id
    if (get_info_by_key(JOYINSIDE_KV_JOYINSIDE_BOTID, tmp, TMP_MAX_LEN) != JOYINSIDE_OK) {
        char accesskey_id[64] = {0x00}, accesskey_secert[64] = {0x00}, vendorid[32] = {0x00};
        if (get_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_ID, accesskey_id, sizeof(accesskey_id)) != JOYINSIDE_OK) {
            joyinside_log_err("Get accesskey_id error.");
            n_event = JOYINSIDE_EVENT_INFO_CHECK; //not find bind info, jump the info check
            goto prepare_init_task_end;
        }
        if (get_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_SECERT, accesskey_secert, sizeof(accesskey_secert)) != JOYINSIDE_OK) {
            joyinside_log_err("Get accesskey_id error.");
            n_event = JOYINSIDE_EVENT_INFO_CHECK; //not find bind info, jump the info check
            goto prepare_init_task_end;
        }
        if (get_info_by_key(JOYINSIDE_KV_JOYINSIDE_VENDORID, vendorid, sizeof(vendorid)) != JOYINSIDE_OK ) {
            joyinside_log_err("Get accesskey_id error.");
            n_event = JOYINSIDE_EVENT_INFO_CHECK; //not find bind info, jump the info check
            goto prepare_init_task_end;
        }
        try_times = 0;
        while (try_times++ < REQUESET_TRY_MAX) {
            if (request_botid(accesskey_id, accesskey_secert, did_get(), vendorid) == JOYINSIDE_OK) {
                break;
            }
            joyinside_log_err("Request botid %d times error.", try_times);
        }
        if (get_info_by_key(JOYINSIDE_KV_JOYINSIDE_BOTID, tmp, TMP_MAX_LEN) != JOYINSIDE_OK) {
            joyinside_log_err("Request botid error, do not request the botid, start to connect.");
            n_event = JOYINSIDE_EVENT_AI_CLOUD_CONNECT_ERR;
            goto prepare_init_task_end;
        }
    }
    #endif

    n_event = JOYINSIDE_EVENT_CONNECT_CLOUD;
    if (_global->fisrt) {
        app_audio_play_prompt_wav("file://v/d/net_connect_success.wav");
        _global->fisrt = 0;
    }

prepare_init_task_end:
    if (tmp) {
        heap_caps_free(tmp);
    }
    if (n_event != -1) {
        joyinside_set_event(n_event);
    }
    if (dev_cert_url) {
        free(dev_cert_url);
    }
    vTaskDeleteWithCaps(NULL);
    return;
}

static void joyinside_prepare_init(int event, void *params)
{
    print_mem("joyinside_prepare_init");
#if 0
    prepare_init_task(NULL);
#else
#define INIT_TASK_STACK (8*1024)  
   // int ret = xTaskCreate(prepare_init_task, "init_task", INIT_TASK_STACK, NULL, 4, NULL);
    int ret = xTaskCreatePinnedToCoreWithCaps(prepare_init_task, "init_task", 
            4 * 1024, NULL, 4, NULL, tskNO_AFFINITY, MALLOC_CAP_INTERNAL);
    if (ret != pdPASS) {
        print_mem("init task failed");
        joyinside_log_err("Create proare init task error: %d", ret);
    }
    print_mem("joyinside_prepare_init 2");
    return;
#endif
}

extern void joyinside_cloud_want_disconect();

static void joyinside_cloud_connected(int event, void *params)
{
    //joyinside_cloud_audio_send_start();
    joyinside_log_info("joyinside cloud connected.");
    vp_on_ws_connected();
    joyinside_cloud_chat_update();
}

static void joyinside_cloud_disconnected(int event, void *params)
{
    if (chat_status_get()) {
        joyinside_cloud_connect();
    } else {
        joyinside_cloud_disconnect();
    }
}

static void joyinside_cloud_connect_err(int event, void *paams)
{
    if ( chat_status_get() ) {
        audio_chat_exit(-1);
        app_audio_play_prompt_wav("file://v/d/wifi_connect_failed.wav");
    }
}

static void xiot_cloud_connected(int event, void *params)
{
    system_status_set(JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_CLOUDED);
    protocol_req_notify_all();
    vp_on_xiot_connected();
    // if (_global->fisrt) {
    //     app_audio_play_prompt_wav("file://v/d/net_connect_success.wav");
    //     _global->fisrt = 0;
    // }
}

static void xiot_cloud_disconnected(int event, void *params)
{
    system_status_set(JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_NOT_CLOUD);
    //app_audio_play_prompt_wav("file://v/d/net_connect_success.wav")
}

static void system_reboot(int event, void *params)
{
    board_enable(false);
    esp_restart();
}

extern void protocol_reset_notify(void);

static void system_reset(int event, void *params)
{

    protocol_reset_notify();//uart send the reset notify
    system_status_set(JOYINSIDE_SYSYTEM_STATUES_UNKONW);

    /* 恢复出厂必须清掉本地声纹：本函数逐 key 删，不擦整块 NVS，所以要显式处理，
     * 且要放在删 botid/devicetoken 之前，否则在线 CLEAR 发不出去。 */
    vp_on_factory_reset();

    joyinside_kv_del(JOYINSIDE_KV_SSID);
    joyinside_kv_del(JOYINSIDE_KV_PSK);
    joyinside_kv_del(JOYINSIDE_KV_JOYINSIDE_BOTID);
    joyinside_kv_del(JOYINSIDE_KV_DEV_VOL);
    
	joyinside_kv_del(JOYINSIDE_KV_TIMER_CONFIG);
    joyinside_kv_del(JOYINSIDE_KV_JOYINSIDE_AUDIO_TTS_ENABLE);
    joyinside_kv_del(JOYINSDIE_KV_USER_ID);

    joyinside_kv_del(JOYINSIDE_KV_AUDIO_ENABLE);
    joyinside_kv_del(JOYINSIDE_KV_MIC_ENABLE); 
    joyinside_kv_del(JOYINSIDE_KV_SPEAKER_ENABLE); 
    joyinside_kv_del(JOYINSIDE_KV_CHAT_FULL_DUPLEX);
    joyinside_kv_del(jOYINSIDE_KV_CHAT_PERSISTENT_DIALOGUE);
    joyinside_kv_del(JOYINSIDE_KV_VOICE_WAKEUP); 
    joyinside_kv_del(JOYINSIDE_KV_NEAEBY_WAKEUP);

    joyinside_kv_del(JOYINSIDE_KV_DEV_RUN_MODE);

    joyinside_kv_del(JOYINSIDE_KV_DEVICETOKEN);

    joyinside_kv_del(JOYINSIDE_KV_CONFIG_REQUEST_URL);
    joyinside_kv_del(JOYINSIDE_KV_ACCESS_POINT_URL);
    
    //joyinside_kv_del(JOYINSIDE_KV_DEV_MIC_GAIN);
    //joyinside_kv_del(JOYINSIDE_KV_DEV_VOLUME_MAPS);
    cron_alarm_file_remove_all();

    app_audio_play_prompt_wav("file://v/d/reset.wav");
    vTaskDelay(1500/portTICK_PERIOD_MS);
    board_enable(false);
    esp_restart();
}

static void joyinside_cloud_book_play(int event, void *params)
{
    joyinside_log_info("Start to play the book audio, stop the chat.");
    audio_chat_exit(-1);
}

static void joyinside_cloud_book_stop(int event, void *params)
{
    audio_book_stop();
}

static void joyinside_chat_asr(int event, void *params)
{
    app_audio_asr_prompt();
}

extern bool app_audio_exit_prompt(int num);
static void joyinside_chat_exit(int event, void *params)
{
    joyinside_cloud_chat_audio_finish();
    joyinside_cloud_chat_interrupt();
    joyinside_cloud_tts_rb_reset();

    app_audio_exit_prompt(_global->notify_voice_num);
    _global->notify_voice_num = 0;
}

extern void module_propites_notify();
static void joyinside_module_spec_notify(int event, void *params)
{
    req_notify_self_time_reset();
    module_propites_notify();
}

static void wifi_scan_timer_start(void)
{
    wifi_mgr_scan_config_t scan_cfg = {
        .total_duration_ms = 0,
        .interval_ms = 30000,
        .max_ap_num = 10,
    };
    esp_err_t err = wifi_manager_start_scan(&scan_cfg);
    if (err != ESP_OK) {
        joyinside_log_err("wifi manager scan start failed!");
    }
}
static void wifi_scan_timer_stop(void)
{
    wifi_manager_stop_scan();
}

#define PLAYER_DEFAULT_VOLUME 80

struct event_hander {
    int event;
    joyinside_event_cb_t event_cb;
};

struct event_hander events[] = {
    {JOYINSIDE_EVENT_INFO_CHECK, joyinside_info_check},         //验证设备信息
    {JOYINSIDE_EVENT_START_WIFI_CONNECT, wifi_connect_start},   //开始连接WIFI
    //{JOYINSIDE_EVENT_WIFI_CONNECTING, NULL},                    //WIFI正在连接，不处理
    //{JOYINSIDE_EVENT_WIFI_CONNECTED, NULL},                     //WIFI连接成功不处理
    {JOYINSIDE_EVENT_PROPARE_INIT, joyinside_prepare_init},      //设备初始化准备
    {JOYINSIDE_EVENT_WIFI_NET_READY, net_ready},                //获取IP和一切正常后，开始连接正常业务逻辑处理
    {JOYINSIDE_EVENT_NTP_SYNC_SUCCESS, net_ready},              //获取NTP时间成功
    {JOYINSIDE_EVENT_CONNECT_CLOUD, connect_cloud},             //
    {JOYINSIDE_EVENT_XIOT_CLOUD_CONNECTED, xiot_cloud_connected},
    {JOYINSIDE_EVENT_XIOT_CLOUD_DISCONNECT, xiot_cloud_disconnected},
    {JOYINSIDE_EVENT_AI_CLOUD_CONNECTED, joyinside_cloud_connected},
    {JOYINSIDE_EVENT_AI_CLOUD_DISCONNECT, joyinside_cloud_disconnected}, 
    {JOYINSIDE_EVENT_AI_CLOUD_CONNECT_ERR, joyinside_cloud_connect_err},
    {JOYINSIDE_EVENT_AI_CLOUD_BOOK_PLAY, joyinside_cloud_book_play},
    {JOYINSIDE_EVENT_AI_CLOUD_BOOK_STOP, joyinside_cloud_book_stop},
    {JOYINSIDE_EVENT_CHAT_EXIT, joyinside_chat_exit},
    {JOYINSIDE_EVENT_AI_CLOUD_CHAT_ASR, joyinside_chat_asr},
    {JOYINSIDE_EVENT_MODULE_PROPITES_NOIFY, joyinside_module_spec_notify},
    //{JOYINSIDE_EVENT_WIFI_CONNECT_FAILED, NULL},              //WIFI连接失败，不处理，由WIFI模块继续重连
    {JOYINSIDE_EVENT_STOP_WIFI, wifi_connect_stop},             //停止和断开WIFI连接       
    {JOYINSIDE_EVENT_START_BLE, ble_config_start},              //开始启动ble server
    {JOYINSIDE_EVENT_STOP_BLE, ble_config_stop},                //停止BLE Server
    {JOYINSIDE_EVENT_REBOOT, system_reboot},                    //系统重启
    {JOYINSIDE_EVENT_RESET, system_reset},                      //设备重置

    #if 0
    {JOYINSIDE_STATE_GET_INFO_START, JOYINSIDE_get_info_start},
    {JOYINSIDE_EVENT_GET_INFO_SUCCESS, NULL},
    {JOYINSIDE_EVENT_GET_INFO_FAILED, NULL},
    {JOYINSIDE_EVENT_CREATE_DID, NULL}
    JOYINSIDE_EVENT_BLE_CONFIGURE_START,
    JOYINSIDE_EVENT_BLE_CONFIGURE_END,
    JOYINSIDE_EVENT_WIFI_CONNECT_START,
    JOYINSIDE_EVENT_WIFI_CONNECTING,
    JOYINSIDE_EVENT_WIFI_CONNECT_FAILED,
    JOYINSIDE_EVENT_WIFI_DISCONNECT,
    JOYINSIDE_EVENT_WIFI_CONNECTED,
    JOYINSIDE_EVENT_NET_CONNECTED_SUCCESS,    
    JOYINSIDE_EVENT_NTP_SYNC_START,
    JOYINSIDE_EVENT_NTP_SYNC_SUCCESS,
    JOYINSIDE_EVENT_NTP_SYNC_FAILED,
    JOYINSIDE_EVENT_GET_BOTID_START,
    JOYINSIDE_EVENT_GET_BOTID_SUCCESS,
    JOYINSIDE_EVENT_GET_BOTID_FAILED,
    JOYINSIDE_EVENT_AI_CLOUD_CONNECT_START,
    JOYINSIDE_EVENT_AI_CLOUD_CONNECT_CONNECTING,
    JOYINSIDE_EVENT_AI_CLOUD_CONNECT_SUCCESS,
    JOYINSIDE_EVENT_AI_CLOUD_CONNECT_FAILED,

    JOYINSIDE_EVENT_RECV_WIFI_CONFIG_SUCCEED,
    JOYINSIDE_EVENT_RECV_WIFI_CONFIG_FAILED,
    JOYINSIDE_EVENT_PUBLIC_CONFIG_POST_SUCCEED,
    JOYINSIDE_EVENT_PUBLIC_CONFIG_POST_FAILED,
    JOYINSIDE_EVENT_CERT_POST_SUCCEED,
    JOYINSIDE_EVENT_CERT_POST_FAILED,
    JOYINSIDE_EVENT_XIOT_CONNECT_SUCCEED,
    JOYINSIDE_EVENT_XIOT_CONNECT_FAILED,
    JOYINSIDE_EVENT_DEVICE_TOKEN_SUCCEED,
    JOYINSIDE_EVENT_DEVICE_TOKEN_FAILED,
    JOYINSIDE_EVENT_BOTID_POST_SUCCEED,
    JOYINSIDE_EVENT_BOTID_POST_FAILED,
#endif
};

void *psram_malloc(size_t sz)
{
    return heap_caps_malloc(sz, MALLOC_CAP_SPIRAM);
}

static void set_default_vol()
{
    int vol = PLAYER_DEFAULT_VOLUME;
    if (get_info_by_key(JOYINSIDE_KV_DEV_VOL, (char *)&vol, sizeof(int)) == JOYINSIDE_OK) {
        board_set_output_volume(vol);
    } else {
        board_set_output_volume(PLAYER_DEFAULT_VOLUME);
    }
}

static void read_init_info()
{
    if (!_global) {
        return;
    }
    _global->full_duplex = false;
    get_info_by_key(JOYINSIDE_KV_CHAT_FULL_DUPLEX, 
        (char *)&_global->full_duplex, sizeof(_global->full_duplex));

#define PERSISTENET_DIALOGURE_SEC   15
    _global->persistent_dialogue = PERSISTENET_DIALOGURE_SEC;
    get_info_by_key(jOYINSIDE_KV_CHAT_PERSISTENT_DIALOGUE, 
        (char *)&_global->persistent_dialogue, sizeof(_global->full_duplex));

    _global->audio_tts_enable = false;
    get_info_by_key(JOYINSIDE_KV_JOYINSIDE_AUDIO_TTS_ENABLE, 
        (char *)&_global->audio_tts_enable, sizeof(_global->audio_tts_enable));
    
    _global->audio_enable = true;
    get_info_by_key(JOYINSIDE_KV_AUDIO_ENABLE,
        (char *)&_global->audio_enable, sizeof(_global->audio_enable));
    
    _global->mic_enable = true;
    get_info_by_key(JOYINSIDE_KV_MIC_ENABLE,
        (char *)&_global->mic_enable, sizeof(_global->audio_enable));

    _global->speaker_enable = true;
    get_info_by_key(JOYINSIDE_KV_SPEAKER_ENABLE,
        (char *)&_global->speaker_enable, sizeof(_global->speaker_enable));

    _global->voice_wakeup = true;
    get_info_by_key(JOYINSIDE_KV_VOICE_WAKEUP,
        (char *)&_global->voice_wakeup, sizeof(_global->voice_wakeup));

    _global->nearby_wakeup = false;
    get_info_by_key(JOYINSIDE_KV_NEAEBY_WAKEUP,
        (char *)&_global->nearby_wakeup, sizeof(_global->nearby_wakeup));

#define BOARD_INPUT_DEFAULT_GAIN 34.0
    float mic_gain = BOARD_INPUT_DEFAULT_GAIN;
    if (get_info_by_key(JOYINSIDE_KV_DEV_MIC_GAIN, (char *)&mic_gain, sizeof(mic_gain)) == JOYINSIDE_OK) {
        board_input_set_gain(mic_gain);
    }

    volume_map_params_t vm_p = {0x00};
    if (get_info_by_key(JOYINSIDE_KV_DEV_VOLUME_MAPS, (char *)&vm_p, sizeof(vm_p)) == JOYINSIDE_OK) {
        joyinside_log_debug(">>>>>>>>>>>set the vol map.");
        board_output_set_volume_map(&vm_p);
    } else {
        joyinside_log_debug(">>>>>>>>>>>use the default map.");
    }

    int log_level = JOYINSIDE_LOG_LEVEL_INFO;
    log_level = JOYINSIDE_LOG_LEVEL_VERBOSE;
    get_info_by_key(JOYINSIDE_KV_LOG_LEVEL, (char *)&log_level, sizeof(int));
    all_log_set(log_level);

    _global->run_mode = 0;
    get_info_by_key(JOYINSIDE_KV_DEV_RUN_MODE, (char *)&_global->run_mode, sizeof(int));

    return;
}

extern void set_default_product_info();
#ifdef CONFIG_VENDOR_DEMO
extern void botton_init();
#endif

extern int joyinside_book_init();

void app_main(void)
{   
    joyinside_log_info("Joyinside S3 model version: %s", FIRM_VERSION);

    TaskHandle_t main_task_handle = xTaskGetCurrentTaskHandle();
    vTaskPrioritySet(main_task_handle, 12);

    _global = (joyinside_global_t *)malloc(sizeof(joyinside_global_t));
    if (!_global) {
        print_mem("OOM global");
        joyinside_log_err("OOM at alloc global information.\n");
        return;
    }

    print_mem("_global");
    memset(_global, 0x00, sizeof(joyinside_global_t));

    _global->notify_voice_num = -1;
    _global->fisrt = 0;

#if 0
//#ifdef CONFIG_VENDOR_DEMO
    botton_init();

    esp_err_t lcd_ret = lcd_nv3002b_init();
    if (lcd_ret != ESP_OK) {
        joyinside_log_warn("NV3002B init failed: %s", esp_err_to_name(lcd_ret));
    } else {
        lcd_ret = lcd_nv3002b_show_hello();
        if (lcd_ret != ESP_OK) {
            joyinside_log_warn("NV3002B hello display failed: %s", esp_err_to_name(lcd_ret));
        }
    }
#endif
    cJSON_Hooks hooks = {
        .malloc_fn = psram_malloc,
        .free_fn = heap_caps_free,
    };
    cJSON_InitHooks(&hooks);


    joyinside_kv_init();
    flash_mount_init();

    joyinside_event_init(0);

    uart_init();
    uart_handler();

    vp_init();

    joyinside_timer_init();

    board_init();
    
    read_init_info();

#if defined CONFIG_VENDOR_DEMO || defined USE_TEST_PID
    set_default_product_info();
#endif

    joyinside_log_info("Module run mode: %d", _global->run_mode);
    

    board_enable_input(audio_enable_get()?_global->mic_enable:false);
    board_enable_output(false);

    if (_global->run_mode == 0) {
        audio_init(0);
        wifi_manager_init();
        device_timer_init();
        // cron_alarm_init();
        joyinside_book_init();
        set_default_vol();
        joyinside_timer_create("global_timer", 3000, global_timer, NULL);
        joyinside_event_register(JOYINSIDE_WAKEUP_EVENT, wake_up_process, NULL);
        _global->chat_timer = joyinside_timer_create("chat_timer", 0, chat_timeout, NULL);
        if (!_global->chat_timer) {
            joyinside_log_err("joyinside_timer_create chat timer error.");
        }

        print_mem("Start run");
        joyinside_set_event(JOYINSIDE_EVENT_INFO_CHECK);
        console_repl_start();
        system_status_set(JOYINSIDE_SYSYTEM_STATUES_UNKONW);
    } else {
        audio_init(1);
        system_status_set(JOYINSIDE_SYSTEM_STATUES_NOT_WORK);
    }

    int state = JOYINSIDE_EVENT_INFO_CHECK, i;
    for ( i = 0; i < sizeof(events)/sizeof(struct event_hander); i ++) {
        if (joyinside_event_register(events[i].event, events[i].event_cb, (void *)_global) != ESP_OK) {
            joyinside_log_err("register state(%d) process error.\n", state);
            return;
        }
    }
    
    #if 1
    /* 系统监控:独立任务承载重度统计,不再挂在 esp_timer 回调上,
     * 避免撑爆 timer_s 8K 栈并阻塞所有定时器。栈放 PSRAM 不占内部 RAM。 */

    xTaskCreatePinnedToCoreWithCaps(sys_monitor_task, "sys_mon",
            128 * 1024, NULL, 1, NULL, tskNO_AFFINITY, MALLOC_CAP_SPIRAM);
    #endif


    while (1) {
        joyinside_event_run();
    }
    joyinside_event_finish();
    
    return;
}

/*
 * 开源版本不内置任何产品凭据。
 *
 * 设备首次启动后需要通过 UART 命令 0x0201 或控制台 `setpid` 下发
 * PID / APPID / ACCESSKEY_ID / ACCESSKEY_SECRET / VENDORID；产线如需预置，
 * 请在本地分支中填写，并确保不要提交到公共仓库。
 *
 * The open-source build embeds no product credentials. Provision the device with
 * UART command 0x0201 or the `setpid` console command. If a production line
 * needs pre-provisioned values, fill them in a private branch and never commit
 * real credentials to a public repository.
 */
#define DEV_PID 0
#define ACCESSKEY_ID ""
#define ACCESSKEY_SECRET ""
#define APPID ""
#define VENDORID ""

void set_default_product_info()
{
    if (DEV_PID == 0 || strlen(ACCESSKEY_ID) == 0 || strlen(ACCESSKEY_SECRET) == 0) {
        joyinside_log_info("No default product info compiled in; waiting for provisioning.");
        return;
    }

    int pid = 0;
    if (get_info_by_key(JOYINSIDE_KV_DEV_PID, (char *)&pid, sizeof(pid)) == JOYINSIDE_ERR_OK) {
#ifndef USE_TEST_PID
        return;
#endif
    }

    joyinside_log_info("Set the default pid infomations.");

    pid = DEV_PID;
    set_info_by_key(JOYINSIDE_KV_DEV_PID, (char *)&pid, sizeof(pid));
    set_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_ID, ACCESSKEY_ID, strlen(ACCESSKEY_ID));
    set_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_SECERT, ACCESSKEY_SECRET, strlen(ACCESSKEY_SECRET));
    set_info_by_key(JOYINSIDE_KV_JOYINSIDE_APPID, APPID, strlen(APPID));
    set_info_by_key(JOYINSIDE_KV_JOYINSIDE_VENDORID, VENDORID, strlen(VENDORID));
    uint8_t feature_version = 1;
    set_info_by_key(JOYINSIDE_KV_DEV_FEATURE_VERSION, (char *)&feature_version, sizeof(feature_version));

    return;
}

static void all_log_set(int log_level)
{
    joyinside_log_info("log_level set: %d", log_level);
    joyinside_log_set_level(log_level);
    hal_log_set_level(log_level);
    switch (log_level) {
        case JOYINSIDE_LOG_LEVEL_VERBOSE:
            esp_log_level_set("*", ESP_LOG_VERBOSE);
            break;
        case JOYINSIDE_LOG_LEVEL_DEBUG:
            esp_log_level_set("*", ESP_LOG_DEBUG);
            break;
        case JOYINSIDE_LOG_LEVEL_INFO:
            esp_log_level_set("*", ESP_LOG_INFO);
            break;
        case JOYINSIDE_LOG_LEVEL_WARNING:
            esp_log_level_set("*", ESP_LOG_WARN);
            break;
        case JOYINSIDE_LOG_LEVEL_ERROR:
            esp_log_level_set("*", ESP_LOG_ERROR);
            break;
        default:
            esp_log_level_set("*", ESP_LOG_NONE);
            break;
    }
}

static int cmd_version(int argc, char **argv)
{
    joyinside_log_info("Joyinside S3 model version: %s", FIRM_VERSION);
    return 0;
}

static int cmd_ps(int argc, char **argv)
{
    print_mem("monitor");
    print_tasks_info();
    return 0;
}

static int cmd_log_level(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: %s <level> verbose:0 debug:1 info:2 warning:3 error:4\n", argv[0]);
        return 0;
    }

    int log_level = atoi(argv[1]);
    printf("set log level: %d\n", log_level);
    if (log_level == joyinside_log_get_level()) {
        return 0;
    }
    all_log_set(log_level);
    set_info_by_key(JOYINSIDE_KV_LOG_LEVEL, (char *)&log_level, sizeof(int));

    return 0;
}

static char cur_dir[128] = "/v";
static void get_ab_path(const char *path, char ab_path[256])
{
    if (path[0] == '/') {
        sprintf(ab_path, "%s", path);
    } else {
        sprintf(ab_path, "%s/%s", cur_dir, path);
    }
    printf("path: %s\n", ab_path);
}

static int cmd_ls(int argc, char **argv)
{
    char ab_path[256];
    if (argc < 2) {
        get_ab_path(cur_dir, ab_path);
    } else {
        get_ab_path(argv[1], ab_path);
    }

    // SPIFFS 是扁平文件系统，没有真正的目录 inode，stat() 挂载点会返回 ENOENT，
    // 因此直接用 opendir/readdir 遍历。
    DIR *dir = opendir(ab_path);
    if (dir == NULL) {
        printf("open dir %s fail (%s)\n", ab_path, strerror(errno));
        return -1;
    }
    struct dirent *d;
    while ((d = readdir(dir)) != NULL) {
        if (d->d_type == DT_DIR) {
            printf("%s/\n", d->d_name);
        } else {
            printf("%s\n", d->d_name);
        }
    }
    closedir(dir);

    return 0;
}

static int cmd_pwd(int argc, char **argv)
{
    printf("%s\n", cur_dir);
    return 0;
}

static int cmd_download(int argc, char **argv)
{
    if (argc < 4) {
        printf("usage: %s <url> <file_path> <file_size> [md5]\n", argv[0]);
        printf("  md5 optional, 32 hex chars enables verification\n");
        return -1;
    }

    char ab_path[256];
    get_ab_path(argv[2], ab_path);

    int file_size = atoi(argv[3]);
    /* md5 length != 32 skips verification (see file_download) */
    char *md5 = (argc >= 5) ? argv[4] : "";

    printf("downloading %s -> %s (size=%d, md5=%s)\n",
           argv[1], ab_path, file_size, (md5[0] ? md5 : "none"));

    int ret = file_download(argv[1], ab_path, file_size, md5, NULL, NULL);
    if (ret != 0) {
        printf("download fail (%d)\n", ret);
        return -1;
    }

    printf("download success: %s\n", ab_path);
    return 0;
}

static int cmd_wget(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: %s <url> [file_path]\n", argv[0]);
        return -1;
    }

    char ab_path[256];
    if (argc >= 3) {
        get_ab_path(argv[2], ab_path);
    } else {
        /* 未指定路径时，取 URL 最后一段作为文件名 */
        char *name = strrchr(argv[1], '/');
        name = (name && name[1]) ? name + 1 : "download.bin";
        get_ab_path(name, ab_path);
    }

    printf("downloading %s -> %s\n", argv[1], ab_path);

    int ret = simple_file_download(argv[1], ab_path);
    if (ret != 0) {
        printf("download fail (%d)\n", ret);
        return -1;
    }

    printf("download success: %s\n", ab_path);
    return 0;
}
static int cmd_rm(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: %s <file_path>\n", argv[0]);
        return -1;
    }

    int ret = 0;
    for (int i = 1; i < argc; i++) {
        char ab_path[256];
        get_ab_path(argv[i], ab_path);

        if (unlink(ab_path) != 0) {
            printf("rm %s fail (%s)\n", ab_path, strerror(errno));
            ret = -1;
            continue;
        }
        printf("removed %s\n", ab_path);
    }

    return ret;
}

static int cmd_wifi(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage:\n");
        printf("  %s connect <ssid> [password]\n", argv[0]);
        printf("  %s disconnect\n", argv[0]);
        printf("  %s status\n", argv[0]);
        return -1;
    }

    if (strcmp(argv[1], "connect") == 0) {
        if (argc < 3) {
            printf("usage: %s connect <ssid> [password]\n", argv[0]);
            return -1;
        }
        const char *ssid = argv[2];
        const char *password = (argc >= 4) ? argv[3] : "";

        printf("connecting to \"%s\" ...\n", ssid);
        joyinside_err_t ret = wifi_manager_connect(ssid, password);
        if (ret != JOYINSIDE_ERR_OK) {
            printf("wifi connect fail (%d)\n", ret);
            return -1;
        }
        printf("wifi connect requested\n");
    } else if (strcmp(argv[1], "disconnect") == 0) {
        joyinside_err_t ret = wifi_manager_disconnect();
        if (ret != JOYINSIDE_ERR_OK) {
            printf("wifi disconnect fail (%d)\n", ret);
            return -1;
        }
        printf("wifi disconnected\n");
    } else if (strcmp(argv[1], "status") == 0) {
        if (wifi_manager_is_connected()) {
            printf("state    : connected\n");
            printf("ip       : %s\n", wifi_manager_get_ip());
            printf("mask     : %s\n", wifi_manager_get_mask());
            printf("gateway  : %s\n", wifi_manager_get_gw());
            printf("mac      : %s\n", wifi_manager_get_mac());
            printf("rssi     : %d\n", wifi_manager_get_rssi());
        } else if (wifi_manager_is_connecting()) {
            printf("state    : connecting\n");
        } else {
            printf("state    : disconnected\n");
        }
    } else {
        printf("unknown subcmd: %s\n", argv[1]);
        return -1;
    }

    return 0;
}

static int cmd_reboot(int argc, char **argv)
{
    printf("rebooting ...\n");
    system_reboot(0, NULL);
    return 0;
}

static int cmd_reset(int argc, char **argv)
{
    printf("factory reset, clearing config and rebooting ...\n");
    system_reset(0, NULL);
    return 0;
}

static int cmd_vol(int argc, char **argv)
{
    if (argc < 2) {
        int vol = PLAYER_DEFAULT_VOLUME;
        get_info_by_key(JOYINSIDE_KV_DEV_VOL, (char *)&vol, sizeof(int));
        printf("current volume: %d\n", vol);
        printf("usage: %s <0-100>\n", argv[0]);
        return 0;
    }

    int vol = atoi(argv[1]);
    if (vol < 0 || vol > 100) {
        printf("invalid volume %d, range 0-100\n", vol);
        return -1;
    }

    joyinside_set_vol(vol);
    printf("volume set: %d\n", vol);
    return 0;
}

static int cmd_wakeup(int argc, char **argv)
{
    printf("wake up!");

    return 0;
}

static int cmd_tts(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: %s <text> [text ...]\n", argv[0]);
        return -1;
    }

    /* 将多个参数用空格拼接成一句话 */
    char text[256] = {0};
    int off = 0;
    for (int i = 1; i < argc && off < (int)sizeof(text) - 1; i++) {
        off += snprintf(text + off, sizeof(text) - off, "%s%s",
                        (i > 1) ? " " : "", argv[i]);
    }

    printf("tts: %s\n", text);
    if (joyinside_cloud_text_to_speech(text) != 0) {
        printf("tts fail (cloud not connected?)\n");
        return -1;
    }

    printf("tts requested\n");
    return 0;
}

static int cmd_pid(int argc, char **argv)
{
    int pid = 0, model_id = 0;
    uint8_t feature_version = 0;
    char str[64] = {0};

    get_info_by_key(JOYINSIDE_KV_DEV_PID, (char *)&pid, sizeof(pid));
    printf("pid            : %d\n", pid);

    get_info_by_key(JOYINSIDE_KV_JOYINSIDE_APPID, str, sizeof(str));
    printf("appid          : %s\n", str);

    memset(str, 0, sizeof(str));
    get_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_ID, str, sizeof(str));
    printf("accesskey_id   : %s\n", str);

    memset(str, 0, sizeof(str));
    get_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_SECERT, str, sizeof(str));
    printf("accesskey_sec  : %s\n", str);

    memset(str, 0, sizeof(str));
    get_info_by_key(JOYINSIDE_KV_JOYINSIDE_VENDORID, str, sizeof(str));
    printf("vendorid       : %s\n", str);

    get_info_by_key(JOYINSIDE_KV_DEV_FEATURE_VERSION, (char *)&feature_version, sizeof(feature_version));
    printf("feature_version: %d\n", feature_version);

    get_info_by_key(JOYINSIDE_KV_DEV_MODEL_ID, (char *)&model_id, sizeof(model_id));
    printf("model_id       : %d\n", model_id);

    return 0;
}
static int cmd_setpid(int argc, char **argv)
{
    if (argc < 6) {
        printf("usage: %s <pid> <appid> <accesskey_id> <accesskey_secret> <vendorid> [feature_version] [model_id]\n", argv[0]);
        return -1;
    }

    int pid = atoi(argv[1]);
    char *appid = argv[2];
    char *accesskey_id = argv[3];
    char *accesskey_secret = argv[4];
    char *vendorid = argv[5];
    uint8_t feature_version = (argc >= 7) ? (uint8_t)atoi(argv[6]) : 0;
    uint16_t model_id = (argc >= 8) ? (uint16_t)atoi(argv[7]) : 0;

    int ok = 1;
    ok &= (set_info_by_key(JOYINSIDE_KV_DEV_PID, (char *)&pid, sizeof(pid)) == JOYINSIDE_OK);
    ok &= (set_info_by_key(JOYINSIDE_KV_JOYINSIDE_APPID, appid, strlen(appid)) == JOYINSIDE_OK);
    ok &= (set_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_ID, accesskey_id, strlen(accesskey_id)) == JOYINSIDE_OK);
    ok &= (set_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_SECERT, accesskey_secret, strlen(accesskey_secret)) == JOYINSIDE_OK);
    ok &= (set_info_by_key(JOYINSIDE_KV_JOYINSIDE_VENDORID, vendorid, strlen(vendorid)) == JOYINSIDE_OK);
    ok &= (set_info_by_key(JOYINSIDE_KV_DEV_FEATURE_VERSION, (char *)&feature_version, sizeof(feature_version)) == JOYINSIDE_OK);
    ok &= (set_info_by_key(JOYINSIDE_KV_DEV_MODEL_ID, (char *)&model_id, sizeof(model_id)) == JOYINSIDE_OK);

    if (!ok) {
        printf("setpid fail, rolling back\n");
        joyinside_kv_del(JOYINSIDE_KV_DEV_MODEL_ID);
        joyinside_kv_del(JOYINSIDE_KV_DEV_FEATURE_VERSION);
        joyinside_kv_del(JOYINSIDE_KV_JOYINSIDE_VENDORID);
        joyinside_kv_del(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_SECERT);
        joyinside_kv_del(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_ID);
        joyinside_kv_del(JOYINSIDE_KV_JOYINSIDE_APPID);
        joyinside_kv_del(JOYINSIDE_KV_DEV_PID);
        return -1;
    }

    joyinside_set_event(JOYINSIDE_EVENT_INFO_CHECK);
    printf("setpid success\n");
    return 0;
}

static void console_register_commands(void)
{
    const struct {
        const char *name;
        const char *help;
        const char *hint;
        int (*func)(int argc, char **argv);
    } cmds[] = {
        { "version",  "Print firmware version",                  NULL,                         cmd_version },
        { "ps",       "Memory usage and task list",              NULL,                         cmd_ps },
        { "log_level", "Set log printf level",                   "verbose:0 debug:1 info:2 warning:3 error:4", cmd_log_level },
        { "ls",       "Show dir info",                           "<path>",                     cmd_ls },
        { "pwd",      "Show current dir",                        NULL,                         cmd_pwd },
        { "download", "Download file with size/md5 verification", "<url> <file_path> <file_size> [md5]", cmd_download },
        { "wget",     "Simple download",                         "<url> [file_path]",          cmd_wget },
        { "rm",       "Remove file",                             "<file_path> [file_path ...]", cmd_rm },
        { "wifi",     "Wifi control",                            "connect <ssid> [password] | disconnect | status", cmd_wifi },
        { "reboot",   "Reboot the device",                       NULL,                         cmd_reboot },
        { "reset",    "Factory reset: clear config and reboot",  NULL,                         cmd_reset },
        { "vol",      "Set/get output volume",                   "[0-100]",                    cmd_vol },
        { "wake_up",  "Wake word test",                          NULL,                         cmd_wakeup },
        { "tts",      "Text to speech",                          "<text>",                     cmd_tts },
        { "pid",      "Show device pid info",                    NULL,                         cmd_pid },
        { "setpid",   "Set device pid info",                     "<pid> <appid> <accesskey_id> <accesskey_secret> <vendorid> [feature_version] [model_id]", cmd_setpid },
    };

    for (size_t i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++) {
        const esp_console_cmd_t cmd = {
            .command = cmds[i].name,
            .help = cmds[i].help,
            .hint = cmds[i].hint,
            .func = cmds[i].func,
        };
        ESP_ERROR_CHECK(esp_console_cmd_register(&cmd));
    }
}
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
static void console_repl_start(void)
{
    usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    usb_serial_jtag_driver_install(&cfg);
    usb_serial_jtag_vfs_use_driver();

    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t repl_config = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    repl_config.prompt = "joyinside>";
    repl_config.max_cmdline_length = 512;
    /* tts/setpid 等长命令行需要更大的栈 */
    repl_config.task_stack_size = 8192;

    console_register_commands();

    esp_console_dev_uart_config_t hw_config = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_console_new_repl_uart(&hw_config, &repl_config, &repl));

    ESP_ERROR_CHECK(esp_console_start_repl(repl));
}