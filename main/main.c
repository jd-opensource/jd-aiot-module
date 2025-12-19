#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <esp_err.h>
#include <esp_system.h>
#include <nvs_flash.h>
#include <esp_mac.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"

#include "joyinside_player.h"

#include "esp_efuse.h"
#include "base64.h"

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
#include "joyinside_time.h"

#include "battery.h"
#include "cloud.h"
#include "dev_info.h"
#include "http_auth.h"
#include "timestamp_calc.h"

void ntp_init();
void ntp_restart(void);

typedef struct devinfo {
    char ssid[32];
    char psk[64];

    char did[9];
    /*
        other params...
    */
} devinfo_t;


typedef struct app_global {
    devinfo_t info;
} joyinside_global_t;


#define ERROR_MAX_CONT         9
static int post_error_cont = 0;
static void *g_cloud = NULL;

static int get_devinfo(devinfo_t *info, int force)
{
    //char ssid[32] = {0x00};
    //char psk[64] = {0x00};
    int result = 0;
#if 1
    if (!force && (strlen(info->ssid) != 0) && (strlen(info->psk) != 0)) {
        return 0;
    }
    int len = sizeof(info->ssid);
    if (joyinside_kv_get(JOYINSIDE_KV_SSID, info->ssid, &len) != ESP_OK) {
        result++;
    }
    len = sizeof(info->psk);
    if (result == 0 && (joyinside_kv_get(JOYINSIDE_KV_PSK, info->psk, &len) != ESP_OK)) {
        result++;
    }
#else
    char *ssid = "smallxing";
    char *psk = "zhaoxing123";

    memset(info->ssid, 0x00, sizeof(info->ssid));
    memset(info->psk, 0x00, sizeof(info->psk));

    strncpy(info->ssid, ssid, sizeof(info->ssid)-1);
    strncpy(info->psk, psk, sizeof(info->psk) - 1);
    memset(info->did, 0x00, sizeof(info->did));

    uint8_t basemac[6] = {0x00};
    ESP_ERROR_CHECK(esp_read_mac(basemac, ESP_MAC_BT));
    joyinside_base64_encode((unsigned char *)info->did, sizeof(info->did), basemac, sizeof(basemac));
    info->did[sizeof(info->did)-1] = '\0';

    joyinside_log_info(">>>devide did: %s", info->did);
    
    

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
    if (joyinside_cloud_is_conneced()) {
        joyinside_player_play_wav_file("/voice/welcome.wav");
    } else {
        joyinside_player_play_wav_file("/voice/net_error.wav");
    }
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
    ntp_init();

    unsigned char btmac[6] = {0x00};
    ESP_ERROR_CHECK(esp_read_mac(btmac, ESP_MAC_BT));

    //xTaskCreate(audio_record_and_play, "audio", 8192, NULL, 2, NULL);
    global_config_init();

    joyinside_timer_init();
    joyinside_timer_create("meminfo", 3000, meminfo, NULL);

    joyinside_cloud_init();
    
    joyinside_set_event(JOYINSDIE_STATE_GET_INFO_START);

    return;
}

static void xcp_connect_cb(void *param, int is_connect)
{
    joyinside_log_info("xcp connect(%d)\n", is_connect);
    if (!g_cloud) {
        joyinside_log_err("xcp client is NULL.");
        return;
    }
    if (is_connect) {
        joyinside_set_event(JOYINSIDE_EVENT_XIOT_CONNECT_SUCCEED);

        char id[21];
        xcp_client_get_packet_id(get_xcp_client_ctx(), id);
        cJSON *get_access_key = xiot_get_access_key_query_iq_create(id);
        xcp_client_send(g_cloud, get_access_key);
        cJSON_Delete(get_access_key);
    } else {
        joyinside_set_event(JOYINSIDE_EVENT_XIOT_CONNECT_FAILED);
    }
}

extern int request_ota_version();
extern int get_token(char *);

#define TIMESTAMP_LIMIT 1750219200 //2025.6.18 12:00:00

