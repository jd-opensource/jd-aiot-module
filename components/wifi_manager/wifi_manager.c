#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

#include "wifi_manager.h"
#include "hal_err.h"
#include "hal_log.h"
#include "dev_info.h"
#include "hal_kv_db.h"

#define WIFI_MGR_DEFAULT_RECONNECT_INTERVAL_MS   (3000)
#define WIFI_MGR_MAX_RECONNECT_INTERVAL_MS       (30000)
#define WIFI_MGR_DISCONNECT_SETTLE_MS            (100)
#define WIFI_MGR_INVALID_RSSI                    (-127)
#define SCAN_DEFAULT_MAX_AP_NUM                  (10)

typedef enum {
    SCAN_MODE_NONE = 0,
    SCAN_MODE_PERIODIC,
    SCAN_MODE_BLOCKING,
    SCAN_MODE_BLOCKED,
} scan_mode_t;

/**
 * @brief  WiFi manager internal context
 */
typedef struct {
    wifi_mgr_state_t state;
    wifi_mgr_config_t config;
    wifi_mgr_event_cb_t event_callback;
    esp_timer_handle_t reconnect_timer;
    bool initialized;
    esp_netif_t *sta_netif;
    uint8_t reconnect_attempts;

    esp_timer_handle_t scan_timer;          /*!< Scan interval timer */
    esp_timer_handle_t scan_total_timer;    /*!< Total scan duration timer */
    uint64_t scan_interval_us;              /*!< Scan interval timer period, used to resume after a blocking scan */
    wifi_mgr_ap_info_t *scan_results;  /*!< Cached scan results, heap allocated */
    uint16_t scan_result_count;        /*!< Number of cached APs */
    uint16_t scan_max_ap_num;          /*!< Maximum number of cached APs */
    scan_mode_t scan_mode;             /*!< Current scan mode, mutually exclusive */
} wifi_manager_ctx_t;

static wifi_manager_ctx_t g_wifi_ctx = {0};

static void wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data);
static void ip_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data);
static void reconnect_timer_callback(void *arg);
static void set_state_and_notify(wifi_mgr_state_t new_state);
static void stop_reconnect_timer(void);
static void reset_reconnect_backoff(void);
static esp_err_t schedule_reconnect(void);
static void scan_interval_timer_callback(void *arg);
static void scan_total_timer_callback(void *arg);
static void do_one_scan(void);
static void free_scan_results(void);

/* ==================== Core interface ==================== */

esp_err_t wifi_manager_init(void)
{
    if (g_wifi_ctx.initialized) {
        return ESP_OK;
    }

    hal_log_info("Init WiFi Manager");

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    g_wifi_ctx.sta_netif = esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    /* Credentials are persisted by the application via KV storage, keep WiFi config in RAM only */
    esp_err_t err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (err != ESP_OK) {
        hal_log_err("Set WiFi storage to RAM failed: %s", esp_err_to_name(err));
        return err;
    }

    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &ip_event_handler, NULL));

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());

    const esp_timer_create_args_t reconnect_timer_args = {
        .callback = reconnect_timer_callback,
        .arg = NULL,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "wifi_reconnect",
        .skip_unhandled_events = true,
    };
    err = esp_timer_create(&reconnect_timer_args, &g_wifi_ctx.reconnect_timer);
    if (err != ESP_OK) {
        hal_log_err("Create reconnect timer failed: %s", esp_err_to_name(err));
        return err;
    }

    g_wifi_ctx.state = WIFI_MGR_IDLE;
    g_wifi_ctx.initialized = true;

    hal_log_info("WiFi manager init success");
    return ESP_OK;
}

void wifi_manager_deinit(void)
{
    if (!g_wifi_ctx.initialized) {
        return;
    }

    hal_log_info("Deinit WiFi Manager");

    wifi_manager_stop_scan();

    stop_reconnect_timer();
    if (g_wifi_ctx.reconnect_timer) {
        esp_timer_delete(g_wifi_ctx.reconnect_timer);
        g_wifi_ctx.reconnect_timer = NULL;
    }

    esp_event_handler_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler);
    esp_event_handler_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, &ip_event_handler);

    esp_wifi_stop();
    esp_wifi_deinit();
    esp_netif_destroy(g_wifi_ctx.sta_netif);

    memset(&g_wifi_ctx, 0, sizeof(g_wifi_ctx));
}

