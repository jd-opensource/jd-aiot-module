#ifndef WIFI_MANAGER_H
#define WIFI_MANAGER_H

#include "esp_wifi.h"
#include "esp_event.h"
#include "freertos/event_groups.h"

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WIFI_SSID_MAX_LEN       33   /* 最长 32 字节 SSID，另留 1 字节放结尾 0 */
#define WIFI_SCAN_MAX_AP_NUM    10   /* 配网期间缓存的热点数量上限 */

/**
 * @brief  配网期间扫描到的附近热点
 */
typedef struct {
    char   ssid[WIFI_SSID_MAX_LEN];  /* 热点名称，以 0 结尾 */
    int8_t rssi;                     /* 信号强度，单位 dBm */
} wifi_mgr_ap_info_t;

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
 * @brief  启动配网用的附近热点周期扫描
 *
 * @note   扫描结果在 WiFi 事件任务中回收，随后可用 wifi_manager_get_scan_result() 取快照。
 *
 * @return
 *    - ESP_OK: 已启动，或此前已处于扫描状态
 *    - ESP_ERR_INVALID_STATE: WiFi 管理器尚未初始化
 *    - ESP_FAIL: 扫描定时器创建失败
 */
esp_err_t wifi_manager_scan_start(void);

/**
 * @brief  停止配网用的附近热点周期扫描
 *
 * @note   同时中止进行中的扫描，避免结果在停止后仍写入快照。
 */
void wifi_manager_scan_stop(void);

/**
 * @brief  读取最近一次周期扫描得到的热点快照
 *
 * @param[out]  ap_list   热点数组首地址，内存由 wifi_manager 持有，调用方不得释放
 * @param[out]  ap_count  热点数量
 *
 * @return
 *    - ESP_OK: 取到至少一个热点
 *    - ESP_ERR_INVALID_ARG: 出参为空
 *    - ESP_ERR_INVALID_STATE: 管理器未初始化或尚无扫描结果
 */
esp_err_t wifi_manager_get_scan_result(const wifi_mgr_ap_info_t **ap_list, uint16_t *ap_count);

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