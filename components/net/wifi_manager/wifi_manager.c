#include <string.h>
#include <stdint.h>
#include <ctype.h>
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/timers.h"
#include <esp_log.h>

#include "joyinside_log.h"
#include "joyinside_timer.h"

#include "wifi_manager.h"

static const char *TAG = "wifi_manager";

static wifi_manager_event_cb_t s_evt_cb;
static void                   *s_evt_ctx;

void wifi_manager_set_event_cb(wifi_manager_event_cb_t cb, void *ctx)
{
    s_evt_cb = cb;
    s_evt_ctx = ctx;
}

static void wifi_mgr_emit(wifi_manager_event_t evt)
{
    if (s_evt_cb) {
        s_evt_cb(evt, s_evt_ctx);
    }
}

typedef enum {
    JOYINSIDE_WIFI_STATE_IDLE = 0,
    JOYINSIDE_WIFI_STATE_CONNECTING,
    JOYINSIDE_WIFI_STATE_DISCONNECTED,
    JOYINSIDE_WIFI_STATE_FAILED,
    JOYINSIDE_WIFI_STATE_CONNECTED,
    JOYINSIDE_WIFI_STATE_GOT_IP             // WiFi connected with IP
} wifi_state_t;

struct wifi_manager  {
    char ssid[32 + 1];   /* 最长 32 字节的 SSID，另留 1 字节放结尾 0 */
    char psk[64 + 1];    /* 最长 64 字节的口令，另留 1 字节放结尾 0 */
    joyinside_timer_t *timer;
    wifi_state_t status;

    int reconnect_flag;

    int retry_count;

    char ip[32];
    char mask[32];
    char gw[32];
    char mac[18];

    joyinside_timer_t  *scan_timer;                    /* 配网周期扫描定时器，停止后保留供下一轮复用 */
    wifi_mgr_ap_info_t  ap_list[WIFI_SCAN_MAX_AP_NUM]; /* 最近一次扫描得到的热点快照 */
    uint16_t            ap_count;                      /* 快照中有效热点数量 */
    bool                scanning;                      /* 配网周期扫描是否已启动 */
};

typedef struct wifi_manager wifi_manager_t;

wifi_manager_t *_global_wifi_manager = NULL;

/* Internal function declarations */
static void wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data);
static void wifi_scan_trigger(void);
static void wifi_scan_timer_cb(joyinside_timer_t *timer, void *params);
static void wifi_scan_collect_result(void);

#define SUCCESS_RETRY_CHECK_TIME 60

/* 掉线重连节奏：第一次只等 1 秒（认证/关联的瞬时失败往往几秒内就能连上），
 * 之后按 5 秒步进递增，最长 60 秒，避免 AP 长时间不在时一直空转。 */
#define WIFI_RETRY_FIRST_SEC     1
#define WIFI_RETRY_STEP_SEC      5
#define WIFI_RETRY_MAX_SEC       60

/* 配网周期扫描的触发间隔，单位毫秒 */
#define WIFI_SCAN_INTERVAL_MS    30000

static void wifi_manager_timer_reset()
{
    if (_global_wifi_manager->status >= JOYINSIDE_WIFI_STATE_CONNECTED ) {
        joyinside_timer_reset(_global_wifi_manager->timer, SUCCESS_RETRY_CHECK_TIME * 1000);
        return;
    } else if (_global_wifi_manager->status == JOYINSIDE_WIFI_STATE_CONNECTING ) {
        // TDB: abort the connection attempt if it runs too long
        return;
    }
    if (!_global_wifi_manager->reconnect_flag) {
        // No reconnect requested; keep the timer stopped
        joyinside_timer_stop(_global_wifi_manager->timer);
        return;
    }
    // Disconnected: schedule a reconnect retry
    int retry_time = WIFI_RETRY_FIRST_SEC;
    /* 第二次掉线起按失败次数线性递增，最多 60 秒 */
    if (_global_wifi_manager->retry_count > 0)
    {
        retry_time = _global_wifi_manager->retry_count * WIFI_RETRY_STEP_SEC;
    }
    retry_time = (retry_time > WIFI_RETRY_MAX_SEC) ? WIFI_RETRY_MAX_SEC : retry_time;
    _global_wifi_manager->retry_count ++;
    joyinside_timer_reset(_global_wifi_manager->timer, retry_time * 1000);
    return;
}