esp_err_t wifi_manager_connect_with_config(const wifi_mgr_config_t *config)
{
    if (!g_wifi_ctx.initialized || !config) {
        hal_log_err("Connect failed: manager not initialized or config is NULL");
        return ESP_ERR_INVALID_ARG;
    }

    size_t ssid_len = strnlen(config->ssid, sizeof(config->ssid));
    if (ssid_len == 0 || ssid_len >= sizeof(config->ssid)) {
        hal_log_err("Connect failed: SSID is empty or not NUL-terminated within %u bytes",
                    (unsigned)sizeof(config->ssid));
        return ESP_ERR_INVALID_ARG;
    }

    hal_log_info("Connecting WiFi: %s", config->ssid);

    /* An in-progress or established connection must be torn down first */
    if (g_wifi_ctx.state == WIFI_MGR_CONNECTING || g_wifi_ctx.state == WIFI_MGR_CONNECTED) {
        stop_reconnect_timer();
        reset_reconnect_backoff();
        esp_err_t err = esp_wifi_disconnect();
        if (err != ESP_OK) {
            hal_log_warn("Disconnect before reconnect failed: %s", esp_err_to_name(err));
        }
        vTaskDelay(pdMS_TO_TICKS(WIFI_MGR_DISCONNECT_SETTLE_MS));
    }

    memcpy(&g_wifi_ctx.config, config, sizeof(wifi_mgr_config_t));
    reset_reconnect_backoff();

    wifi_config_t wifi_config = {0};
    snprintf((char *)wifi_config.sta.ssid, sizeof(wifi_config.sta.ssid), "%s", config->ssid);
    snprintf((char *)wifi_config.sta.password, sizeof(wifi_config.sta.password), "%s", config->password);

    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &wifi_config);
    if (err != ESP_OK) {
        hal_log_err("Set WiFi config failed: %s", esp_err_to_name(err));
        return err;
    }

    set_state_and_notify(WIFI_MGR_CONNECTING);
    err = esp_wifi_connect();
    if (err != ESP_OK) {
        hal_log_err("Start WiFi connection failed: %s", esp_err_to_name(err));
        set_state_and_notify(WIFI_MGR_FAILED);
    }
    return err;
}

esp_err_t wifi_manager_connect(const char *ssid, const char *password)
{
    if (!ssid) {
        hal_log_err("Connect failed: ssid is NULL");
        return ESP_ERR_INVALID_ARG;
    }

    wifi_mgr_config_t config = {
        .auto_reconnect = true,
        .reconnect_interval_ms = WIFI_MGR_DEFAULT_RECONNECT_INTERVAL_MS,
    };

    strncpy(config.ssid, ssid, sizeof(config.ssid) - 1);
    if (password) {
        strncpy(config.password, password, sizeof(config.password) - 1);
    }

    esp_err_t ret = wifi_manager_connect_with_config(&config);
    if (ret != ESP_OK) {
        hal_log_err("Connecting WiFi Failed: %s", esp_err_to_name(ret));
    }

    return ret;
}

esp_err_t wifi_manager_disconnect(void)
{
    if (!g_wifi_ctx.initialized) {
        hal_log_err("Disconnect failed: manager not initialized");
        return ESP_ERR_INVALID_STATE;
    }

    hal_log_info("Disconnect WiFi");
    stop_reconnect_timer();
    reset_reconnect_backoff();
    g_wifi_ctx.config.auto_reconnect = false;

    return esp_wifi_disconnect();
}

wifi_mgr_state_t wifi_manager_get_state(void)
{
    return g_wifi_ctx.state;
}

bool wifi_manager_is_connected(void)
{
    return g_wifi_ctx.state == WIFI_MGR_CONNECTED;
}

bool wifi_manager_is_connecting(void)
{
    return g_wifi_ctx.state == WIFI_MGR_CONNECTING;
}

esp_err_t wifi_manager_stop_wifi(void)
{
    if (!g_wifi_ctx.initialized) {
        hal_log_err("Stop WiFi failed: manager not initialized");
        return ESP_ERR_INVALID_STATE;
    }

    hal_log_info("Stop WiFi");

    stop_reconnect_timer();
    reset_reconnect_backoff();

    esp_err_t ret = esp_wifi_stop();
    if (ret != ESP_OK) {
        hal_log_err("Stop WiFi failed: %s", esp_err_to_name(ret));
        return ret;
    }

    set_state_and_notify(WIFI_MGR_IDLE);

    hal_log_info("WiFi Stop Success");
    return ESP_OK;
}

