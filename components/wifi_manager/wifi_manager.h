#ifndef WIFI_MANAGER_H
#define WIFI_MANAGER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_wifi_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WIFI_SSID_MAX_LEN       32
#define WIFI_PASSWORD_MAX_LEN   64

/**
 * @brief  WiFi manager connection state
 */
typedef enum {
    WIFI_MGR_IDLE = 0,          /*!< No connection attempt has been made */
    WIFI_MGR_CONNECTING,        /*!< Association or DHCP in progress */
    WIFI_MGR_CONNECTED,         /*!< Associated and IP address obtained */
    WIFI_MGR_DISCONNECTED,      /*!< Link lost, waiting for reconnect decision */
    WIFI_MGR_FAILED,            /*!< Reconnect not enabled, connection attempt gave up */
    WIFI_MGR_PASSWORD_ERROR,    /*!< AP rejected the credentials */
    WIFI_MGR_SSID_NOT_EXIST,    /*!< Target AP was not found */
} wifi_mgr_state_t;

/**
 * @brief  WiFi manager event delivered to the registered callback
 */
typedef enum {
    WIFI_MGR_EVENT_CONNECTING = 0,   /*!< Connection attempt started */
    WIFI_MGR_EVENT_CONNECTED,        /*!< IP address obtained (fully connected) */
    WIFI_MGR_EVENT_DISCONNECTED,     /*!< Link lost */
    WIFI_MGR_EVENT_FAILED,           /*!< Reconnect not enabled, connection attempt gave up */
    WIFI_MGR_EVENT_GOT_IP,           /*!< IP address obtained, data points to ipv4 address */
    WIFI_MGR_EVENT_SCAN_DONE,        /*!< One scan round finished or periodic scan stopped */
    WIFI_MGR_EVENT_PASSWORD_ERROR,   /*!< AP rejected the credentials */
    WIFI_MGR_EVENT_SSID_NOT_EXIST,   /*!< Target AP was not found */
} wifi_mgr_event_t;

/**
 * @brief  WiFi connection configuration
 */
typedef struct {
    char ssid[WIFI_SSID_MAX_LEN];            /*!< Target network SSID, NUL-terminated */
    char password[WIFI_PASSWORD_MAX_LEN];    /*!< Target network password, empty for open networks */
    bool auto_reconnect;                     /*!< Reconnect automatically after disconnect */
    uint32_t reconnect_interval_ms;          /*!< Initial reconnect delay, doubled per attempt up to the cap */
} wifi_mgr_config_t;

/**
 * @brief  AP information captured by a scan
 */
typedef struct {
    char ssid[WIFI_SSID_MAX_LEN];    /*!< AP SSID, NUL-terminated */
    int8_t rssi;                     /*!< Signal strength in dBm */
    wifi_auth_mode_t auth_mode;      /*!< AP authentication mode */
    bool is_open;                    /*!< True if the AP uses no authentication */
} wifi_mgr_ap_info_t;

/**
 * @brief  Periodic scan configuration
 */
typedef struct {
    uint32_t total_duration_ms;   /*!< Total scan duration, 0 for unlimited */
    uint32_t interval_ms;         /*!< Interval between scan rounds, must be > 0 */
    uint16_t max_ap_num;          /*!< Maximum number of cached APs, 0 for default */
} wifi_mgr_scan_config_t;

/**
 * @brief  WiFi event callback type, invoked on the ESP event loop or timer service task
 */
typedef void (*wifi_mgr_event_cb_t)(wifi_mgr_event_t event, void *data);

/* ==================== Core interface ==================== */

/**
 * @brief  Initialize the WiFi manager and start WiFi in STA mode
 *
 * @note  Must be called before any other API. Safe to call again when already initialized.
 * @note  Credentials are kept in RAM only (WIFI_STORAGE_RAM); persist them with
 *        wifi_manager_save_config() if they must survive a reboot.
 *
 * @return
 *       - ESP_OK                 On success or already initialized
 *       - ESP_ERR_NO_MEM         If a reconnect timer cannot be created
 *       - other                  Propagated from esp_wifi_set_storage();
 *                                netif/event/wifi setup failures abort via ESP_ERROR_CHECK
 */
