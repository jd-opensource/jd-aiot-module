#include "hal_log.h"
#include "event_definitions.h"
#include "global.h"
#include "wifi_manager.h"
#include "timestamp_calc.h"
#include "dev_info.h"
#include "voice.h"
#include "cloud.h"
#include "hal_err.h"
#include "hal_kv_db.h"

#include "esp_err.h"
#include "nimble_app.h"
#include "nimble_client.h"
#include "esp_mac.h"
#include "voice.h"

#include "protocol.h"
#include "spec_protocol.h"
#include "config_login.h"
#include "evloop.h"
#include "global.h"
#include "air_conditioner_timer.h"
#define NET_CONFIG_TIMEOUT          (30 * 60 * 1000)     // 5 min

ESP_EVENT_DEFINE_BASE(APP_EVENTS);

#define ERROR_MAX_CONT         9
// static int post_error_cont = 0;

#if 0

static void app_auth_handler(void *handler_args, esp_event_base_t base, int32_t id, void *event_data)
{
    hal_log_info("app_auth_handler event received %d", id);
    if (base == APP_EVENTS) {
        switch (id) {
        case APP_EVENT_RECV_WIFI_CONFIG_SUCCEED:
            // 保存配置
            break;
        case APP_EVENT_RECV_WIFI_CONFIG_FAILED:
            break;
        case APP_EVENT_TIME_INIT_SUCCEED:
            // 请求公共配置
            // public_config_post(CONFIG_POST_BODY);
            break;
        case APP_EVENT_PUBLIC_CONFIG_POST_SUCCEED:
            // 请求证书
            // ai_voice_config_analysis(global_ai_config_get());
            // post_error_cont = 0;
            // if (global_did_get() == NULL || global_dev_cert_get() == NULL) {
            //     cert_register_post();
            // } else {
            //     event_manager_post_event(APP_EVENT_CERT_POST_SUCCEED, NULL, 0, portMAX_DELAY);
            // }
            
            break;
        case APP_EVENT_PUBLIC_CONFIG_POST_FAILED:
            if (post_error_cont <= ERROR_MAX_CONT) {
                post_error_cont++;
                int delay_ms = 5000 * post_error_cont;
                vTaskDelay(delay_ms / portTICK_PERIOD_MS);
                event_manager_post_event(APP_EVENT_TIME_INIT_SUCCEED, NULL, 0, portMAX_DELAY);
            }
            break;
        case APP_EVENT_CERT_POST_SUCCEED:
            // 连接XIOT
            post_error_cont = 0;
            // connect_cloud();
            break;
        case APP_EVENT_CERT_POST_FAILED:
            if (post_error_cont <= ERROR_MAX_CONT) {
                post_error_cont ++;
                int delay_ms = 5000 * post_error_cont;
                vTaskDelay(delay_ms / portTICK_PERIOD_MS);
                event_manager_post_event(APP_EVENT_PUBLIC_CONFIG_POST_FAILED, NULL, 0, portMAX_DELAY);
            } else {
                // 重启wifi
                wifi_manager_stop_wifi();
                vTaskDelay(5000 / portTICK_RATE_MS);
                char ssid[128] = {0};
                char psk[128] = {0};
                int ret = wifi_manager_load_config(ssid, psk);
                wifi_manager_connect(ssid, psk);
            }
            break;
        case APP_EVENT_XIOT_CONNECT_SUCCEED:
            time_sync_timer_create();
            // 获取accessKey
            break;
        case APP_EVENT_XIOT_CONNECT_FAILED:
            break;
        case APP_EVENT_DEVICE_TOKEN_SUCCEED:
            vTaskDelay(5000 / portTICK_RATE_MS);
            // BOTID请求
            // if (global_botid_get() == NULL) {
            //     botid_register_post();
            // } else {
            //     event_manager_post_event(APP_EVENT_BOTID_POST_SUCCEED, NULL, 0, portMAX_DELAY);
            // }
            
            break;
        case APP_EVENT_DEVICE_TOKEN_FAILED:
            break;
        case APP_EVENT_BOTID_POST_SUCCEED:
            post_error_cont = 0;
            break;
        case APP_EVENT_BOTID_POST_FAILED:
            if (post_error_cont <= ERROR_MAX_CONT) {
                post_error_cont ++;
                int delay_ms = 5000 * post_error_cont;
                vTaskDelay(delay_ms / portTICK_PERIOD_MS);
                event_manager_post_event(APP_EVENT_DEVICE_TOKEN_SUCCEED, NULL, 0, portMAX_DELAY);
            } else {
                post_error_cont = 0;
                cloud_disconnect();
                vTaskDelay(5000 / portTICK_RATE_MS);
                event_manager_post_event(APP_EVENT_TIME_INIT_SUCCEED, NULL, 0, portMAX_DELAY);
            }
            break;
        default:
            break;
        }
    }
}
#endif

