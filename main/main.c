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
#include "timestamp_calc.h"

#include "uart_handler.h"

void ntp_init();
void ntp_restart(void);

typedef enum  {
    JOYINSIDE_SYSTME_STATUS_INIT,
    JOYINSIDE_SYSTEM_STATUS_WAIT_UART_INFO, //APPID+ACCESSKEY+ACCESSSECERT+PID
    JOYINSIDE_SYSTEM_STATUES_NOT_CONFIG,        //Not Configure
    JOYINSIDE_SYSTEM_STATUES_CONFIGED_NOT_WIFI,
    JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_NOT_CLOUD,
    JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_CLOUDED
}system_status_t;

typedef struct {
    char *did;
    system_status_t state;
}joyinside_global_t;

#define ERROR_MAX_CONT         9
static int post_error_cont = 0;
static void *g_cloud = NULL;
joyinside_global_t *_global = NULL;

static void flash_mount_init()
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

static void meminfo(joyinside_timer_t *timer, void *param)
{
    joyinside_log_info("meminfo: free(internal: %u, %u %u), largets(%u), stack(%u).",
            heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
            heap_caps_get_free_size(MALLOC_CAP_8BIT), esp_get_free_heap_size(),
            heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
            uxTaskGetStackHighWaterMark(NULL));
    joyinside_timer_reset(timer, 10000);
}

static void joyinside_info_check(int event, void *params)
{
    info_status_t state = devinfo_check();
    switch ( state ) {
    case JOYINSIDE_INFO_STATE_SUCCESS:
        joyinside_log_info("The devinfo all ready, start to connect wifi and cloud.");
        joyinside_set_event(JOYINSIDE_EVENT_START_WIFI_CONNECT);
        break;

    case JOYINSIDE_INFO_STATE_NOT_WIFI:
    case JOYINSIDE_INFO_STATE_NOT_XIOT_INFO:
        joyinside_log_info("The devinfo not the wifi infomart. start ble configure.");
        joyinside_set_event(JOYINSIDE_EVENT_START_BLE);
        break;
    case JOYINSIDE_INFO_STATE_NOT_JOYINSIDE_INFO:
    case JOYINSIDE_INFO_STATE_NOT_XIOT_PID:
        joyinside_log_info("The system not has the runing info. Wait uart info.");
        _global->state = JOYINSIDE_SYSTEM_STATUS_WAIT_UART_INFO;
        break;
        
    case JOYINSIDE_INFO_STATE_NOT_DID:
    case JOYINSIDE_INFO_STATE_UNKONW:
    default:
        joyinside_log_err("Error in info check(%d), Please check the system log. And restart it.", state);
        esp_restart();
        break;    
    }
    return;
}

static void wifi_connect_start(int event, void *params)
{
    char ssid[32] = {0x00}, psk[64] = {0x00};
    if (get_info_by_key(JOYINSIDE_KV_SSID, ssid, sizeof(ssid)) != JOYINSIDE_OK) {
        joyinside_log_warn("Get the wifi ssid error int wifi connect start.");
        joyinside_set_event(JOYINSIDE_EVENT_INFO_CHECK);
        return;
    }
    int ret = get_info_by_key(JOYINSIDE_KV_PSK, psk, sizeof(psk));
    
    //TBD. check the connect reset to set the event.
    wifi_manager_connect(ssid, (ret == JOYINSIDE_OK) ? psk : NULL);

    _global->state = JOYINSIDE_SYSTEM_STATUES_CONFIGED_NOT_WIFI;

    return;
}

static void wifi_connect_stop(int event, void *params)
{
    joyinside_log_info("Stop the wifi connect.");
    wifi_manager_disconnect();
    return;
}

extern void ble_start(unsigned char mac[6], char *did, uint32_t pid);
static void ble_config_start(int event, void *params)
{
    unsigned char btmac[6] = {0x00};
    ESP_ERROR_CHECK(esp_read_mac(btmac, ESP_MAC_BT));

    uint32_t pid = 0;
     if (get_info_by_key(JOYINSIDE_KV_DEV_PID, (char *)&pid, sizeof(pid)) != JOYINSIDE_OK) {
        joyinside_log_err("Get device pid in start ble configure.");
    }

    ble_start(btmac, global_get_did(), pid);

    _global->state = JOYINSIDE_SYSTEM_STATUES_NOT_CONFIG;
    return;
}

extern void ble_stop();
static void ble_config_stop(int event, void *params)
{
    joyinside_log_info("Stop ble server.");
    ble_stop();
    return;
}

static void net_ready(int event, void *params)
{
    if (_global->state == JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_CLOUDED) {
        //do nothing.
        return;
    }
    if (event != JOYINSIDE_EVENT_NTP_SYNC_SUCCESS) {
        ntp_restart();
    }

#define TIMESTAMP_LIMIT 1750219200 //2025.6.18 12:00:00
    uint64_t timestamp = joyinside_get_timestamp_sec();
    if (timestamp < TIMESTAMP_LIMIT) {
        joyinside_log_warn("Not the time, wait the ntp time.");
        return;
    }
    
    //WIFI Ready 
    _global->state = JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_NOT_CLOUD;

    //Start to connect IOT
    joyinside_iot_cloud_start();

    //Start to connect JoyInside AI cloud
    joyinside_cloud_start_connect();

    return;
}