/* ==================== Core API ==================== */
static void wifi_manager_timer_cb(joyinside_timer_t *, void *)
{
    if (_global_wifi_manager->status >= JOYINSIDE_WIFI_STATE_CONNECTED ) {
        // Verify the IP is still assigned
        esp_netif_ip_info_t ip_info;
        esp_netif_get_ip_info(esp_netif_get_handle_from_ifkey("WIFI_STA_DEF"), &ip_info);
        if (ip_info.ip.addr == 0) {
            joyinside_log_err(TAG, "WIFI timer Can't find the ip, disconnect and retry connect wifi.");
            esp_wifi_disconnect();
        }        
    } else if (_global_wifi_manager->status == JOYINSIDE_WIFI_STATE_CONNECTING ) {
        // Connecting: wait
    } else {
        wifi_manager_connect(NULL, NULL);
    }
    wifi_manager_timer_reset();
    return;
}

void ntp_init();
esp_err_t wifi_manager_init(void)
{  
    if (_global_wifi_manager) {
        /* Already initialized: reuse the running manager. */
        joyinside_log_warn(TAG, "wifi manager already initialized, reuse");
        return ESP_OK;
    }

    joyinside_log_info(TAG, "Init WiFi Manager");

    _global_wifi_manager = (wifi_manager_t *)malloc(sizeof(wifi_manager_t));
    if (!_global_wifi_manager) {
        joyinside_log_err(TAG, "OOM at alloc wifi manager.");
        return ESP_ERR_NO_MEM;
    }
    memset(_global_wifi_manager, 0x00, sizeof(wifi_manager_t));

    _global_wifi_manager->timer = joyinside_timer_create("wifi_timer", 0, wifi_manager_timer_cb, NULL);
    if (!_global_wifi_manager->timer) {
        joyinside_log_err(TAG, "Create wifi manager timer failed.");
        free(_global_wifi_manager);
        _global_wifi_manager = NULL;
        return ESP_FAIL;
    }
    _global_wifi_manager->reconnect_flag = 1; // auto-reconnect by default

    // Init TCP/IP stack
    esp_netif_init();
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    
    // Create default WiFi STA netif
    esp_netif_create_default_wifi_sta();
    
    // Init WiFi driver
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    
    // Register event handlers
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL));
 
    // Set STA mode
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
 
    ESP_ERROR_CHECK(esp_wifi_start());

    // Disable WiFi power save: modem-sleep halves HTTPS download throughput.
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));

    uint8_t mac[6];
    esp_err_t err = esp_wifi_get_mac(WIFI_IF_STA, mac); // STA MAC (use WIFI_IF_AP for AP MAC)
    if (err == ESP_OK) {
        snprintf(_global_wifi_manager->mac,
                sizeof(_global_wifi_manager->mac),
                "%02x:%02x:%02x:%02x:%02x:%02x", 
                mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    }
    return ESP_OK;
}

void wifi_manager_stop(void)
{
    joyinside_log_info(TAG, "wifi_manager_stop");
    esp_event_handler_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler);
    esp_event_handler_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler);
    esp_wifi_stop();
}

void wifi_manager_deinit(void)
{
    joyinside_log_info(TAG, "Deinit WiFi Manager");
    wifi_manager_stop();
    esp_wifi_deinit();
}