typedef enum {
    JOYINSIDE_INFO_STATE_SUCCESS = 0,
    JOYINSIDE_INFO_STATE_NOT_DID,
    JOYINSIDE_INFO_STATE_NOT_WIFI,
    
    JOYINSIDE_INFO_STATE_NOT_JOYINSIDE_INFO,

    JOYINSIDE_INFO_STATE_NOT_XIOT_PID,
    JOYINSIDE_INFO_STATE_NOT_XIOT_INFO,

    JOYINSIDE_INFO_STATE_UNKONW = 0xFF,
} info_status_t;

static void ble_config_init(void);

static info_status_t devinfo_check(void)
{
    info_status_t status = JOYINSIDE_INFO_STATE_UNKONW;
    #define STRING_MAX      (1024)
    char *tmp = malloc(STRING_MAX);
    if (!tmp) {
        hal_log_err("OOM at alloc devinfo tmp buffer.");
        goto devinfo_check_end;
    }

#if 0
    // if (get_info_by_key(KV_DEV_APPID, tmp, STRING_MAX) != HAL_ERR_OK) {
    //     hal_log_info("Get the appid info failed.");
    //     status = JOYINSIDE_INFO_STATE_NOT_JOYINSIDE_INFO;
    //     goto devinfo_check_end;
    // }
    // hal_log_info("appid: %s", tmp);

    // if (get_info_by_key(KV_ACCESSKEY_ID, tmp, STRING_MAX) != HAL_ERR_OK) {
    //     hal_log_info("Get the accesskey id failed.");
    //     status = JOYINSIDE_INFO_STATE_NOT_JOYINSIDE_INFO;
    //     goto devinfo_check_end;
    // }

    // if (get_info_by_key(KV_VENDORID, tmp, STRING_MAX) != HAL_ERR_OK) {
    //     hal_log_info("Get the vendorid failed.");
    //     status = JOYINSIDE_INFO_STATE_NOT_JOYINSIDE_INFO;
    //     goto devinfo_check_end;
    // }
#endif

    if (get_info_by_key(KV_DEV_PID, tmp, STRING_MAX) != HAL_ERR_OK) {
        hal_log_info("Get the psk failed.");
        status = JOYINSIDE_INFO_STATE_NOT_XIOT_PID;
        goto devinfo_check_end;
    }

    if (get_info_by_key(KV_SSID, tmp, STRING_MAX) != HAL_ERR_OK) {
        hal_log_info("Get the wifi info failed.");
        status = JOYINSIDE_INFO_STATE_NOT_WIFI;
        goto devinfo_check_end;
    }

    if (get_info_by_key(KV_CONFIG_REQUEST_URL, tmp, STRING_MAX) != HAL_ERR_OK) {
        hal_log_info("Get the config url failed.");
        status = JOYINSIDE_INFO_STATE_NOT_XIOT_INFO;
        goto devinfo_check_end;
    }
    status = JOYINSIDE_INFO_STATE_SUCCESS;

devinfo_check_end:
    if (tmp) {
        free(tmp);
    }
    return status;
}