static void system_reboot()
{
    esp_restart();
}

static void system_reset()
{
    joyinside_kv_del(JOYINSIDE_KV_SSID);
    joyinside_kv_del(JOYINSIDE_KV_PSK);
    joyinside_kv_del(JOYINSIDE_KV_JOYINSIDE_BOTID);
    esp_restart();
}

#if 0
extern int request_ota_version();
extern int get_token(char *);

static void net_ready_process(joyinside_global_t *global)
{
    uint64_t timestamp = joyinside_get_timestamp_sec();
    if (timestamp < TIMESTAMP_LIMIT) {
        joyinside_log_warn("Not the time, wait the ntp time.");
        return;
    }
    //Start to connect JoyInside AI cloud
    joyinside_cloud_start_connect();
    //Start to connect IOT   

    return;
}
#endif

#if 0
static void joyinside_event_process(int state, void *params)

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
            //joyinside_kv_del(JOYINSIDE_KV_SSID);
            //joyinside_kv_del(JOYINSIDE_KV_PSK);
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
            request_iot_public_config(CONFIG_POST_BODY);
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
            if (global_get_did() == NULL || global_dev_cert_get() == NULL) {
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
            if (!g_cloud && (global_get_did() != NULL)) {
                g_cloud = cloud_start(xcp_connect_cb, global_server_url_get(), global_get_did(), global_dev_cert_get(), global_private_key_get());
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

#endif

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
    {JOYINSIDE_EVENT_WIFI_NET_READY, net_ready},                //获取IP和一切正常后，开始连接正常业务逻辑处理
    {JOYINSIDE_EVENT_NTP_SYNC_SUCCESS, net_ready},              //获取NTP时间成功
    //{JOYINSIDE_EVENT_WIFI_CONNECT_FAILED, NULL},                //WIFI连接失败，不处理，由WIFI模块继续重连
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

char *global_get_did()
{
    if (!_global) {
        return NULL;
    }

    if (_global->did) 
        return _global->did;
    
    char did[32] = {0x00};
    if (get_info_by_key(JOYINSIDE_KV_DEV_DID, did, sizeof(did)) == JOYINSIDE_OK) {
        _global->did = strdup(did);
    }

    return _global->did;
}

int global_set_did(char *did)
{
    if (!did) {
        return JOYINSIDE_ERR_INVALID_ARG;
    }
    char *old_did = global_get_did();
    if (did && old_did && 
        strlen(did) == strlen(old_did) && 
        strncmp(old_did, did, strlen(did)) == 0) {
        return JOYINSIDE_OK;
    }

    if (_global) {
        if ( _global->did ) {
            free(_global->did);
            _global->did = NULL;
        }
        _global->did = strdup(did);
    }
    return set_info_by_key(JOYINSIDE_KV_DEV_DID, did, strlen(did));
}

void set_test_info();

void app_main(void)
{
    joyinside_kv_init();

    set_test_info();

    flash_mount_init();
    joyinside_timer_init();
    
    joyinside_event_init(0);

    joyinside_player_init();

    wifi_manager_init();
    ntp_init();

    afe_init(wake_up_process, NULL);
    esp_audio_set_play_vol(PLAYER_DEFAULT_VOLUME);

    joyinside_cloud_init();

    joyinside_iot_cloud_init();

    joyinside_timer_create("meminfo", 3000, meminfo, NULL);

    uart_init();
    uart_handler();

    //UART_INIT();

    //battery_init();
    //battery_calc();
    //return;   

    _global = (joyinside_global_t *)malloc(sizeof(joyinside_global_t));
    if (!_global) {
        joyinside_log_err("OOM at alloc global information.\n");
        return;
    }
    memset(_global, 0x00, sizeof(joyinside_global_t));
    _global->state = JOYINSIDE_SYSTME_STATUS_INIT;

    #if 1
    int state = JOYINSIDE_EVENT_INFO_CHECK, i;
    for ( i = 0; i < sizeof(events)/sizeof(struct event_hander); i ++) {
        if (joyinside_event_register(events[i].event, events[i].event_cb, (void *)_global) != ESP_OK) {
            joyinside_log_err("register state(%d) process error.\n", state);
            return;
        }
    }
    #endif
    
    joyinside_set_event(JOYINSIDE_EVENT_INFO_CHECK);
    
    while (1) {
        //timer_callback();   
        //vTaskDelay(pdMS_TO_TICKS(1000));
        //esp_event_loop_run(event_loop, portMAX_DELAY);
        joyinside_event_run();
    }
    joyinside_event_finish();

    return;
}