esp_err_t wifi_manager_connect(const char *ssid, const char *psk)
{
    esp_err_t ret = ESP_ERR_INVALID_ARG;
    
    if (!_global_wifi_manager) {
        return ESP_ERR_INVALID_STATE;
    }
    if (_global_wifi_manager->status == JOYINSIDE_WIFI_STATE_CONNECTING) {
        return ESP_OK;
    }

    if (_global_wifi_manager->status == JOYINSIDE_WIFI_STATE_GOT_IP ||
        _global_wifi_manager->status == JOYINSIDE_WIFI_STATE_CONNECTED) {
        esp_wifi_disconnect();
    }
    joyinside_timer_stop(_global_wifi_manager->timer);
    _global_wifi_manager->reconnect_flag = 1;

    joyinside_log_debug(TAG, "start connect wifi: %s, psk: %s", ssid?ssid:"NULL", psk?psk:"NULL");
    if ( ssid ) {
        memset(_global_wifi_manager->ssid, 0x00, sizeof(_global_wifi_manager->ssid));
        memset(_global_wifi_manager->psk, 0x00, sizeof(_global_wifi_manager->psk));
        strncpy(_global_wifi_manager->ssid, ssid, sizeof(_global_wifi_manager->ssid) - 1);
        if (psk) {
            strncpy(_global_wifi_manager->psk, psk, sizeof(_global_wifi_manager->psk) - 1);
        }
    }

    if (strlen(_global_wifi_manager->ssid) <= 0) {
        return ESP_ERR_INVALID_ARG;
    }

    joyinside_log_info(TAG, "Start to connect wifi: %s", _global_wifi_manager->ssid);

    wifi_config_t wifi_config = {0};
    /* ssid/password 是 32/64 字节定长字段，最长凭据正好占满、没有位置放结尾 0；
       esp_wifi 按定长读取（SSID 最多取 32 字节，口令拷 64 字节后自己补 0），
       这里不能再按 sizeof-1 截断。较短凭据由 wifi_config 的零初始化补 0。 */
    strncpy((char*)wifi_config.sta.ssid, _global_wifi_manager->ssid, sizeof(wifi_config.sta.ssid));
    strncpy((char*)wifi_config.sta.password, _global_wifi_manager->psk, sizeof(wifi_config.sta.password));
    wifi_config.sta.threshold.authmode = WIFI_AUTH_WPA_WPA2_PSK;
    wifi_config.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    memset(wifi_config.sta.sae_h2e_identifier, 0x00, sizeof(wifi_config.sta.sae_h2e_identifier));
    ret = esp_wifi_set_config(WIFI_IF_STA, &wifi_config);
    if (ret == ESP_OK) {
        ret = esp_wifi_connect();
        if (ret != ESP_OK) {
            _global_wifi_manager->status = JOYINSIDE_WIFI_STATE_FAILED;
            wifi_mgr_emit(WIFI_MGR_EVT_FAILED);
            wifi_manager_timer_reset();
        } else {
            _global_wifi_manager->status = JOYINSIDE_WIFI_STATE_CONNECTING;
            wifi_mgr_emit(WIFI_MGR_EVT_CONNECTING);
        }
    } 

    return ret;
}

esp_err_t wifi_manager_disconnect()
{
    joyinside_log_info(TAG, "wifi disconnect");
    if (_global_wifi_manager) {
        joyinside_timer_stop(_global_wifi_manager->timer);
        _global_wifi_manager->reconnect_flag = 0;
    }
    return esp_wifi_disconnect();
}

int8_t wifi_manager_get_rssi(void)
{
    wifi_ap_record_t ap_info;
    if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) {
        return ap_info.rssi;
    }
    return 0;
}

char *wifi_manager_get_ip(void)
{
    return _global_wifi_manager?_global_wifi_manager->ip:NULL;
}

char *wifi_manager_get_mask(void)
{
    return _global_wifi_manager?_global_wifi_manager->mask:NULL;
}

char *wifi_manager_get_mac(void)
{
    return _global_wifi_manager?_global_wifi_manager->mac:NULL;
}

char *wifi_manager_get_gw(void)
{
    return _global_wifi_manager?_global_wifi_manager->gw:NULL;
}


/* ==================== Internal implementation ==================== */

static void wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    if ( event_base == WIFI_EVENT ) {
        switch (event_id) {
            case WIFI_EVENT_STA_START:
                break;
                
            case WIFI_EVENT_STA_CONNECTED:
                _global_wifi_manager->retry_count = 0;
                joyinside_log_info(TAG, "Wifi connected.");
                _global_wifi_manager->status = JOYINSIDE_WIFI_STATE_CONNECTED;
                wifi_mgr_emit(WIFI_MGR_EVT_CONNECTED);
                wifi_manager_timer_reset();
                break;
                
            case WIFI_EVENT_STA_DISCONNECTED:
            {
                joyinside_log_info(TAG, "WIFI disconnect.");
                _global_wifi_manager->status = JOYINSIDE_WIFI_STATE_DISCONNECTED;
                wifi_mgr_emit(WIFI_MGR_EVT_DISCONNECTED);
                wifi_event_sta_disconnected_t* dis_event = (wifi_event_sta_disconnected_t*) event_data;
                joyinside_log_err(TAG, "Wifi connect failed, reason: %d", dis_event->reason);
                wifi_manager_timer_reset();
                break;
            }

            case WIFI_EVENT_SCAN_DONE:
                /* 只有配网周期扫描在这里回收结果；产测的阻塞扫描由调用方自行读取 */
                if (_global_wifi_manager->scanning)
                {
                    wifi_scan_collect_result();
                }
                break;
                
            default:
                break;
        }
    } else if (event_base == IP_EVENT ) {
        switch(event_id) {
            case IP_EVENT_STA_GOT_IP:
            {
                ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;             
                memset(_global_wifi_manager->ip, 0x00, sizeof(_global_wifi_manager->ip));
                memset(_global_wifi_manager->mask, 0x00,  sizeof(_global_wifi_manager->mask));
                memset(_global_wifi_manager->gw, 0x00, sizeof(_global_wifi_manager->gw));

                snprintf(_global_wifi_manager->ip, sizeof(_global_wifi_manager->ip), IPSTR, IP2STR(&event->ip_info.ip));
                snprintf(_global_wifi_manager->mask, sizeof(_global_wifi_manager->mask), IPSTR, IP2STR(&event->ip_info.netmask));
                snprintf(_global_wifi_manager->gw, sizeof(_global_wifi_manager->gw), IPSTR, IP2STR(&event->ip_info.gw));

                joyinside_log_info(TAG, "DHCP success(ip %s, mask: %s, gw: %s)",
                    _global_wifi_manager->ip, _global_wifi_manager->mask, _global_wifi_manager->gw);
                joyinside_log_info(TAG, "ws://%s:80/ws", _global_wifi_manager->ip);

                _global_wifi_manager->status = JOYINSIDE_WIFI_STATE_GOT_IP;
                wifi_mgr_emit(WIFI_MGR_EVT_GOT_IP);
                wifi_manager_timer_reset();
            }break;
        }
    }

    return;
}