static void joyinside_info_check(void)
{
    info_status_t state = devinfo_check();
    switch ( state ) {
    case JOYINSIDE_INFO_STATE_SUCCESS:
        hal_log_info("The devinfo all ready, start to connect wifi and cloud.");
        ble_config_init();
        event_manager_post_event(SYSTEM_EVENT_START_WIFI_CONNECT, NULL, 0, portMAX_DELAY);
        break;

    case JOYINSIDE_INFO_STATE_NOT_WIFI:
        hal_log_info("The devinfo not the wifi infomart. start ble configure.");
        event_manager_post_event(SYSTEM_EVENT_BLE_INIT, NULL, 0, portMAX_DELAY);
        break;

    case JOYINSIDE_INFO_STATE_NOT_XIOT_INFO: //need bind or disable XioT
        hal_log_info("Not find the xiot info.");
        event_manager_post_event(SYSTEM_EVENT_BLE_INIT, NULL, 0, portMAX_DELAY);
        break;

    case JOYINSIDE_INFO_STATE_NOT_JOYINSIDE_INFO:
    case JOYINSIDE_INFO_STATE_NOT_XIOT_PID:
        hal_log_info("The system not has the runing info. Wait uart info.");
        set_system_status(SYSTEM_STATUS_WAIT_UART_INFO);

        vTaskDelay(10000 / portTICK_PERIOD_MS);
        event_manager_post_event(SYSTEM_EVENT_INFO_CHECK, NULL, 0, portMAX_DELAY);
        break;
        
    case JOYINSIDE_INFO_STATE_NOT_DID:
    case JOYINSIDE_INFO_STATE_UNKONW:
    default:
        hal_log_err("Error in info check(%d), Please check the system log. And restart it.", state);
        esp_restart();
        break;    
    }
    return;
}

#include "wifi_manager.h"
static void wifi_connect_start(void)
{
    if (wifi_manager_is_connected()) {
        return;
    }
    if (wifi_manager_is_connecting()) {
        hal_log_warn("wifi is connecting, Disconnecting!");
        // event_manager_post_event(SYSTEM_EVENT_WIFI_CONNECT_FAILED, NULL, 0, portMAX_DELAY);
        // return;
        stop_reconnect_timer();
        esp_wifi_disconnect();
    }

    esp_err_t err = esp_wifi_set_ps(WIFI_PS_NONE);
    if (err != ESP_OK) {
        hal_log_warn("esp_wifi_set_ps failed: %s", esp_err_to_name(err));
    }

    char ssid[32] = {0}, psk[64] = {0x00};
    if (get_info_by_key(KV_SSID, ssid, sizeof(ssid)) != HAL_OK) {
        hal_log_warn("Get the wifi ssid error int wifi connect start.");
        event_manager_post_event(SYSTEM_EVENT_INFO_CHECK, NULL, 0, portMAX_DELAY);
        return;
    }
    int ret = get_info_by_key(KV_PSK, psk, sizeof(psk));

    wifi_manager_connect(ssid, (ret == HAL_OK) ? psk : NULL);

    set_system_status(SYSTEM_STATUS_CONFIGED_NOT_WIFI);
    event_manager_post_event(SYSTEM_EVENT_WIFI_CONNECTING, NULL, 0, portMAX_DELAY);
}

#include "esp_sntp.h"
#include "time.h"
// NTP时间同步回调函数
static void ntp_sync_callback(struct timeval *tv)
{
    time_t now;
    struct tm timeinfo;
    time(&now);
    localtime_r(&now, &timeinfo);

    char strftime_buf[64];
    strftime(strftime_buf, sizeof(strftime_buf), "%c", &timeinfo);
    hal_log_info("NTP time sync success: %s", strftime_buf);

    settimeofday(tv, NULL);

    hal_log_info("NTP sync callback end.");
    event_manager_post_event(SYSTEM_EVENT_NTP_SYNC_SUCCESS, NULL, 0, portMAX_DELAY);
}

