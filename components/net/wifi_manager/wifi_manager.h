#ifndef WIFI_MANAGER_H
#define WIFI_MANAGER_H

#include "esp_wifi.h"
#include "esp_event.h"
#include "freertos/event_groups.h"

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Initialize the WiFi manager.
 */
esp_err_t wifi_manager_init(void);

void wifi_manager_stop(void);

/**
 * @brief  De-initialize the WiFi manager.
 */
void wifi_manager_deinit(void);

/**
 * @brief  Connect to WiFi (ssid NULL = reconnect).
 */
esp_err_t wifi_manager_connect(const char *ssid, const char *password);

/**
 * @brief  Disconnect from WiFi.
 */
esp_err_t wifi_manager_disconnect(void);

/**
 * @brief  Check whether WiFi is connected.
 */
int wifi_manager_is_connected(void);

/**
 * @brief  Get signal strength (RSSI).
 */
int8_t wifi_manager_get_rssi(void);

char *wifi_manager_get_ip(void);

char *wifi_manager_get_mask(void);

char *wifi_manager_get_mac(void);

char *wifi_manager_get_gw(void);


int wifi_scan_target(const char *target_ssid);

/**
 * @brief 查询 Wi-Fi 是否仍处于连接过程。
 *
 * @note 已关联但尚未取得 IP 仍返回 1；仅 wifi_manager_is_connected() 表示网络可用。
 */
int wifi_manager_is_connecting(void);

/**
 * @brief 查询最近一次主动连接是否进入失败状态。
 *
 * @return 1 表示连接请求已失败，0 表示未初始化或当前不是失败态。
 */
int wifi_manager_is_failed(void);

/**
 * @brief Wi-Fi 连接状态事件
 */
typedef enum {
    WIFI_MGR_EVT_CONNECTING = 0,   /*!< 开始连接 */
    WIFI_MGR_EVT_CONNECTED,        /*!< 已关联，尚未获取 IP */
    WIFI_MGR_EVT_DISCONNECTED,     /*!< 连接已断开 */
    WIFI_MGR_EVT_FAILED,           /*!< 连接失败 */
    WIFI_MGR_EVT_GOT_IP,           /*!< 已获取 IP，网络可用 */
} wifi_manager_event_t;

/**
 * @brief  Wi-Fi event callback
 *
 * @param[in]  evt  The event that occurred
 * @param[in]  ctx  Context registered with wifi_manager_set_event_cb()
 */
typedef void (*wifi_manager_event_cb_t)(wifi_manager_event_t evt, void *ctx);

/**
 * @brief  Register a callback for Wi-Fi lifecycle events
 *
 * @note   Runs on the esp_event task; keep the handler short.
 *
 * @param[in]  cb   Callback, or NULL to clear
 * @param[in]  ctx  Opaque context passed back to cb
 */
void wifi_manager_set_event_cb(wifi_manager_event_cb_t cb, void *ctx);

#ifdef __cplusplus
}
#endif

#endif /* WIFI_MANAGER_H */