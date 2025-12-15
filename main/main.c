#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <esp_err.h>
#include <esp_system.h>
#include <nvs_flash.h>
#include <esp_mac.h>

#include <freertos/freertos.h>
#include <freertos/task.h>
#include <esp_heap_caps.h>

#include "joyinside_player.h"

#include "esp_spiffs.h"

#define _USE_MATH_DEFINES
#include <math.h>
#define _USE_MATH_DEFINES

#include "joyinside_event.h"
#include "joyinside_log.h"
#include "joyinside_kv.h"

#include "state.h"

#include "afe.h"

#include "wifi_manager.h"

#include "esp_board_init.h"

#include "ws_connect.h"

#include "joyinside_timer.h"

#include "battery.h"

void ntp_init();

typedef struct devinfo {
    char ssid[32];
    char psk[64];
    /*
        other params...
    */
} devinfo_t;


typedef struct app_global {
    devinfo_t info;
    int retry_count;
} joyinside_global_t;


static int get_devinfo(devinfo_t *info, int force)
{
    //char ssid[32] = {0x00};
    //char psk[64] = {0x00};
    int result = 0;
#if 0
    if (!force && (strlen(info->ssid) != 0) && (strlen(info->psk) != 0)) {
        return 0;
    }
    int len = sizeof(info->ssid);
    if (joyinside_kv_get("ssid", info->ssid, &len) != ESP_OK) {
        result++;
    }
    len = sizeof(info->psk);
    if (result == 0 && (joyinside_kv_get("psk", info->psk, &len) != ESP_OK)) {
        result++;
    }
#else
    char *ssid = "xing";
    char *psk = "zhaoxing123";

    memset(info->ssid, 0x00, sizeof(info->ssid));
    memset(info->psk, 0x00, sizeof(info->psk));

    strncpy(info->ssid, ssid, sizeof(info->ssid)-1);
    strncpy(info->psk, psk, sizeof(info->psk) - 1);
#endif
    /*
        //Todo: Get other params.
        if (result ==0 && (joyinside_kv_get() !=)) {
            result++;
        }
    */
    return result;
}

void flash_mount()
{
    esp_vfs_spiffs_conf_t conf = {
        .base_path = "/voice",       // 文件系统的挂载点
        .partition_label = "voice",      // 使用分区表中第一个子类型为 'spiffs' 的分区
        .max_files = 5,               // 同时打开的最大文件数
        .format_if_mount_failed = false, // 如果挂载失败，自动格式化分区
    };

    // 挂载SPIFFS分区
    esp_err_t ret = esp_vfs_spiffs_register(&conf);
    if (ret != ESP_OK) {
        joyinside_log_err("Failed to mount SPIFFS (%s)", esp_err_to_name(ret));
        return;
    }

    // 可选：获取分区信息并打印
    size_t total = 0, used = 0;
    ret = esp_spiffs_info(NULL, &total, &used);
    if (ret == ESP_OK) {
        joyinside_log_err("Partition size: total: %d, used: %d", total, used);
    }
}

static void wake_up_process(int state, void *arg)
{
    joyinside_log_debug(">>>>>>>> player wakup .....\n");
    joyinside_player_play_wav_file("/voice/welcome.wav");
}

extern void ble_start(unsigned char mac[6], char *did);

static void meminfo(joyinside_timer_t *timer, void *param)
{
    joyinside_log_info("meminfo: free(internal: %u, %u %u), largets(%u), stack(%u).",
            heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
            heap_caps_get_free_size(MALLOC_CAP_8BIT), esp_get_free_heap_size(),
            heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
            uxTaskGetStackHighWaterMark(NULL));
    joyinside_timer_reset(timer, 10000);
}

static void joyinside_init()
{
    joyinside_kv_init();
    //battery_init();
    //battery_calc();
    //return;

    flash_mount();

    wifi_manager_init();
    joyinside_player_init();

    afe_init(wake_up_process, NULL);
    esp_audio_set_play_vol(80);
    
    unsigned char mac[6] = {0x00};
    ESP_ERROR_CHECK(esp_read_mac(mac, ESP_MAC_BT));

    //xTaskCreate(audio_record_and_play, "audio", 8192, NULL, 2, NULL);
    ble_start(mac, "ABCD1234");

    joyinside_timer_init();
    joyinside_timer_create("meminfo", 3000, meminfo, NULL);
    
    joyinside_set_event(JOYINSDIE_STATE_GET_INFO_START);

    return;
}
extern int request_ota_version();
static void joyinside_event_process(int state, void *params)
{
    int result = 0;
    //devinfo_t info = {0x00};
    joyinside_global_t *global = (joyinside_global_t *)params;

    joyinside_log_info("state process eminfo: free(%u %u), largets(%u), stack(%u).",
            heap_caps_get_free_size(MALLOC_CAP_8BIT), esp_get_free_heap_size(),
            heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
            uxTaskGetStackHighWaterMark(NULL));

    switch(state) {
        case JOYINSIDE_EVENT_INIT:
            joyinside_init();
            break;
        case JOYINSDIE_STATE_GET_INFO_START:
            //read kv info
            result = get_devinfo(&(global->info), 0);
            if (result == 0) {
                //next state = WIFI connect
                joyinside_set_event(JOYINSIDE_EVENT_WIFI_CONNECT_START);
            } else {
                //Wait BLE configure
                joyinside_set_event(JOYINSIDE_EVENT_BLE_CONFIGURE_START);
            }
            break;
        case JOYINSIDE_EVENT_BLE_CONFIGURE_START:
            
            break;
        case JOYINSIDE_EVENT_WIFI_CONNECT_START:
            wifi_manager_connect(global->info.ssid, global->info.psk);
            break;
        case JOYINSIDE_EVENT_WIFI_CONNECTING:
            break;
        case JOYINSIDE_EVENT_WIFI_CONNECTED:
            break;
        case JOYINSIDE_EVENT_WIFI_DISCONNECT:
            joyinside_set_event(JOYINSIDE_EVENT_WIFI_CONNECT_START);
            break;
        case JOYINSIDE_EVENT_NET_CONNECTED_SUCCESS:
            ntp_init();
            break;
        case JOYINSIDE_EVENT_NTP_SYNC_START:
            break;
        case JOYINSIDE_EVENT_NTP_SYNC_SUCCESS:
            //request_ota_version();
            joyinside_log_debug("NTP sync success.");
            joyinside_cloud_init();
            joyinside_log_info("state process eminfo: free(%u %u), largets(%u), stack(%u).",
                heap_caps_get_free_size(MALLOC_CAP_8BIT), esp_get_free_heap_size(),
                heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
                uxTaskGetStackHighWaterMark(NULL));
            joyinside_log_debug(">>>>>>>>>>>>\n");
            
            printf(">>>>AAAAAA>>\n");
            break;
        default:
                return;
                break;
    }

    return;
}

void app_main(void)
{
    joyinside_event_init();

    joyinside_global_t *global = (joyinside_global_t *)malloc(sizeof(joyinside_global_t));
    if (!global) {
        joyinside_log_err("OOM at alloc global information.\n");
        return;
    }

    int state = JOYINSIDE_EVENT_INIT;
    for (;state < JOYINSIDE_EVENT_MAX; state ++) {
        if (joyinside_event_register(state, joyinside_event_process, (void *)global) != ESP_OK) {
            joyinside_log_err("register state(%d) process error.\n", state);
            return;
        }
    }

    joyinside_set_event(JOYINSIDE_EVENT_INIT);

    while (1) {
        //timer_callback();   
        vTaskDelay(pdMS_TO_TICKS(1000));
    }


    return;
}