// #define NTP_INIT_STATUS
static int _g_ntp_init_status = 0;
// 初始化NTP时间同步
static void init_ntp(void)
{
    if (_g_ntp_init_status) {
        hal_log_err("ntp server has been successgfully initialized.");
        hal_log_info("sntp restart.");
        esp_sntp_restart();
        return;
    }
    _g_ntp_init_status = 1;
    hal_log_info("Initialize NTP time sync...");

    setenv("TZ", "CST-8", 1);
    tzset();
    esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "ntp.aliyun.com");
    esp_sntp_setservername(1, "cn.ntp.org.cn");
    esp_sntp_setservername(2, "cn.pool.ntp.org");
    esp_sntp_setservername(3, "time1.cloud.tencent.com");
    esp_sntp_setservername(4, "time2.cloud.tencent.com");
    esp_sntp_setservername(5, "time3.cloud.tencent.com");
    esp_sntp_setservername(6, "time4.cloud.tencent.com");
    esp_sntp_setservername(7, "time5.cloud.tencent.com");
    esp_sntp_setservername(8, "ntp.tuna.tsinghua.edu.cn");
    esp_sntp_set_time_sync_notification_cb(ntp_sync_callback);
    esp_sntp_set_sync_mode(SNTP_SYNC_MODE_SMOOTH);
    esp_sntp_init();
}

static uint64_t g_connect_timer = 0;

static void xcp_connect_cb_inloop(void *p)
{
    int is_connect = (int) p;
    hal_log_info("xcp connect(%d)", is_connect);
    if (!get_xcp_client_ctx()) {
        return;
    }
    if (is_connect) {     
        if (g_connect_timer) {
            evloop_timer_cancel(get_global_evloop(), g_connect_timer);
            g_connect_timer = 0;
        }

        char id[21];
        xcp_client_get_packet_id(get_xcp_client_ctx(), id);
        cJSON *get_access_key = xiot_get_access_key_query_iq_create(id);
        xcp_client_send(get_xcp_client_ctx(), get_access_key);
        cJSON_Delete(get_access_key);


        device_info_notify(get_xcp_client_ctx());
        device_timer_notify(get_xcp_client_ctx());

        reset_req_notify_all_timeout(10);
        set_system_status(SYSTEM_STATUS_CONFIGED_WIFIED_CLOUDED);
    } else {
        set_system_status(SYSTEM_STATUS_CONFIGED_WIFIED_NOT_CLOUD);
        event_manager_post_event(SYSTEM_EVENT_XIOT_CLOUD_DISCONNECTED, NULL, 0, portMAX_DELAY);
    }
}

static void xcp_connect_cb(void *param, int is_connect)
{
    evloop_run(get_global_evloop(), xcp_connect_cb_inloop, NULL, (void *)is_connect);
}

static void connect_cloud(void)
{
    if (iot_cloud_is_connected()) {
        set_system_status(SYSTEM_STATUS_CONFIGED_WIFIED_CLOUDED);
        return;
    }
    set_system_status(SYSTEM_STATUS_CONFIGED_WIFIED_NOT_CLOUD);
    cloud_start(xcp_connect_cb);
}

