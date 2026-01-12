#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_system.h"
#include "nvs_flash.h"
#include "esp_mac.h"
#include "esp_sntp.h"
#include "time.h"

#include "wifi_manager.h"
#include "nimble_app.h"
#include "nimble_client.h"

#include "evloop.h"
#include "hal_log.h"
#include "hal_kv_db.h"
#include "xcp_client.h"

#include "dev_info.h"
#include "hal_err.h"
#include "voice.h"
#include "uart_handler.h"
#include "ac_protocol.h"
#include "cloud.h"
#include "global.h"
#include "http_auth.h"
#include "timestamp_calc.h"
#include "transmission_timing.h"
#include "air_conditioner_timer.h"

#define NET_CONFIG_TIMEOUT          (5 * 60 * 1000)     // 5 min
#define NET_CONFIG_TIMEOUT2         (100 * 60 * 1000)   // 100 min


static void *g_evloop = NULL;
static void *q_evloop = NULL;

static uint64_t g_netconfig_timer = 0;
static uint64_t g_connect_timer = 0;
static void *g_cloud = NULL;
static char *g_wifi_ssid = NULL;
static char *g_wifi_psk = NULL;
static int g_ntp_init = 0;

void *get_global_evloop(void)
{
    return g_evloop;
}

void *get_quick_evloop(void)
{
    return q_evloop;
}

void *get_xcp_client_ctx(void)
{
    return g_cloud;
}

static void ble_config_cb(void *usr_data, const char *server_url, const char *cert_token, const char *ssid, const char *psk, const char *timestamp_str, void *raw_param);
static void ble_bind_cb(const uint8_t *mac_addr);
static void xcp_connect_cb(void *param, int is_connect);
static int cloud_mode_start(void);
static void config_mode_start(int timeout);