esp_err_t wifi_manager_init(void);

/**
 * @brief  Deinitialize the WiFi manager and release all resources
 *
 * @note  After this call the manager must be re-initialized with wifi_manager_init().
 */
void wifi_manager_deinit(void);

/**
 * @brief  Connect to a WiFi network using a full configuration
 *
 * @note  Replaces any in-progress or established connection. With auto_reconnect the
 *        manager retries indefinitely using exponential backoff, capped at 30 s.
 * @note  Returns after the connection request is accepted; the result is reported
 *        asynchronously via the state/event callback.
 *
 * @param[in]  config  Connection configuration; copied internally, caller retains ownership
 *
 * @return
 *       - ESP_OK                    On success (request accepted)
 *       - ESP_ERR_INVALID_ARG       If not initialized, config is NULL, or SSID is empty/not NUL-terminated
 *       - other                     Propagated from esp_wifi_set_config()/esp_wifi_connect()
 */
esp_err_t wifi_manager_connect_with_config(const wifi_mgr_config_t *config);

/**
 * @brief  Connect to a WiFi network with SSID and password
 *
 * @note  Equivalent to wifi_manager_connect_with_config() with auto_reconnect enabled
 *        and the default initial reconnect interval.
 *
 * @param[in]  ssid      Target network SSID
 * @param[in]  password  Target network password, NULL or empty string for open networks
 *
 * @return
 *       - ESP_OK                    On success (request accepted)
 *       - ESP_ERR_INVALID_ARG       If ssid is NULL, empty, or too long
 *       - other                     Propagated from wifi_manager_connect_with_config()
 */
esp_err_t wifi_manager_connect(const char *ssid, const char *password);

/**
 * @brief  Disconnect from the current WiFi network and stop reconnecting
 *
 * @return
 *       - ESP_OK                   On success
 *       - ESP_ERR_INVALID_STATE    If the manager is not initialized
 *       - other                    Propagated from esp_wifi_disconnect()
 */
esp_err_t wifi_manager_disconnect(void);

/**
 * @brief  Stop WiFi and return the manager to the idle state
 *
 * @return
 *       - ESP_OK                   On success
 *       - ESP_ERR_INVALID_STATE    If the manager is not initialized
 *       - other                    Propagated from esp_wifi_stop()
 */
esp_err_t wifi_manager_stop_wifi(void);

/**
 * @brief  Get the current WiFi manager state
 *
 * @return Current state; WIFI_MGR_IDLE when not initialized
 */
wifi_mgr_state_t wifi_manager_get_state(void);

/**
 * @brief  Check whether WiFi is fully connected
 *
 * @note  True only after an IP address has been obtained, not on mere association.
 *
 * @return true if connected with an IP address, false otherwise
 */
bool wifi_manager_is_connected(void);

/**
 * @brief  Check whether a connection attempt is in progress
 *
 * @return true if connecting, false otherwise
 */
bool wifi_manager_is_connecting(void);

/**
 * @brief  Get the signal strength of the current connection
 *
 * @return RSSI in dBm, 0 when not connected
 */
int8_t wifi_manager_get_rssi(void);

/**
 * @brief  Get the current IP address as a string
 *
 * @note  Buffer must be at least 16 bytes for a full IPv4 string.
 *
 * @param[out]  ip_addr  Output buffer, written by this call
 * @param[in]   len      Buffer size in bytes
 */
void wifi_manager_get_ip(char *ip_addr, size_t len);

/**
 * @brief  Get the current subnet mask as a string
 *
 * @note  Buffer must be at least 16 bytes for a full IPv4 string.
 *
 * @param[out]  netmask  Output buffer, written by this call
 * @param[in]   len      Buffer size in bytes
 */
void wifi_manager_get_netmask(char *netmask, size_t len);

/**
 * @brief  Get the station MAC address as a string "XX:XX:XX:XX:XX:XX"
 *
 * @note  Buffer must be at least 18 bytes.
 *
 * @param[out]  mac_str  Output buffer, written by this call
 * @param[in]   len      Buffer size in bytes
 */
void wifi_manager_get_mac(char *mac_str, size_t len);

/* ==================== Scan interface ==================== */