static uint64_t g_netconfig_timer = 0;
static uint8_t g_adv_running = 0;
static void config_mode_timeout(void *p) 
{
    hal_log_warn("ble pairing timeout!, trigger SYSTEM_EVENT_BLE_NETWORK_TIMEOUT event");
    if (wifi_manager_clear_config()) {
        hal_log_err("wifi_manager_clear_config failed");
    }
    event_manager_post_event(SYSTEM_EVENT_BLE_NETWORK_TIMEOUT, NULL, 0, portMAX_DELAY);
}
static void config_mode_start(int timeout)
{
    if (g_adv_running) {
        hal_log_info("NimBLE is running !");
        return;
    }
    g_adv_running = 1;

    nimble_adv_start();

    if (g_netconfig_timer) {
        evloop_timer_cancel(get_global_evloop(), g_netconfig_timer);
        g_netconfig_timer = 0;
    }    
    g_netconfig_timer = evloop_timer_create(get_global_evloop(), timeout, 0, config_mode_timeout, NULL, NULL);
}
static void config_mode_stop(void)
{
    if (!g_adv_running) {
        hal_log_err("Nimble is not running!");
        return;
    }

    g_adv_running = 0;

    hal_log_warn("ble pairing stop, stop ble advertise");
    nimble_adv_stop();
    if (g_netconfig_timer) {
        evloop_timer_cancel(get_global_evloop(), g_netconfig_timer);
        g_netconfig_timer = 0;
    }
    
}