int8_t wifi_manager_get_rssi(void)
{
    if (g_wifi_ctx.state != WIFI_MGR_CONNECTED) {
        return 0;
    }

    wifi_ap_record_t ap_info;
    if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) {
        return ap_info.rssi;
    }

    return 0;
}

void wifi_manager_get_ip(char *ip_addr, size_t len)
{
    esp_netif_ip_info_t ip_info;
    if (esp_netif_get_ip_info(g_wifi_ctx.sta_netif, &ip_info) == ESP_OK) {
        snprintf(ip_addr, len, IPSTR, IP2STR(&ip_info.ip));
    } else {
        snprintf(ip_addr, len, "0.0.0.0");
    }
}

void wifi_manager_get_netmask(char *netmask, size_t len)
{
    esp_netif_ip_info_t ip_info;
    if (esp_netif_get_ip_info(g_wifi_ctx.sta_netif, &ip_info) == ESP_OK) {
        snprintf(netmask, len, IPSTR, IP2STR(&ip_info.netmask));
    } else {
        snprintf(netmask, len, "0.0.0.0");
    }
}

void wifi_manager_get_mac(char *mac_str, size_t len)
{
    uint8_t mac[6];
    if (esp_wifi_get_mac(ESP_IF_WIFI_STA, mac) == ESP_OK) {
        snprintf(mac_str, len, "%02X:%02X:%02X:%02X:%02X:%02X",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    } else {
        snprintf(mac_str, len, "00:00:00:00:00:00");
    }
}

/* ==================== Scan interface ==================== */

esp_err_t wifi_manager_start_scan(const wifi_mgr_scan_config_t *config)
{
    if (!g_wifi_ctx.initialized || config == NULL) {
        hal_log_err("Start scan failed: manager not initialized or config is NULL");
        return ESP_ERR_INVALID_ARG;
    }

    if (config->interval_ms == 0) {
        hal_log_err("Start scan failed: interval_ms must be > 0");
        return ESP_ERR_INVALID_ARG;
    }

    if (g_wifi_ctx.scan_mode == SCAN_MODE_BLOCKING) {
        hal_log_err("Start scan failed: blocking scan is in progress");
        return ESP_ERR_INVALID_STATE;
    }

    if (g_wifi_ctx.scan_mode == SCAN_MODE_PERIODIC) {
        wifi_manager_stop_scan();
    }

    g_wifi_ctx.scan_max_ap_num = (config->max_ap_num != 0) ? config->max_ap_num : SCAN_DEFAULT_MAX_AP_NUM;

    g_wifi_ctx.scan_results = malloc(sizeof(wifi_mgr_ap_info_t) * g_wifi_ctx.scan_max_ap_num);
    if (g_wifi_ctx.scan_results == NULL) {
        hal_log_err("Start scan failed: no memory for %u AP records",
                    (unsigned)g_wifi_ctx.scan_max_ap_num);
        return ESP_ERR_NO_MEM;
    }

    g_wifi_ctx.scan_mode = SCAN_MODE_PERIODIC;
    g_wifi_ctx.scan_result_count = 0;

    do_one_scan();

    if (g_wifi_ctx.scan_timer != NULL) {
        esp_timer_stop(g_wifi_ctx.scan_timer);
        esp_timer_delete(g_wifi_ctx.scan_timer);
        g_wifi_ctx.scan_timer = NULL;
    }
    const esp_timer_create_args_t scan_timer_args = {
        .callback = scan_interval_timer_callback,
        .arg = NULL,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "wifi_scan",
        .skip_unhandled_events = true,
    };
    esp_err_t err = esp_timer_create(&scan_timer_args, &g_wifi_ctx.scan_timer);
    if (err == ESP_OK) {
        g_wifi_ctx.scan_interval_us = (uint64_t)config->interval_ms * 1000;
        err = esp_timer_start_periodic(g_wifi_ctx.scan_timer, g_wifi_ctx.scan_interval_us);
    }
    if (err != ESP_OK) {
        hal_log_err("Start scan failed: interval timer create/start failed: %s",
                    esp_err_to_name(err));
        wifi_manager_stop_scan();
        return err;
    }

    if (config->total_duration_ms > 0) {
        if (g_wifi_ctx.scan_total_timer != NULL) {
            esp_timer_stop(g_wifi_ctx.scan_total_timer);
            esp_timer_delete(g_wifi_ctx.scan_total_timer);
            g_wifi_ctx.scan_total_timer = NULL;
        }
        const esp_timer_create_args_t scan_total_timer_args = {
            .callback = scan_total_timer_callback,
            .arg = NULL,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "wifi_scan_total",
            .skip_unhandled_events = true,
        };
        err = esp_timer_create(&scan_total_timer_args, &g_wifi_ctx.scan_total_timer);
        if (err == ESP_OK) {
            err = esp_timer_start_once(g_wifi_ctx.scan_total_timer,
                                       (uint64_t)config->total_duration_ms * 1000);
        }
        if (err != ESP_OK) {
            hal_log_err("Start scan failed: total duration timer create/start failed: %s",
                        esp_err_to_name(err));
            wifi_manager_stop_scan();
            return err;
        }
    }

    return ESP_OK;
}

esp_err_t wifi_manager_stop_scan(void)
{
    if (g_wifi_ctx.scan_mode != SCAN_MODE_PERIODIC) {
        return ESP_OK;
    }

    g_wifi_ctx.scan_mode = SCAN_MODE_NONE;

    if (g_wifi_ctx.scan_timer != NULL) {
        esp_timer_stop(g_wifi_ctx.scan_timer);
        esp_timer_delete(g_wifi_ctx.scan_timer);
        g_wifi_ctx.scan_timer = NULL;
    }

    if (g_wifi_ctx.scan_total_timer != NULL) {
        esp_timer_stop(g_wifi_ctx.scan_total_timer);
        esp_timer_delete(g_wifi_ctx.scan_total_timer);
        g_wifi_ctx.scan_total_timer = NULL;
    }

    esp_wifi_scan_stop();

    free_scan_results();

    hal_log_info("WiFi scan stopped");
    return ESP_OK;
}

esp_err_t wifi_manager_get_scan_result(const wifi_mgr_ap_info_t **ap_list, uint16_t *ap_count)
{
    if (ap_list == NULL || ap_count == NULL) {
        hal_log_err("Get scan result failed: ap_list or ap_count is NULL");
        return ESP_ERR_INVALID_ARG;
    }

    if (g_wifi_ctx.scan_results == NULL || g_wifi_ctx.scan_result_count == 0) {
        return ESP_ERR_INVALID_STATE;
    }

    *ap_list = g_wifi_ctx.scan_results;
    *ap_count = g_wifi_ctx.scan_result_count;
    return ESP_OK;
}

int wifi_manager_scan_target(const char *target_ssid)
{
    bool periodic_was_active = (g_wifi_ctx.scan_mode == SCAN_MODE_PERIODIC);

    if (periodic_was_active) {
        /* Pause the periodic timers without deleting them */
        if (g_wifi_ctx.scan_timer != NULL) {
            esp_timer_stop(g_wifi_ctx.scan_timer);
        }
        esp_wifi_scan_stop();
        g_wifi_ctx.scan_mode = SCAN_MODE_BLOCKED;
        hal_log_info("Periodic scan paused for blocking scan");
    } else if (g_wifi_ctx.scan_mode == SCAN_MODE_BLOCKING ||
               g_wifi_ctx.scan_mode == SCAN_MODE_BLOCKED) {
        hal_log_err("Blocking scan already in progress");
        return WIFI_MGR_INVALID_RSSI;
    } else {
        g_wifi_ctx.scan_mode = SCAN_MODE_BLOCKING;
    }

    int result = WIFI_MGR_INVALID_RSSI;

    wifi_scan_config_t scan_config = {
        .channel = 0,
        .show_hidden = false,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
        .ssid = (target_ssid != NULL && strlen(target_ssid) != 0) ? (uint8_t *)target_ssid : NULL,
    };

    esp_err_t err = esp_wifi_scan_start(&scan_config, true);
    if (err != ESP_OK) {
        hal_log_err("Blocking scan start failed: %s", esp_err_to_name(err));
    } else {
        uint16_t ap_num = 1;
        wifi_ap_record_t ap_info = {0};
        err = esp_wifi_scan_get_ap_records(&ap_num, &ap_info);
        if (err != ESP_OK) {
            hal_log_err("Blocking scan get records failed: %s", esp_err_to_name(err));
        } else if (ap_num > 0) {
            hal_log_debug("SSID:%s RSSI:%d CH:%d", ap_info.ssid, ap_info.rssi, ap_info.primary);
            result = ap_info.rssi;
        }
    }

    if (periodic_was_active) {
        g_wifi_ctx.scan_mode = SCAN_MODE_PERIODIC;
        if (g_wifi_ctx.scan_timer != NULL) {
            esp_timer_start_periodic(g_wifi_ctx.scan_timer, g_wifi_ctx.scan_interval_us);
        }
        hal_log_info("Periodic scan resumed after blocking scan");
    } else {
        g_wifi_ctx.scan_mode = SCAN_MODE_NONE;
    }

    return result;
}

/* ==================== Configuration storage ==================== */

esp_err_t wifi_manager_save_config(const char *ssid, const char *psk)
{
    if (ssid == NULL || psk == NULL) {
        hal_log_warn("Save config: ssid or psk is NULL, deleting stored credentials");
        hal_kv_del(KV_SSID);
        hal_kv_del(KV_PSK);
        return ESP_FAIL;
    }

    int ret = hal_kv_set(KV_SSID, ssid, strlen(ssid) + 1);
    if (ret != HAL_OK) {
        hal_log_err("Save SSID failed: kv set returned %d", ret);
        return ESP_FAIL;
    }

    ret = hal_kv_set(KV_PSK, psk, strlen(psk) + 1);
    if (ret != HAL_OK) {
        hal_log_err("Save PSK failed: kv set returned %d", ret);
        return ESP_FAIL;
    }

    return ESP_OK;
}

esp_err_t wifi_manager_load_config(char ssid[WIFI_SSID_MAX_LEN], char psk[WIFI_PASSWORD_MAX_LEN])
{
    int len = WIFI_SSID_MAX_LEN;
    int ret = hal_kv_get(KV_SSID, ssid, &len);
    if (ret != HAL_OK) {
        hal_log_info("No saved ssid");
        return ret;
    }
    if (len < 0 || len >= WIFI_SSID_MAX_LEN) {
        len = WIFI_SSID_MAX_LEN - 1;
    }
    ssid[len] = '\0';

    len = WIFI_PASSWORD_MAX_LEN;
    ret = hal_kv_get(KV_PSK, psk, &len);
    if (ret != HAL_OK) {
        hal_log_info("No saved psk");
        return ret;
    }
    if (len < 0 || len >= WIFI_PASSWORD_MAX_LEN) {
        len = WIFI_PASSWORD_MAX_LEN - 1;
    }
    psk[len] = '\0';

    return ESP_OK;
}

esp_err_t wifi_manager_clear_config(void)
{
    int ret = hal_kv_del(KV_SSID);
    if (ret != HAL_OK) {
        hal_log_err("Clear SSID failed: kv del returned %d", ret);
        return ESP_FAIL;
    }

    ret = hal_kv_del(KV_PSK);
    if (ret != HAL_OK) {
        hal_log_err("Clear PSK failed: kv del returned %d", ret);
        return ESP_FAIL;
    }

    return ESP_OK;
}

/* ==================== Event callback ==================== */

esp_err_t wifi_manager_register_callback(wifi_mgr_event_cb_t callback)
{
    g_wifi_ctx.event_callback = callback;
    return ESP_OK;
}

esp_err_t wifi_manager_unregister_callback(void)
{
    g_wifi_ctx.event_callback = NULL;
    return ESP_OK;
}

/* ==================== Internal functions ==================== */

static void wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    switch (event_id) {
        case WIFI_EVENT_STA_START:
            hal_log_info("WIFI_EVENT_STA_START");
            break;

        case WIFI_EVENT_STA_CONNECTED:
            /* L2 association only; the manager becomes CONNECTED on IP_EVENT_STA_GOT_IP */
            hal_log_info("WIFI_EVENT_STA_CONNECTED, waiting for IP");
            if (g_wifi_ctx.state != WIFI_MGR_CONNECTED) {
                set_state_and_notify(WIFI_MGR_CONNECTING);
            }
            break;

        case WIFI_EVENT_STA_DISCONNECTED: {
            wifi_event_sta_disconnected_t *event = (wifi_event_sta_disconnected_t *)event_data;
            hal_log_info("WiFi disconnected, reason=%d", event->reason);

            stop_reconnect_timer();
            set_state_and_notify(WIFI_MGR_DISCONNECTED);

            if (event->reason == WIFI_REASON_AUTH_FAIL || event->reason == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT) {
                /* Wrong credentials never recover by retrying */
                hal_log_err("Password error, stop reconnecting");
                set_state_and_notify(WIFI_MGR_PASSWORD_ERROR);
            } else if (event->reason == WIFI_REASON_NO_AP_FOUND) {
                hal_log_err("AP not found");
                set_state_and_notify(WIFI_MGR_SSID_NOT_EXIST);
                if (g_wifi_ctx.config.auto_reconnect) {
                    schedule_reconnect();
                } else {
                    set_state_and_notify(WIFI_MGR_FAILED);
                }
            } else {
                if (event->reason == WIFI_REASON_BEACON_TIMEOUT) {
                    hal_log_err("Beacon timeout");
                } else if (event->reason == WIFI_REASON_ASSOC_LEAVE) {
                    hal_log_info("Disconnected by request");
                }
                if (g_wifi_ctx.config.auto_reconnect) {
                    schedule_reconnect();
                } else {
                    set_state_and_notify(WIFI_MGR_FAILED);
                }
            }
            break;
        }

        case WIFI_EVENT_SCAN_DONE: {
            hal_log_info("WIFI_EVENT_SCAN_DONE");
            /* Blocking scans read results themselves; only periodic mode consumes this event */
            if (g_wifi_ctx.scan_mode != SCAN_MODE_PERIODIC || g_wifi_ctx.scan_results == NULL) {
                break;
            }

            uint16_t ap_count = g_wifi_ctx.scan_max_ap_num;
            wifi_ap_record_t *ap_records = malloc(sizeof(wifi_ap_record_t) * ap_count);
            if (ap_records == NULL) {
                hal_log_err("Scan done: no memory for %u AP records, keep previous results",
                            (unsigned)g_wifi_ctx.scan_max_ap_num);
                break;
            }

            esp_err_t err = esp_wifi_scan_get_ap_records(&ap_count, ap_records);
            if (err != ESP_OK) {
                hal_log_err("Scan done: get AP records failed: %s", esp_err_to_name(err));
                free(ap_records);
                break;
            }

            for (uint16_t i = 0; i < ap_count; i++) {
                strncpy(g_wifi_ctx.scan_results[i].ssid,
                        (char *)ap_records[i].ssid,
                        WIFI_SSID_MAX_LEN - 1);
                g_wifi_ctx.scan_results[i].ssid[WIFI_SSID_MAX_LEN - 1] = '\0';
                g_wifi_ctx.scan_results[i].rssi = ap_records[i].rssi;
                g_wifi_ctx.scan_results[i].auth_mode = ap_records[i].authmode;
                g_wifi_ctx.scan_results[i].is_open = (ap_records[i].authmode == WIFI_AUTH_OPEN);
            }
            g_wifi_ctx.scan_result_count = ap_count;
            free(ap_records);
            hal_log_info("Scan done, found %d APs", ap_count);
            if (g_wifi_ctx.event_callback) {
                g_wifi_ctx.event_callback(WIFI_MGR_EVENT_SCAN_DONE, NULL);
            }
            break;
        }

        default:
            break;
    }
}