int wifi_manager_is_connected()
{
    if (_global_wifi_manager && 
        _global_wifi_manager->status >= JOYINSIDE_WIFI_STATE_GOT_IP) {
        return 1;
    }
    return 0;
}

int wifi_scan_target(const char *target_ssid)
{
    /* 阻塞扫描与配网周期扫描互斥：先停周期扫描，避免两边互相取走同一批扫描结果 */
    wifi_manager_scan_stop();

    joyinside_log_info(TAG, "Start WiFi scan, ssid: %s", target_ssid);
    wifi_scan_config_t scan_config = {
        .channel = 0,
        .show_hidden = true,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
    };
    if (strlen(target_ssid) != 0) {
        scan_config.ssid = (uint8_t *)target_ssid;
    } else {
        scan_config.ssid = NULL;
    }

    esp_wifi_scan_start(&scan_config, true);

    uint16_t ap_num = 1;
    wifi_ap_record_t ap_info;
    esp_wifi_scan_get_ap_records(&ap_num, &ap_info);

    joyinside_log_debug(TAG, "SSID:%s RSSI:%d CH:%d",
        ap_info.ssid,
        ap_info.rssi,
        ap_info.primary);
    

    if (ap_num == 0) {
        return -127;
    }

    return ap_info.rssi;
}

/**
 * @brief 查询 Wi-Fi 是否仍在连接。
 *
 * @return 1 表示正在连接或等待 IP，0 表示其他状态。
 */
int wifi_manager_is_connecting(void)
{
    if (_global_wifi_manager &&
        (_global_wifi_manager->status == JOYINSIDE_WIFI_STATE_CONNECTING ||
         _global_wifi_manager->status == JOYINSIDE_WIFI_STATE_CONNECTED)) {
        return 1;
    }
    return 0;
}

/**
 * @brief 查询最近一次主动连接是否失败。
 *
 * @return 1 表示连接失败，0 表示未初始化或当前不是失败态。
 */
int wifi_manager_is_failed(void)
{
    return _global_wifi_manager &&
           _global_wifi_manager->status == JOYINSIDE_WIFI_STATE_FAILED;
}

/* ==================== Provisioning scan ==================== */

/* 发起一次异步扫描，结果由 WIFI_EVENT_SCAN_DONE 事件回收。 */
static void wifi_scan_trigger(void)
{
    /* 周期扫描未启动时不发起新的扫描 */
    if (!_global_wifi_manager || !_global_wifi_manager->scanning)
    {
        return;
    }

    wifi_scan_config_t scan_cfg = {
        .channel = 0,              /* 0 表示扫描全部信道 */
        .show_hidden = true,       /* 隐藏 SSID 的热点也上报 */
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
    };
    esp_err_t err = esp_wifi_scan_start(&scan_cfg, false);
    /* 本次未能发起时只记日志，等下一次周期触发 */
    if (err != ESP_OK)
    {
        joyinside_log_warn(TAG, "Scan trigger failed: %s", esp_err_to_name(err));
    }
}