static int _g_ble_init = 0;
static void ble_config_init(void)
{
    if (_g_ble_init) {
        hal_log_err("ble has been successfully initialized.");
        return;
    }
    unsigned char mac[6];
    ESP_ERROR_CHECK(esp_read_mac(mac, ESP_MAC_BT));
    hal_log_info("module mac: %02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4],mac[5]);
    char dev_name[32];
    snprintf(dev_name, sizeof(dev_name), "JD.IoT.%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2], mac[3], mac[4],mac[5]);

    uint32_t pid = 0;
    uint16_t model_id = 0;
    if (get_info_by_key(KV_DEV_PID, (char *)&pid, sizeof(pid)) != HAL_OK) {
        hal_log_err("Get device pid in start ble configure.");
        return;
    }
    if (get_info_by_key(KV_DEV_MODEL_ID, (char *)&model_id, sizeof(model_id)) != HAL_OK ) {
        hal_log_warn("Get device model id error.");
        return;
    }    

    nimble_app_start(dev_name, global_did_get(), mac, pid, model_id);
    _g_ble_init = 1;

    return;
}

static void system_factory_inloop(void *p)
{
    protocol_request(PROTOCOL_CMD_RESET_NOTIFY_REQ, NULL, 0, NULL);

    cloud_disconnect();

    cloud_info_delete();
    wifi_manager_clear_config();
    hal_kv_del(KV_ACCESS_POINT_URL);
    set_ble_bind_info(NULL);
    // set_config_request_url(NULL);
    hal_kv_del(KV_BOTID);
    timer_props_reset();

    esp_restart();

    config_mode_start(NET_CONFIG_TIMEOUT);
}

void system_factory(void)
{
    evloop_run(get_global_evloop(), system_factory_inloop, NULL, NULL);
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
        hal_log_err("wifi manager scan start failed!");
    }
}
static void wifi_scan_timer_stop(void)
{
    wifi_manager_stop_scan();
}

static void system_event_handler(void *handler_args, esp_event_base_t base, int32_t id, void *event_base)
{
    if (base == APP_EVENTS) {
        hal_log_info("event id: %d", id);
        switch (id) {
        case SYSTEM_EVENT_INFO_CHECK:
            joyinside_info_check();
        break;
        case SYSTEM_EVENT_START_WIFI_CONNECT:
            wifi_connect_start();
        break;
        case SYSTEM_EVENT_WIFI_CONNECTING:
            hal_log_debug("SYSTEM_EVENT_WIFI_CONNECTING wait wifi connect...");
        break;
        case SYSTEM_EVENT_WIFI_CONNECTED:
            init_ntp();
            event_manager_post_event(SYSTEM_EVENT_STOP_BLE_PROV, NULL, 0, portMAX_DELAY);
            set_system_status(SYSTEM_STATUS_CONFIGED_WIFIED_AND_INIT);
        break;
        case SYSTEM_EVENT_WIFI_CONNECT_FAILED:
            set_system_status(SYSTEM_STATUS_CONFIGED_NOT_WIFI);
        break;
        case SYSTEM_EVENT_STOP_WIFI:
            set_system_status(SYSTEM_STATUS_CONFIGED_NOT_WIFI);
        break;
        case SYSTEM_EVENT_BLE_INIT:
            ble_config_init();
            wifi_scan_timer_start();
            set_system_status(SYSTEM_STATUS_NOT_CONFIG);
            event_manager_post_event(SYSTEM_EVENT_START_BLE_PROV, NULL, 0, portMAX_DELAY);
        break;
        case SYSTEM_EVENT_START_BLE_PROV:
            config_mode_start(NET_CONFIG_TIMEOUT);
        break;
        case SYSTEM_EVENT_STOP_BLE_PROV:
            wifi_scan_timer_stop();
            config_mode_stop();
            // event_manager_post_event(SYSTEM_EVENT_INFO_CHECK, NULL, 0, portMAX_DELAY);
        break;
        case SYSTEM_EVENT_BLE_NETWORK_SUCCESS:
            // config_mode_stop();
            event_manager_post_event(SYSTEM_EVENT_INFO_CHECK, NULL, 0, portMAX_DELAY);
        break;
        case SYSTEM_EVENT_BLE_NETWORK_TIMEOUT:
            config_mode_stop();
            set_system_status(SYSTEM_STATUS_UNKNOW);
        break;
        case SYSTEM_EVENT_PREPARE_INIT:
            evloop_run(get_global_evloop(), config_login_prepare_evloop, NULL, NULL);
        break;
        case SYSTEM_EVENT_NTP_SYNC_SUCCESS:
            protocol_write_time(NULL, 0, NULL);
            event_manager_post_event(SYSTEM_EVENT_PREPARE_INIT, NULL, 0, portMAX_DELAY);
        break;
        case SYSTEM_EVENT_CONNECT_CLOUD:
            if (global_audio_config_str_get() == NULL) {
                event_manager_post_event(SYSTEM_EVENT_PREPARE_INIT, NULL, 0, portMAX_DELAY);
            } else {
                hal_log_debug("%s", global_audio_config_str_get());                
            }
            ai_voice_config_analysis(global_audio_config_str_get());
            connect_cloud();
        break;
        case SYSTEM_EVENT_XIOT_CLOUD_CONNECTED:
            {
                char botid_url[257] = {0};
                if (global_botid_get() == NULL) {
                    if (get_info_by_key(KV_AI_BOTID_URL, botid_url, sizeof(botid_url)) == HAL_OK) {
                        if (request_botid_login(botid_url, global_device_token_get()) != HAL_OK) {
                            vTaskDelay(10000 / portTICK_PERIOD_MS);
                            event_manager_post_event(SYSTEM_EVENT_XIOT_CLOUD_CONNECTED, NULL, 0, portMAX_DELAY);
                        }
                    }
                }

                protocol_req_notify_all();
                // event_manager_post_event(SYSTEM_EVENT_STOP_BLE_PROV, NULL, 0, portMAX_DELAY);
            }
        break;
        case SYSTEM_EVENT_XIOT_CLOUD_DISCONNECTED:
        break;
        case SYSTEM_EVENT_REBOOT:
            cloud_disconnect();
            esp_restart();
        break;
        case SYSTEM_EVENT_RESET:
            system_factory();
        break;

        default:
        break;
        }
    }
}

void register_app_event_handlers(void)
{
    event_manager_register_handler(APP_EVENTS, SYSTEM_EVENT_INFO_CHECK              , system_event_handler, NULL);
    event_manager_register_handler(APP_EVENTS, SYSTEM_EVENT_START_WIFI_CONNECT      , system_event_handler, NULL);
    event_manager_register_handler(APP_EVENTS, SYSTEM_EVENT_WIFI_CONNECTING         , system_event_handler, NULL);
    event_manager_register_handler(APP_EVENTS, SYSTEM_EVENT_WIFI_CONNECTED          , system_event_handler, NULL);
    event_manager_register_handler(APP_EVENTS, SYSTEM_EVENT_WIFI_CONNECT_FAILED     , system_event_handler, NULL);
    event_manager_register_handler(APP_EVENTS, SYSTEM_EVENT_STOP_WIFI               , system_event_handler, NULL);
    event_manager_register_handler(APP_EVENTS, SYSTEM_EVENT_BLE_INIT                , system_event_handler, NULL);
    event_manager_register_handler(APP_EVENTS, SYSTEM_EVENT_START_BLE_PROV          , system_event_handler, NULL);
    event_manager_register_handler(APP_EVENTS, SYSTEM_EVENT_STOP_BLE_PROV           , system_event_handler, NULL);
    event_manager_register_handler(APP_EVENTS, SYSTEM_EVENT_BLE_NETWORK_SUCCESS     , system_event_handler, NULL);
    event_manager_register_handler(APP_EVENTS, SYSTEM_EVENT_BLE_NETWORK_TIMEOUT     , system_event_handler, NULL);
    event_manager_register_handler(APP_EVENTS, SYSTEM_EVENT_PREPARE_INIT            , system_event_handler, NULL);
    event_manager_register_handler(APP_EVENTS, SYSTEM_EVENT_NTP_SYNC_SUCCESS        , system_event_handler, NULL);
    event_manager_register_handler(APP_EVENTS, SYSTEM_EVENT_CONNECT_CLOUD           , system_event_handler, NULL);
    event_manager_register_handler(APP_EVENTS, SYSTEM_EVENT_XIOT_CLOUD_CONNECTED    , system_event_handler, NULL);
    event_manager_register_handler(APP_EVENTS, SYSTEM_EVENT_XIOT_CLOUD_DISCONNECTED , system_event_handler, NULL);
    event_manager_register_handler(APP_EVENTS, SYSTEM_EVENT_REBOOT                  , system_event_handler, NULL);
    event_manager_register_handler(APP_EVENTS, SYSTEM_EVENT_RESET                   , system_event_handler, NULL);
}

#if 0
void register_app_event_handlers(void)
{
    event_manager_register_handler(APP_EVENTS, APP_EVENT_RECV_WIFI_CONFIG_SUCCEED, app_auth_handler, NULL);
    event_manager_register_handler(APP_EVENTS, APP_EVENT_RECV_WIFI_CONFIG_FAILED, app_auth_handler, NULL);
    event_manager_register_handler(APP_EVENTS, APP_EVENT_TIME_INIT_SUCCEED, app_auth_handler, NULL);
    event_manager_register_handler(APP_EVENTS, APP_EVENT_PUBLIC_CONFIG_POST_SUCCEED, app_auth_handler, NULL);
    event_manager_register_handler(APP_EVENTS, APP_EVENT_PUBLIC_CONFIG_POST_FAILED, app_auth_handler, NULL);
    event_manager_register_handler(APP_EVENTS, APP_EVENT_CERT_POST_SUCCEED, app_auth_handler, NULL);
    event_manager_register_handler(APP_EVENTS, APP_EVENT_CERT_POST_FAILED, app_auth_handler, NULL);
    event_manager_register_handler(APP_EVENTS, APP_EVENT_XIOT_CONNECT_SUCCEED, app_auth_handler, NULL);
    event_manager_register_handler(APP_EVENTS, APP_EVENT_DEVICE_TOKEN_SUCCEED, app_auth_handler, NULL);
    event_manager_register_handler(APP_EVENTS, APP_EVENT_DEVICE_TOKEN_FAILED, app_auth_handler, NULL);
    event_manager_register_handler(APP_EVENTS, APP_EVENT_BOTID_POST_SUCCEED, app_auth_handler, NULL);
    event_manager_register_handler(APP_EVENTS, APP_EVENT_BOTID_POST_FAILED, app_auth_handler, NULL);
}
#endif