static void net_ready_process(joyinside_global_t *global)
{
    uint64_t timestamp = joyinside_get_timestamp_sec();
    if (timestamp < TIMESTAMP_LIMIT) {
        joyinside_log_warn("Not the time, wait the ntp time.");
        return;
    }
    //Start to connect IOT

    //Start to connect JoyInside AI cloud
    joyinside_cloud_start_connect();

    return;
}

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
            joyinside_kv_del(JOYINSIDE_KV_SSID);
            joyinside_kv_del(JOYINSIDE_KV_PSK);
            break;
        case JOYINSIDE_STATE_GET_INFO_START:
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
            //joyinside_set_event(JOYINSIDE_EVENT_WIFI_CONNECT_START);
            break;
        case JOYINSIDE_EVENT_NET_CONNECTED_SUCCESS:
            //ntp_init();
            ntp_restart();
            //wifi_manager_connect(global->info.ssid, global->info.psk);
            net_ready_process(global);
            break;
        case JOYINSIDE_EVENT_NTP_SYNC_START:
            break;
        case JOYINSIDE_EVENT_NTP_SYNC_SUCCESS:
            public_config_post(CONFIG_POST_BODY);
            //request_ota_version();
            joyinside_log_debug("NTP sync success.");
            joyinside_log_debug(">>info.did: %s", global->info.did);
            //joyinside_cloud_init();
            joyinside_log_info("state process eminfo: free(%u %u), largets(%u), stack(%u).",
                heap_caps_get_free_size(MALLOC_CAP_8BIT), esp_get_free_heap_size(),
                heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
                uxTaskGetStackHighWaterMark(NULL));
            joyinside_log_debug(">>>>>>>>>>>>\n");

            net_ready_process(global);
            
            //printf(">>>>AAAAAA>>\n");
            break;
        case JOYINSIDE_EVENT_RECV_WIFI_CONFIG_SUCCEED:
            break;
        case JOYINSIDE_EVENT_RECV_WIFI_CONFIG_FAILED:
            break;
        case JOYINSIDE_EVENT_PUBLIC_CONFIG_POST_SUCCEED:
            // ai_voice_config_analysis(global_ai_config_get());
            if (global_did_get() == NULL || global_dev_cert_get() == NULL) {
                cert_register_post();
            } else {
                joyinside_set_event(JOYINSIDE_EVENT_CERT_POST_SUCCEED);
            }
            break;
        case JOYINSIDE_EVENT_PUBLIC_CONFIG_POST_FAILED:
            if (post_error_cont <= ERROR_MAX_CONT) {
                post_error_cont++;
                int delay_ms = 5000 * post_error_cont;
                vTaskDelay(delay_ms / portTICK_PERIOD_MS);
                joyinside_set_event(JOYINSIDE_EVENT_NTP_SYNC_SUCCESS);
            }
            break;
        case JOYINSIDE_EVENT_CERT_POST_SUCCEED:
            post_error_cont = 0;
            if (!g_cloud && (global_did_get() != NULL)) {
                g_cloud = cloud_start(xcp_connect_cb, global_server_url_get(), global_did_get(), global_dev_cert_get(), global_private_key_get());
            }
            break;
        case JOYINSIDE_EVENT_CERT_POST_FAILED:
            if (post_error_cont <= ERROR_MAX_CONT) {
                post_error_cont ++;
                int delay_ms = 5000 * post_error_cont;
                vTaskDelay(delay_ms / portTICK_PERIOD_MS);
                joyinside_set_event(JOYINSIDE_EVENT_PUBLIC_CONFIG_POST_FAILED);
            } else {
                // 重启wifi
                // wifi_manager_stop_wifi();
                // vTaskDelay(5000 / portTICK_RATE_MS);
                // char ssid[128] = {0};
                // char psk[128] = {0};
                // int ret = wifi_manage_load_config(ssid, psk);
                // wifi_manager_connect(ssid, psk);
            }
            break;
        case JOYINSIDE_EVENT_XIOT_CONNECT_SUCCEED:
            // 时间同步
            time_sync_timer_create();
            break;
        case JOYINSIDE_EVENT_XIOT_CONNECT_FAILED:
            time_sync_timer_delete();
            break;
        case JOYINSIDE_EVENT_DEVICE_TOKEN_SUCCEED:
            vTaskDelay(5000 / portTICK_PERIOD_MS);
            // BOTID请求
            if (global_botid_get() == NULL) {
                botid_register_post();
            } else {
                joyinside_set_event(JOYINSIDE_EVENT_BOTID_POST_SUCCEED);
            }
            break;
        case JOYINSIDE_EVENT_DEVICE_TOKEN_FAILED:
            break;
        case JOYINSIDE_EVENT_BOTID_POST_SUCCEED:
            post_error_cont = 0;
            break;
        case JOYINSIDE_EVENT_BOTID_POST_FAILED:
            if (post_error_cont <= ERROR_MAX_CONT) {
                post_error_cont ++;
                int delay_ms = 5000 * post_error_cont;
                vTaskDelay(delay_ms / portTICK_PERIOD_MS);
                joyinside_set_event(JOYINSIDE_EVENT_DEVICE_TOKEN_SUCCEED);
            } else {
                post_error_cont = 0;
                if (g_cloud) {
                    cloud_stop(g_cloud);
                    g_cloud = NULL;
                }
                vTaskDelay(5000 / portTICK_PERIOD_MS);
                joyinside_set_event(JOYINSIDE_EVENT_NTP_SYNC_SUCCESS);
            }
            break;
        
        default:
                return;
                break;
    }

    return;
}
#include "uart_handler.h"
void app_main(void)
{
    joyinside_event_init();

    joyinside_global_t *global = (joyinside_global_t *)malloc(sizeof(joyinside_global_t));
    if (!global) {
        joyinside_log_err("OOM at alloc global information.\n");
        return;
    }
    memset(global, 0x00, sizeof(joyinside_global_t));

    int state = JOYINSIDE_EVENT_INIT;
    for (;state < JOYINSIDE_EVENT_MAX; state ++) {
        if (joyinside_event_register(state, joyinside_event_process, (void *)global) != ESP_OK) {
            joyinside_log_err("register state(%d) process error.\n", state);
            return;
        }
    }

    joyinside_set_event(JOYINSIDE_EVENT_INIT);
    
    uart_init();
    uart_handler();

    while (1) {
        //timer_callback();  
        vTaskDelay(pdMS_TO_TICKS(1000));
    }


    return;
}