void nimble_app_restart(void)
{
    nimble_client_set_notify_callback(voice_notify_handler);
    nimble_client_bind_success_callback(ble_bind_cb);

    uint8_t mac[6];
    ESP_ERROR_CHECK(esp_read_mac(mac, ESP_MAC_BT));
    hal_log_info("module mac: %02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4],mac[5]);
    char dev_name[32];
    snprintf(dev_name, sizeof(dev_name), "JD.AC.%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2], mac[3], mac[4],mac[5]);

    nimble_app_start(dev_name, global_did_get(), mac, get_ac_pid());
}

static void system_factory_inloop(void *p)
{
    if (g_cloud) {
        cloud_stop(g_cloud);
        g_cloud = NULL;
    }
    cloud_info_delete();
    wifi_manager_clear_config();
    hal_kv_del(KV_SERVER_URL);
    set_ble_bind_info(NULL);
    set_config_request_url(NULL);
    set_botid(NULL);
    timer_props_reset();
    esp_restart();
    config_mode_start(NET_CONFIG_TIMEOUT);
}

void system_factory(void)
{
    evloop_run(get_global_evloop(), system_factory_inloop, NULL, NULL);
}

void connect_cloud(void)
{
    if (!g_cloud && (global_did_get() != NULL)) {
        g_cloud = cloud_start(xcp_connect_cb, global_server_url_get(), global_did_get(), global_dev_cert_get(), global_private_key_get(), get_ac_device_type());
    }
}

void disconnect_cloud(void)
{
    if (g_cloud) {
        cloud_stop(g_cloud);
        g_cloud = NULL;
    }
}

// NTP时间同步回调函数
static void ntp_sync_callback(struct timeval *tv)
{
    time_t now;
    struct tm timeinfo;
    time(&now);
    localtime_r(&now, &timeinfo);

    char strftime_buf[64];
    strftime(strftime_buf, sizeof(strftime_buf), "%c", &timeinfo);
    hal_log_info("NTP时间同步成功: %s", strftime_buf);

    settimeofday(tv, NULL);

    hal_log_info("NTP sync callback end.");
}

// 初始化NTP时间同步
static void init_ntp(void)
{
    g_ntp_init = 1;
    hal_log_info("初始化NTP时间同步...");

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

static void xcp_connect_cb_inloop(void *p)
{
    int is_connect = (int) p;
    hal_log_info("xcp connect(%d)\n", is_connect);
    if (!g_cloud) {
        wifi_set_connect_status(WIFI_TIMEOUT_CLOSE_LED);
        return;
    }
    if (is_connect) {
        ac_query_status();
        
        wifi_set_connect_status(WIFI_CONNECT_NORMAL_ALWAYS_ON);
        if (g_connect_timer) {
            evloop_timer_cancel(get_global_evloop(), g_connect_timer);
            g_connect_timer = 0;
        }

        event_manager_post_event(APP_EVENT_XIOT_CONNECT_SUCCEED, NULL, 0, portMAX_DELAY);

        char id[21];
        xcp_client_get_packet_id(get_xcp_client_ctx(), id);
        cJSON *get_access_key = xiot_get_access_key_query_iq_create(id);
        xcp_client_send(g_cloud, get_access_key);
        cJSON_Delete(get_access_key);

        device_prop_air_conditioner_notify(get_xcp_client_ctx(), NULL);
        device_info_notify(get_xcp_client_ctx());
        device_timer_notify(get_xcp_client_ctx());
    } else {
        event_manager_post_event(APP_EVENT_XIOT_CONNECT_FAILED, NULL, 0, portMAX_DELAY);
        wifi_set_connect_status(WIFI_TIMEOUT_CLOSE_LED);
    }
}

static void xcp_connect_cb(void *param, int is_connect)
{
    evloop_run(get_global_evloop(), xcp_connect_cb_inloop, NULL, (void *)is_connect);
}

void wifi_event_callback(wifi_mgr_event_t event, void *data)
{
    if (event == WIFI_MGR_EVENT_SCAN_DONE) {
        hal_log_info(">>> WIFI_MGR_EVENT_SCAN_DONE");
    } else if (event == WIFI_MGR_EVENT_GOT_IP) {
        hal_log_info(">>> WIFI_MGR_EVENT_GOT_IP");
        wifi_set_connect_status(WIFI_TIMEOUT_CLOSE_LED);
        if (!g_ntp_init) {
            init_ntp();
        }
        event_manager_post_event(APP_EVENT_TIME_INIT_SUCCEED, NULL, 0, portMAX_DELAY);
    } else if (event == WIFI_MGR_EVENT_DISCONNECTED) {
        hal_log_info("WIFI_MGR_EVENT_DISCONNECTED");
        if (g_cloud) {
            cloud_stop(g_cloud);
            g_cloud = NULL;
        }
        wifi_set_connect_status(WIFI_TIMEOUT_CLOSE_LED);
    }
    return ;
}

static int cloud_mode_start(void)
{
    char ssid[128] = {0};
    char psk[128] = {0};

    int ret = wifi_manage_load_config(ssid, psk);
    if (ret != 0) {
        hal_log_err(">>> wifi_manager_load_config failed");
        return ret;
    }

    wifi_manager_connect(ssid, psk);
    return 0;
}
static void config_mode_timeout(void *p) 
{
    hal_log_warn("ble pairing timeout!, stop ble advertise");
    wifi_set_connect_status(WIFI_TIMEOUT_CLOSE_LED);
    nimble_adv_stop();
    g_netconfig_timer = 0;
    esp_err_t err = wifi_manager_stop_wifi();
    if (err != ESP_OK) {
        hal_log_err("wifi_manager_stop_wifi failed");
    }
}
static void config_mode_start(int timeout)
{
    wifi_set_connect_status(WIFI_DISCONNECT_LED_BLINK);
    nimble_adv_start();
    g_netconfig_timer = evloop_timer_create(get_global_evloop(), timeout, 0, config_mode_timeout, NULL, NULL);
}

static void connect_cloud_timeout(void *p)
{
    g_connect_timer = 0;
    if (g_cloud) {
        cloud_stop(g_cloud);
        g_cloud = NULL;
    }
    if (g_wifi_ssid) {
        free(g_wifi_ssid);
        g_wifi_ssid = NULL;
    }
    if (g_wifi_psk) {
        free(g_wifi_psk);
        g_wifi_psk = NULL;
    }
    config_mode_start(NET_CONFIG_TIMEOUT);
}

static void ble_config_cb(void *usr_data, const char *server_url, const char *cert_token, const char *ssid, const char *psk, const char *timestamp_str, void *raw_param)
{
    if (server_url == NULL) {
        public_config_url_set(PUBLIC_CONFIG_REQUEST_DEFAULT_URL);
    } else {
        public_config_url_set(server_url);
    }

    if (cert_token != NULL) {
        int ret = global_cert_token_set(cert_token);
        if (ret != 0) {
            hal_log_warn("save deviceToken: %s failed, ret = %d", cert_token, ret);
        }
    }

    if (timestamp_str != NULL) {
        uint64_t timestamp = strtoull(timestamp_str, NULL, 10);
        hal_log_info("timestamp: %llu", timestamp);
        int ret = timestamp_set(timestamp);
        if (ret != 0) {
            hal_log_err("save timestamp: %s failed, ret = %d", timestamp_str, ret);
        }
    }

    if (g_wifi_ssid) {
        free(g_wifi_ssid);
    }
    if (g_wifi_psk) {
        free(g_wifi_psk);
    }
    g_wifi_ssid = strdup(ssid);
    g_wifi_psk = strdup(psk);

    if ((g_wifi_ssid != NULL) && (g_wifi_psk != NULL)) {
        wifi_manager_save_config(g_wifi_ssid, g_wifi_psk);
    }

    if (g_netconfig_timer) {
        evloop_timer_cancel(get_global_evloop(), g_netconfig_timer);
        g_netconfig_timer = 0;
    }
    nimble_adv_stop();

    wifi_manager_connect(ssid, psk);
    g_connect_timer = evloop_timer_create(get_global_evloop(), NET_CONFIG_TIMEOUT2, 0, connect_cloud_timeout, NULL, NULL);
}

static void ble_bind_cb(const uint8_t *mac_addr)
{
    ble_bind_info_t bind_info;
    memcpy(bind_info.mac, mac_addr, 6);
    bind_info.status = BLE_BIND_STATUS_TRUE;
    set_ble_bind_info(&bind_info);

    ac_control_buzzer(BUZZER_SOUND_ONCE);
    hal_log_info("remote ble bind success; mac addr: 0x%02x%02x%02x%02x%02x%02x", mac_addr[0], mac_addr[1], mac_addr[2], mac_addr[3], mac_addr[4], mac_addr[5]);
}

static void timer_callback(void *user)
{
    printf("free heap size: %ld, internal size: %ld, minimum size: %ld, firm version: %s\n",
            esp_get_free_heap_size(),
            esp_get_free_internal_heap_size(),
            esp_get_minimum_free_heap_size(),
            FIRM_VERSION);
#if VOICE_TRANSMISSION_TIMING_FLAG
    static int counter = 0;
    counter++;
    if (counter >= 300) {
        transmission_timing_print_statistics();
        counter = 0;
    }
#endif

    static int counter = 0;
    counter++;
    if (counter >= 60 * 1000) {
        counter = 0;
        ac_query_status();
    }
}

void app_main(void)
{
    hal_kv_init();

    hal_log_set_level(HAL_LOG_LEVEL_INFO);
    hal_log_info("aircondition app version: %s", FIRM_VERSION);
    hal_log_info("firmware build time: %s %s", __DATE__, __TIME__);

    uart_init();

    q_evloop = evloop_thread_create2("q_evloop", 1024 * 2, 6);
    g_evloop = evloop_thread_create2("g_evloop", 1024 * 4, 5);

    // 初始化时间测量模块
    // transmission_timing_init();
    // 初始化全局配置
    global_config_init();

    ESP_ERROR_CHECK(event_manager_init());
    register_app_event_handlers();

    wifi_manager_init();
    wifi_manager_register_callback(wifi_event_callback);

    voice_process_handler();
    nimble_client_set_notify_callback(voice_notify_handler);
    nimble_client_bind_success_callback(ble_bind_cb);

    uart_recive_handler();
    ac_query_status();

    audio_message_set();

    uint8_t mac[6];
    ESP_ERROR_CHECK(esp_read_mac(mac, ESP_MAC_BT));
    hal_log_info("module mac: %02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4],mac[5]);
    char dev_name[32];
    snprintf(dev_name, sizeof(dev_name), "JD.AC.%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2], mac[3], mac[4],mac[5]);

    vTaskDelay(2000 / portTICK_PERIOD_MS);
    nimble_app_set_cb(ble_config_cb, NULL);
    hal_log_info("PID:%d", get_ac_pid());
    nimble_app_start(dev_name, global_did_get(), mac, get_ac_pid());

    if (cloud_mode_start()) {
        config_mode_start(NET_CONFIG_TIMEOUT);
    }

    esp_err_t err = ac_timer_init();
    if (err != ESP_OK) {
        hal_log_err("ac_timer_init failed");
    }

    evloop_timer_create(get_global_evloop(), 1000, 1, timer_callback, NULL, NULL);
}