/**
 * @brief  Start a periodic WiFi scan
 *
 * @note  Results replace the previous round and are delivered via
 *        WIFI_MGR_EVENT_SCAN_DONE. The cached list is freed by
 *        wifi_manager_stop_scan(); consume it before calling that.
 *
 * @param[in]  config  Scan configuration, interval_ms must be > 0
 *
 * @return
 *       - ESP_OK                   On success
 *       - ESP_ERR_INVALID_ARG      If not initialized, config is NULL, or interval_ms is 0
 *       - ESP_ERR_INVALID_STATE    If a blocking scan is in progress
 *       - ESP_ERR_NO_MEM           If the scan buffer or timers cannot be allocated
 */
esp_err_t wifi_manager_start_scan(const wifi_mgr_scan_config_t *config);

/**
 * @brief  Perform a blocking scan and return the RSSI of the target AP (factory test)
 *
 * @note  Blocks for the duration of a full-channel scan. Pauses a running periodic
 *        scan and resumes it afterwards.
 *
 * @param[in]  target_ssid  Target SSID, empty string scans all APs
 *
 * @return RSSI of the first matching AP in dBm, -127 if not found or scan failed
 */
int wifi_manager_scan_target(const char *target_ssid);

/**
 * @brief  Stop the periodic scan and free the cached results
 *
 * @return
 *       - ESP_OK  On success or no scan was running
 */
esp_err_t wifi_manager_stop_scan(void);

/**
 * @brief  Get the cached scan results
 *
 * @note  The returned pointer is owned by the manager and valid only until the next
 *        scan round completes or wifi_manager_stop_scan() is called.
 *
 * @param[out]  ap_list   Pointer to the internal cached AP array
 * @param[out]  ap_count  Number of valid entries in ap_list
 *
 * @return
 *       - ESP_OK                  On success
 *       - ESP_ERR_INVALID_ARG     If ap_list or ap_count is NULL
 *       - ESP_ERR_INVALID_STATE   If no scan results are cached
 */
esp_err_t wifi_manager_get_scan_result(const wifi_mgr_ap_info_t **ap_list, uint16_t *ap_count);

/* ==================== Configuration storage ==================== */

/**
 * @brief  Save WiFi credentials to persistent storage
 *
 * @param[in]  ssid  SSID string, NULL deletes both stored keys
 * @param[in]  psk   Password string, NULL deletes both stored keys
 *
 * @return
 *       - ESP_OK   On success
 *       - ESP_FAIL If a storage write fails
 */
esp_err_t wifi_manager_save_config(const char *ssid, const char *psk);

/**
 * @brief  Load WiFi credentials from persistent storage
 *
 * @param[out]  ssid  Output buffer, must be at least WIFI_SSID_MAX_LEN bytes
 * @param[out]  psk   Output buffer, must be at least WIFI_PASSWORD_MAX_LEN bytes
 *
 * @return
 *       - ESP_OK                  On success
 *       - ESP_ERR_NVS_NOT_FOUND   If no credentials are stored
 *       - other                   Propagated from the KV storage layer
 */
esp_err_t wifi_manager_load_config(char ssid[WIFI_SSID_MAX_LEN], char psk[WIFI_PASSWORD_MAX_LEN]);

/**
 * @brief  Clear stored WiFi credentials
 *
 * @return
 *       - ESP_OK   On success
 *       - ESP_FAIL If a storage delete fails
 */
esp_err_t wifi_manager_clear_config(void);

/* ==================== Event callback ==================== */

/**
 * @brief  Register the WiFi event callback
 *
 * @note  The callback runs on the ESP event loop task or the timer service task;
 *        it must not block. Only one callback is registered at a time.
 *
 * @param[in]  callback  Callback function pointer
 *
 * @return
 *       - ESP_OK   On success
 */
esp_err_t wifi_manager_register_callback(wifi_mgr_event_cb_t callback);

/**
 * @brief  Unregister the WiFi event callback
 *
 * @return
 *       - ESP_OK   On success
 */
esp_err_t wifi_manager_unregister_callback(void);

#ifdef __cplusplus
}
#endif

#endif /* WIFI_MANAGER_H */