static void ip_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    if (event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        hal_log_info("IP_EVENT_STA_GOT_IP: " IPSTR, IP2STR(&event->ip_info.ip));

        stop_reconnect_timer();
        reset_reconnect_backoff();
        set_state_and_notify(WIFI_MGR_CONNECTED);

        if (g_wifi_ctx.event_callback) {
            g_wifi_ctx.event_callback(WIFI_MGR_EVENT_GOT_IP, &event->ip_info.ip);
        }
    }
}

static void reconnect_timer_callback(void *arg)
{
    hal_log_info("Reconnect WiFi attempt %u, SSID:%s",
                 (unsigned)(g_wifi_ctx.reconnect_attempts),
                 g_wifi_ctx.config.ssid);

    set_state_and_notify(WIFI_MGR_CONNECTING);
    esp_err_t err = esp_wifi_connect();
    if (err != ESP_OK) {
        hal_log_err("Reconnect attempt failed: %s", esp_err_to_name(err));
        set_state_and_notify(WIFI_MGR_DISCONNECTED);
        schedule_reconnect();
    }
}

static void set_state_and_notify(wifi_mgr_state_t new_state)
{
    if (g_wifi_ctx.state != new_state) {
        g_wifi_ctx.state = new_state;

        if (g_wifi_ctx.event_callback) {
            wifi_mgr_event_t event;
            switch (new_state) {
                case WIFI_MGR_CONNECTING:
                    event = WIFI_MGR_EVENT_CONNECTING;
                    break;
                case WIFI_MGR_CONNECTED:
                    event = WIFI_MGR_EVENT_CONNECTED;
                    break;
                case WIFI_MGR_DISCONNECTED:
                    event = WIFI_MGR_EVENT_DISCONNECTED;
                    break;
                case WIFI_MGR_FAILED:
                    event = WIFI_MGR_EVENT_FAILED;
                    break;
                case WIFI_MGR_PASSWORD_ERROR:
                    event = WIFI_MGR_EVENT_PASSWORD_ERROR;
                    break;
                case WIFI_MGR_SSID_NOT_EXIST:
                    event = WIFI_MGR_EVENT_SSID_NOT_EXIST;
                    break;
                default:
                    return;
            }
            g_wifi_ctx.event_callback(event, NULL);
        }
    }
}