/* 周期扫描定时器回调：发起一次扫描并重新装载定时器。 */
static void wifi_scan_timer_cb(joyinside_timer_t *timer, void *params)
{
    (void)params;
    /* 扫描已停止时不再重新装载定时器 */
    if (!_global_wifi_manager || !_global_wifi_manager->scanning)
    {
        return;
    }

    wifi_scan_trigger();
    joyinside_timer_reset(timer, WIFI_SCAN_INTERVAL_MS);
}

/* 把最近一次扫描结果按信号强度顺序写入快照，最多 WIFI_SCAN_MAX_AP_NUM 条。 */
static void wifi_scan_collect_result(void)
{
    uint16_t count = WIFI_SCAN_MAX_AP_NUM;   /* 入参为数组可容纳数量，出参为实际取到的数量 */
    wifi_ap_record_t *records = malloc(sizeof(wifi_ap_record_t) * count);

    /* 分配失败时放弃本次结果，等下一次周期扫描 */
    if (records == NULL)
    {
        joyinside_log_warn(TAG, "OOM at collect scan result");
        esp_wifi_clear_ap_list();
        return;
    }

    esp_wifi_scan_get_ap_records(&count, records);

    uint16_t i;
    /* 逐条复制热点名称与信号强度，count 不会超过 WIFI_SCAN_MAX_AP_NUM */
    for (i = 0; i < count; i++)
    {
        memset(_global_wifi_manager->ap_list[i].ssid, 0x00, WIFI_SSID_MAX_LEN);
        strncpy(_global_wifi_manager->ap_list[i].ssid, (char *)records[i].ssid, WIFI_SSID_MAX_LEN - 1);
        _global_wifi_manager->ap_list[i].rssi = records[i].rssi;
    }
    free(records);

    /* 先写完数组再更新数量，读取方以数量为准 */
    _global_wifi_manager->ap_count = count;
    joyinside_log_info(TAG, "Scan done, %u APs cached", (unsigned)count);
}

esp_err_t wifi_manager_scan_start(void)
{
    /* 管理器尚未初始化时无法扫描 */
    if (!_global_wifi_manager)
    {
        return ESP_ERR_INVALID_STATE;
    }

    /* 已在周期扫描时沿用当前扫描，不重复启动 */
    if (_global_wifi_manager->scanning)
    {
        return ESP_OK;
    }

    _global_wifi_manager->ap_count = 0;
    _global_wifi_manager->scanning = true;

    /* 定时器只创建一次，后续配网轮次复用 */
    if (_global_wifi_manager->scan_timer == NULL)
    {
        /* 延迟传 0 表示创建后不启动，由下面的 reset 装载 */
        _global_wifi_manager->scan_timer = joyinside_timer_create("wiscan", 0, wifi_scan_timer_cb, NULL);
        /* 定时器创建失败时回退为不扫描，配网流程继续 */
        if (_global_wifi_manager->scan_timer == NULL)
        {
            _global_wifi_manager->scanning = false;
            joyinside_log_err(TAG, "Create scan timer failed");
            return ESP_FAIL;
        }
    }

    /* 先立即扫一次，APP 首次查询即可取到结果，后续由定时器周期触发 */
    wifi_scan_trigger();
    joyinside_timer_reset(_global_wifi_manager->scan_timer, WIFI_SCAN_INTERVAL_MS);
    joyinside_log_info(TAG, "Provisioning scan started, interval %d ms", WIFI_SCAN_INTERVAL_MS);
    return ESP_OK;
}

void wifi_manager_scan_stop(void)
{
    /* 未在周期扫描时无需处理 */
    if (!_global_wifi_manager || !_global_wifi_manager->scanning)
    {
        return;
    }

    _global_wifi_manager->scanning = false;
    if (_global_wifi_manager->scan_timer != NULL)
    {
        joyinside_timer_stop(_global_wifi_manager->scan_timer);
    }
    /* 中止进行中的扫描，忽略返回值：可能本来就没有扫描在跑 */
    esp_wifi_scan_stop();
    joyinside_log_info(TAG, "Provisioning scan stopped");
}

esp_err_t wifi_manager_get_scan_result(const wifi_mgr_ap_info_t **ap_list, uint16_t *ap_count)
{
    /* 出参为空时无法返回结果 */
    if (ap_list == NULL || ap_count == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }

    /* 管理器未初始化或还没有任何扫描结果 */
    if (!_global_wifi_manager || _global_wifi_manager->ap_count == 0)
    {
        return ESP_ERR_INVALID_STATE;
    }

    *ap_list = _global_wifi_manager->ap_list;
    *ap_count = _global_wifi_manager->ap_count;
    return ESP_OK;
}