static void stop_reconnect_timer(void)
{
    if (g_wifi_ctx.reconnect_timer) {
        esp_err_t err = esp_timer_stop(g_wifi_ctx.reconnect_timer);
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            hal_log_warn("Stop reconnect timer failed: %s", esp_err_to_name(err));
        }
    }
}

static void reset_reconnect_backoff(void)
{
    g_wifi_ctx.reconnect_attempts = 0;
}

static esp_err_t schedule_reconnect(void)
{
    if (g_wifi_ctx.reconnect_timer == NULL) {
        hal_log_err("Schedule reconnect failed: no timer");
        return ESP_FAIL;
    }

    uint32_t delay = g_wifi_ctx.config.reconnect_interval_ms;
    if (delay == 0) {
        delay = WIFI_MGR_DEFAULT_RECONNECT_INTERVAL_MS;
    }
    if (delay > WIFI_MGR_MAX_RECONNECT_INTERVAL_MS) {
        delay = WIFI_MGR_MAX_RECONNECT_INTERVAL_MS;
    }
    for (uint32_t i = 0; i < g_wifi_ctx.reconnect_attempts; i++) {
        delay *= 2;
        if (delay >= WIFI_MGR_MAX_RECONNECT_INTERVAL_MS) {
            delay = WIFI_MGR_MAX_RECONNECT_INTERVAL_MS;
            break;
        }
    }

    g_wifi_ctx.reconnect_attempts++;

    esp_err_t err = esp_timer_start_once(g_wifi_ctx.reconnect_timer, (uint64_t)delay * 1000);
    if (err != ESP_OK) {
        hal_log_err("Schedule reconnect failed: timer start failed: %s", esp_err_to_name(err));
        return err;
    }
    hal_log_info("Reconnect scheduled in %u ms (attempt %u)",
                 (unsigned)delay,
                 (unsigned)g_wifi_ctx.reconnect_attempts);
    return ESP_OK;
}

static void scan_interval_timer_callback(void *arg)
{
    if (g_wifi_ctx.scan_mode != SCAN_MODE_PERIODIC) {
        return;
    }
    do_one_scan();
}

static void scan_total_timer_callback(void *arg)
{
    hal_log_info("WiFi scan total duration expired, stopping scan");
    wifi_manager_stop_scan();
    if (g_wifi_ctx.event_callback) {
        g_wifi_ctx.event_callback(WIFI_MGR_EVENT_SCAN_DONE, NULL);
    }
}

static void do_one_scan(void)
{
    if (g_wifi_ctx.scan_mode != SCAN_MODE_PERIODIC) {
        return;
    }
    hal_log_info("Triggering WiFi scan");
    wifi_scan_config_t scan_cfg = {
        .channel = 0,
        .show_hidden = false,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
    };
    esp_err_t err = esp_wifi_scan_start(&scan_cfg, false);
    if (err != ESP_OK) {
        hal_log_err("Trigger WiFi scan failed: %s", esp_err_to_name(err));
    }
}

static void free_scan_results(void)
{
    if (g_wifi_ctx.scan_results != NULL) {
        free(g_wifi_ctx.scan_results);
        g_wifi_ctx.scan_results = NULL;
    }
    g_wifi_ctx.scan_result_count = 0;
}
