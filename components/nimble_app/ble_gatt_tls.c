#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "host/ble_hs.h"
#include "os/os_mbuf.h"

#include "esp_timer.h"

#include "joyinside_log.h"
#include "nimble_app.h"
#include "jd_gatt_tls.h"
#include "common.h"
#include "ble_gatt_tls.h"
#include "wifi_manager.h"

#define CONTINUE_HANDSHAKE_FAILE_LIMIT_COUNT (5)
static uint64_t handshake_fail_time[CONTINUE_HANDSHAKE_FAILE_LIMIT_COUNT];
static uint64_t last_handshake_time;

// static const ble_uuid16_t _tls_srv_uuid = BLE_UUID16_INIT(0xACAC);
static const ble_uuid16_t _tls_srv_uuid = BLE_UUID16_INIT(0xFE70);
static const ble_uuid16_t _tls_chr_write = BLE_UUID16_INIT(0x0001);
static const ble_uuid16_t _tls_chr_read = BLE_UUID16_INIT(0x0002);
static uint16_t _notify_handle;
static uint16_t _current_conn_handle = BLE_HS_CONN_HANDLE_NONE;

static nimble_app_cb_t _app_cb = NULL;
static void *_user_data = NULL;
#define INVALID_CONN_ID (0xffff)
static uint16_t current_conn = INVALID_CONN_ID;


static uint8_t __flags = 0;

#define ALWAYS_RUN_BIT 0
#define HAS_CONFIGERED 1

#define GET_FLAGS(bit)  (__flags & (0x01 << bit))
#define SET_FLAGS(bit, value) \
    do { \
        if (value) { \
            __flags |= (0x01 << bit); \
        } else { \
            __flags &= (~(0x01 << bit)); \
        } \
    } while(0) 

void nimble_app_set_cb(nimble_app_cb_t cb, void *user_data, int always_run)
{
    _app_cb = cb;
    _user_data = user_data;

    SET_FLAGS(ALWAYS_RUN_BIT, always_run);
}

void ble_gatt_tls_reset_connection(void)
{
    _current_conn_handle = BLE_HS_CONN_HANDLE_NONE;
}

static void update_handshake_fail_time(void)
{
    int min_idx = 0;
    uint64_t min = 0xffffffffffffffff;
    for (int i = 0; i < CONTINUE_HANDSHAKE_FAILE_LIMIT_COUNT; i++) {
        if (handshake_fail_time[i] < min) {
            min = handshake_fail_time[i];
            min_idx = i;
        }
    }
    joyinside_log_info("min_idx = %d, time = %lld", min_idx, last_handshake_time);
    handshake_fail_time[min_idx] = last_handshake_time;
}

static void handshake_fail_time_reset(void)
{
    joyinside_log_info("handshake_fail_time_reset");
    for (int i = 0; i < CONTINUE_HANDSHAKE_FAILE_LIMIT_COUNT; i++) {
        handshake_fail_time[i] = 0;
    }
}

static bool check_if_can_connect(void)
{
    uint64_t min = 0xffffffffffffffff;
    for (int i = 0; i < CONTINUE_HANDSHAKE_FAILE_LIMIT_COUNT; i++) {
        if (handshake_fail_time[i] < min) {
            min = handshake_fail_time[i];
        }
    }

    uint64_t current = esp_timer_get_time();
    if (min != 0 && current - min < CONTINUE_HANDSHAKE_FAILE_LIMIT_COUNT) {
        joyinside_log_info("can't connect");
        return false;
    } else {
        joyinside_log_info("can connect");
        return true;
    }
}

static int _tls_chr_notify_cb(uint16_t conn_handle, uint16_t attr_handle, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    joyinside_log_warn("assert 0");
    return BLE_ATT_ERR_UNLIKELY;
}

static int gatt_tls_notify(uint16_t conn_handle, const uint8_t *dat, int len)
{
    struct os_mbuf *om = ble_hs_mbuf_from_flat(dat, len);
    return ble_gattc_notify_custom(conn_handle, _notify_handle, om);
}

static int _tls_chr_recv_cb(uint16_t conn_handle, uint16_t attr_handle, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    struct os_mbuf *om = ctxt->om;

    int tag = 0;
    while (om) {
        joyinside_log_info("[%d] om_len=%d", tag++, om->om_len);
        jd_gatt_tls_recv(conn_handle, om->om_data, om->om_len);
        om = SLIST_NEXT(om, om_next);
    }
    //ble_gattc_notify_custom(conn_handle, _notify_handle, om);
    return 0;
}

static const struct ble_gatt_svc_def gatt_tls_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &_tls_srv_uuid.u,
        .characteristics = (struct ble_gatt_chr_def[])
        {  {
                .uuid = &_tls_chr_write.u,
                .access_cb = _tls_chr_recv_cb,
                .flags = BLE_GATT_CHR_F_WRITE_NO_RSP,
            }, {
                .uuid = &_tls_chr_read.u,
                .access_cb = _tls_chr_notify_cb,
                .val_handle = &_notify_handle,
                .flags = BLE_GATT_CHR_F_NOTIFY,
            }, {
                0, /* No more characteristics in this service. */
            }
        },
    },

    {
        0, /* No more services. */
    },
};

static void channel_established_success(int conn_id, uint16_t mtu)
{
}

static void channel_destroyed(int conn_id)
{
}


static bool handshake_succeed = false;
static void handshake_status_recv(int conn_id, gatt_handshake_status_t code)
{
    switch (code) {
    case HANDSHAKE_STATUS_SUCCESS:
    case HANDSHAKE_STATUS_SKIPPED:
        handshake_succeed = true;
        handshake_fail_time_reset();
        break;
    case HANDSHAKE_STATUS_RESTART:
        if (!handshake_succeed) {
            update_handshake_fail_time();
        }
        last_handshake_time = esp_timer_get_time();
        handshake_succeed = false;
        break;
    case HANDSHAKE_STATUS_CLIENT_DECRYPT_FAIL:
    case HANDSHAKE_STATUS_CLIENT_VERIFY_FAIL:
        update_handshake_fail_time();
        break;
    default:
        break;

    }
}

typedef enum {
    WIFI_CONFIG_FILED_SSID,
    WIFI_CONFIG_FILED_PSK,
    WIFI_CONFIG_FILED_TOKEN,
    WIFI_CONFIG_FILED_SERVER,
    WIFI_CONFIG_FILED_TIMESTAMP,
}wifi_config_filed_t;

struct wifi_config {
    uint8_t msgid;
    uint8_t len[5];
    uint8_t *value[5];
};

static void ble_wifi_config(int conn_id, uint8_t *data, size_t len)
{
    struct wifi_config config = {0x00};
    config.msgid = data[0];
    int i;
    uint8_t *ptr = data + 2;
    for (i = 0; i < 5 && ptr < data + len; i++) {
        (config.len)[i] = *ptr; ptr ++;
        (config.value)[i] = ptr; ptr += config.len[i];
    }
    
    uint8_t code = 0;
    uint16_t index = 2;
    uint8_t ack[3];
    char *token = NULL, *ssid = NULL, *psk = NULL;
    char*timestamp = NULL;
    char *server = NULL;

    uint8_t ssid_len = 0, psk_len = 0, token_len = 0, server_len = 0;
    uint8_t timestamp_len = 0;

    int server_count = 0;

    if (len > index)
        ssid_len = data[index++];
    joyinside_log_info("ssid_len:%d,index:%d",ssid_len,index);
    if (len >= index + ssid_len && ssid_len > 0) {
        memmove(data + index - 1, data + index, ssid_len);
        ssid = (char *)(data + index - 1);
        data[index + ssid_len - 1] = 0;
        index = index + ssid_len;
    }
    if (len > index)
        psk_len = data[index++];
    joyinside_log_info("psk_len:%d,index:%d",psk_len,index);
    if (len >= index + psk_len && psk_len > 0) {
        memmove(data + index - 1, data + index, psk_len);
        psk = (char *)(data + index - 1);
        data[index + psk_len - 1] = 0;
        index = index + psk_len;
    }
    if (len > index)
        token_len = data[index++];
    joyinside_log_info("token_len:%d,index:%d",token_len,index);
    if (len >= index + token_len && token_len > 0) {
        memmove(data + index - 1, data + index, token_len);
        token = (char *)(data + index - 1);
        data[index + token_len - 1] = 0;
        index = index + token_len;
    }

    if (len > index)
        server_len = data[index++];
    joyinside_log_info("server_len:%d,index:%d",server_len,index);
    if (len >= index + server_len && server_len > 0) {
        memmove(data + index - 1, data + index, server_len);
        server = (char *)(data + index - 1);
        data[index + server_len - 1] = 0;
        index = index + server_len;
    }

    if (len > index)
        timestamp_len = data[index++];
    joyinside_log_info("timestamp_len:%d,index:%d",timestamp_len,index);
    if (len >= index + timestamp_len && timestamp_len > 0) {
        memmove(data + index - 1, data + index, timestamp_len);
        timestamp = (char *)(data + index - 1);
        data[index + timestamp_len - 1] = 0;
        index = index + timestamp_len;
    }

    joyinside_log_info("Setup infomations:");
    joyinside_log_info("\t ssid: %s\n", ssid?ssid:"NULL");
    joyinside_log_info("\t psk: %s\n", psk?psk:"NULL");
    joyinside_log_info("\t token: %s\n", token?token:"NULL");
    joyinside_log_info("\t server: %s\n", server?server:"NULL");
    joyinside_log_info("\t timestamp: %s\n", timestamp?timestamp:"NULL");

    ack[0] = 0;         // ack_type
    ack[1] = data[1];   // msg_id
    ack[2] = code;
    jd_gatt_tls_send(conn_id, ack, 3);

    if (_app_cb) {
        _app_cb(_user_data, server, token, ssid, psk, timestamp, NULL);
    }
    SET_FLAGS(HAS_CONFIGERED, 1);
}

/**
 * @brief 处理 wifi update 命令 (0x21)
 * APP 向支持 WiFi 的设备修改连接的 WiFi 热点的 ssid 和密码，设备需要应答 ack 消息
 */
static void wifi_info_update(int conn_id, uint8_t *data, size_t len)
{
    // wifi update 命令格式 (0x21):
    // | cmd(0x21) | msgID | ssid len | ssid | psk len | psk |

    uint8_t msg_id = data[1];
    uint8_t code = 0;  // error code, 0 表示成功
    uint16_t index = 2;
    uint8_t ssid_len = 0, psk_len = 0;
    char *ssid = NULL, *psk = NULL;

    // 解析 ssid
    if (len > index) {
        ssid_len = data[index++];
    }
    joyinside_log_info("ssid_len:%d, index:%d", ssid_len, index);
    if (len >= index + ssid_len && ssid_len > 0) {
        memmove(data + index - 1, data + index, ssid_len);
        ssid = (char *)(data + index - 1);
        data[index + ssid_len - 1] = 0;
        index = index + ssid_len;
    }

    // 解析 psk
    if (len > index) {
        psk_len = data[index++];
    }
    joyinside_log_info("psk_len:%d, index:%d", psk_len, index);
    if (len >= index + psk_len && psk_len > 0) {
        memmove(data + index - 1, data + index, psk_len);
        psk = (char *)(data + index - 1);
        data[index + psk_len - 1] = 0;
        index = index + psk_len;
    }

    joyinside_log_info("wifi_info_update:");
    joyinside_log_info("\t ssid: %s", ssid ? ssid : "NULL");
    joyinside_log_info("\t psk: %s", psk ? psk : "NULL");

    // 发送 ack 应答
    // ack 格式: | cmd(0x00) | msgID | error_code |
    uint8_t ack[3];
    ack[0] = JD_DEV_MODEL_CMD_ACK;  // 0x00
    ack[1] = msg_id;
    ack[2] = code;
    jd_gatt_tls_send(conn_id, ack, 3);

    // TODO: 实际更新 WiFi 配置的逻辑
    if (ssid && psk) {
        joyinside_log_info("Updating WiFi: ssid=%s", ssid);
        wifi_manager_connect(ssid, psk);  // 可根据需要启用
    }
}

/**
 * @brief 处理 wifi status get 命令 (0x22)
 * APP 请求获取网关 WiFi 状态信息，网关回复 wifi status 消息 (0x23)
 */
static void wifi_status_get(int conn_id, uint8_t *data, size_t len)
{
    // wifi status get 格式: | cmd(0x22) | msgID |
    uint8_t msg_id = data[1];

    // wifi status 应答格式 (0x23):
    // | cmd(0x23) | msgID | wifi_state | eth_state | rssi | mac_len | mac | ssid_len | ssid | ip_len | ip |
    // wifi_state:
    //   0: 未连接
    //   1: 已连接且能访问外网
    //   2: 已连接但无法访问外网
    //   3: 密码错误
    // eth_state:
    //   0: 无法访问互联网
    //   1: 能访问互联网

    uint8_t wifi_state = 0;  // 默认未连接
    uint8_t ethernet_state = 0;  // 有线网络状态，默认无法访问
    int8_t rssi = 0;
    char *mac = NULL;
    char *ip = NULL;

    // 获取连接状态
    if (wifi_manager_is_connected()) {
        wifi_state = 1;  // 已连接且能访问外网 (简化处理)
    } else if (wifi_manager_is_connecting()) {
        wifi_state = 1;  // 正在连接中
    } else {
        wifi_state = 0;  // 未连接
    }

    // 获取信号强度
    rssi = wifi_manager_get_rssi();

    // 获取 MAC 地址
    mac = wifi_manager_get_mac();

    // 获取 IP 地址
    ip = wifi_manager_get_ip();

    // 构建响应数据
    uint8_t resp[128];
    int index = 0;

    resp[index++] = JD_DEV_MODEL_CMD_WIFI_STATUS_REPORT;  // cmd type: 0x23
    resp[index++] = msg_id;  // msgID 与请求一致
    resp[index++] = wifi_state;  // WiFi 网络状态
    resp[index++] = ethernet_state;  // 有线网络状态
    resp[index++] = (int8_t)rssi;  // RSSI 信号强度

    // MAC 地址
    if (strlen(mac) > 0) {
        uint8_t mac_len = strlen(mac);
        resp[index++] = mac_len;
        memcpy(&resp[index], mac, mac_len);
        index += mac_len;
    } else {
        resp[index++] = 0;  // mac len = 0
    }

    // SSID (当前 wifi_manager 没有提供获取 ssid 的接口，暂时传空)
    resp[index++] = 0;  // ssid len = 0

    // IP 地址
    if (strlen(ip) > 0) {
        uint8_t ip_len = strlen(ip);
        resp[index++] = ip_len;
        memcpy(&resp[index], ip, ip_len);
        index += ip_len;
    } else {
        resp[index++] = 0;  // ip len = 0
    }

    // joyinside_log_info("wifi_status_get: wifi_state=%d, rssi=%d, mac=%s, ip=%s",
    //                    wifi_state, rssi, mac ? mac : "NULL", ip ? ip : "NULL");
    joyinside_log_info("wifi_status_get: wifi_state=%d, rssi=%d, mac=%s, ip=%s",
                    wifi_state, rssi, mac, ip);

    // 发送响应
    jd_gatt_tls_send(conn_id, resp, index);
}

/**
 * @brief 处理 configure status get 命令 (0x25)
 * APP 请求获取模组当前的配置状态，设备回复 configure status (0x26)
 */
static void configure_status_get(int conn_id, uint8_t *data, size_t len)
{
    // configure status get 格式: | cmd(0x25) | msgID |
    uint8_t msg_id = data[1];

    // configure status 应答格式 (0x26):
    // | cmd(0x26) | msgID | status(2 bytes) |
    // status 定义:
    // 0x0000: 配网成功
    // 0x0001: 正在连接Wifi
    // 0x8001: 连接WIFI失败
    // 0x0002: 正在获取证书
    // 0x8002: 获取证书失败
    // 0x0003: 正在连接服务器
    // 0x8003: 服务器连接失败
    // 0xFFFE: 未知错误
    // 0xFFFF: 未收到配置消息

    uint16_t status = WIFI_STATUS_NOT_RECEIVED_CONFIG;  // 默认: 未收到配置消息

    // 检查配置状态
    if (GET_FLAGS(HAS_CONFIGERED)) {
        // 已收到配置消息，检查 WiFi 连接状态
        if (wifi_manager_is_connected()) {
            status = WIFI_STATUS_BLE_PAIR_SUCCESS;  // 配网成功
        } else if (wifi_manager_is_connecting()) {
            status = WIFI_STATUS_WIFI_CONNECTING;  // 正在连接Wifi
        } else {
            // status = WIFI_STATUS_WIFI_CONNECTION_FAILED;  // 连接WIFI失败
        }
    }

    joyinside_log_info("configure_status_get: status=0x%04X", status);

    // 构建响应 (大端字节序)
    uint8_t resp[4];
    resp[0] = JD_DEV_MODEL_CMD_CONFIGURE_STATUS;  // 0x26
    resp[1] = msg_id;
    resp[2] = (status >> 8) & 0xFF;  // status 高字节
    resp[3] = status & 0xFF;          // status 低字节

    jd_gatt_tls_send(conn_id, resp, 4);
}

static void wifi_info_list_get(int conn_id, uint8_t *data, size_t len)
{
    uint8_t msg_id = data[1];
    uint8_t max_count = data[2];

    uint8_t out_buf[256];
    out_buf[0] = JD_DEV_MODEL_CMD_WIFI_LIST;  // 0x28
    out_buf[1] = msg_id;
    out_buf[2] = 0;

    uint8_t limit = (max_count == 0) ? 10 : max_count;
    if (limit > 10) {
        limit = 10;
    }

    uint16_t offset = 3;
    uint8_t actual_cnt = 0;

    const wifi_mgr_ap_info_t *ap_list = NULL;
    uint16_t ap_count = 0;
    esp_err_t err = wifi_manager_get_scan_result(&ap_list, &ap_count);
    if (err != ESP_OK) {
        //
        return;
    }

    for (uint16_t i = 0; i < ap_count && actual_cnt < limit; i++) {
        const wifi_mgr_ap_info_t *ap = &ap_list[i];
        uint8_t ssid_len = (uint8_t)strnlen((const char *)ap->ssid, sizeof(ap->ssid) - 1);
        if (ssid_len == 0) {
            continue;
        }

        // 过滤重复 SSID：检查之前的 AP 是否已有相同 SSID
        bool duplicate = false;
        for (uint16_t j = 0; j < i; j++) {
            if (strnlen((const char *)ap_list[j].ssid, sizeof(ap_list[j].ssid)) == ssid_len &&
                memcmp(ap->ssid, ap_list[j].ssid, ssid_len) == 0) {
                duplicate = true;
                break;
            }
        }
        if (duplicate) {
            continue;
        }

        uint16_t entry_size = 1 + ssid_len + 1;
        if (offset + entry_size > 256) {
            joyinside_log_warn("Buffer full, truncating at %d APs", actual_cnt);
            break;
        }

        out_buf[offset++] = ssid_len;
        memcpy(&out_buf[offset], ap->ssid, ssid_len);
        offset += ssid_len;
        out_buf[offset++] = (uint8_t)(ap->rssi);

        actual_cnt++;
    }
    out_buf[2] = actual_cnt;

    joyinside_log_info("wifi list get: %d APs, total %d bytes", actual_cnt, offset);
    joyinside_log_printf_hex(JOYINSIDE_LOG_LEVEL_DEBUG, out_buf, offset);

    jd_gatt_tls_send(conn_id, out_buf, offset);
}

static void app_data_recv(int conn_id, uint8_t *data, size_t len)
{
    uint8_t cmd = data[0];
    joyinside_log_info("data(%d)", len);
    joyinside_log_printf_hex(JOYINSIDE_LOG_LEVEL_DEBUG, data, len);

    if (cmd == JD_DEV_MODEL_CMD_WIFI_UPDATE) {
        joyinside_log_warn("JD_DEV_MODEL_CMD_WIFI_UPDATE");
        wifi_info_update(conn_id, data, len);
    } else if (cmd == JD_DEV_MODEL_CMD_WIFI_STATUS_GET) {
        joyinside_log_warn("JD_DEV_MODEL_CMD_WIFI_STATUS_GET");
        wifi_status_get(conn_id, data, len);
    } else if (cmd == JD_DEV_MODEL_CMD_WIFI_CONFIGURE) {
        joyinside_log_warn("JD_DEV_MODEL_CMD_WIFI_CONFIGURE");
        ble_wifi_config(conn_id, data, len);
    } else if (cmd == JD_DEV_MODEL_CMD_CONFIGURE_STATUS_GET) {
        joyinside_log_warn("JD_DEV_MODEL_CMD_CONFIGURE_STATUS_GET");
        configure_status_get(conn_id, data, len);
    } else if (cmd == JD_DEV_MODEL_CMD_CLOSE_GATT_CONNECTION) {
        ble_server_disconnect_safe(); 
    } else if (cmd == JD_DEV_MODEL_CMD_WIFI_LIST_GET) {
        wifi_info_list_get(conn_id, data, len);
    } else {
        joyinside_log_warn("Unknown cmd: 0x%02X", cmd);
    }
}

static void do_disconnect_action(void)
{
    jd_gatt_tls_disconnect(current_conn);
    current_conn = INVALID_CONN_ID;

    if (!handshake_succeed) {
        update_handshake_fail_time();
    }
    handshake_succeed = false;
}

int ble_service_notify(int conn_id, const uint8_t *data, size_t len)
{
    struct os_mbuf *om = ble_hs_mbuf_from_flat(data, len);
    return ble_gattc_notify_custom(conn_id, _notify_handle, om);
}

int gatt_tls_srv_init(void)
{
    int rc = ble_gatts_count_cfg(gatt_tls_svcs);
    if (rc != 0) {
        return rc;
    }

    rc = ble_gatts_add_svcs(gatt_tls_svcs);
    if (rc != 0) {
        return rc;
    }

    jd_gatt_tls_init();

    return 0;
}

int gatt_tls_srv_finish(void)
{
    int rc = ble_gatts_count_cfg(gatt_tls_svcs);
    if (rc != 0) {
        return rc;
    }

    rc = ble_gatts_add_svcs(gatt_tls_svcs);
    if (rc != 0) {
        return rc;
    }

    jd_gatt_tls_init();

    return 0;
}


int nimble_server_gap_event(struct ble_gap_event *event, void *arg)
{
    switch (event->type) {
    case BLE_GAP_EVENT_LINK_ESTAB:
        /* 新连接建立或连接尝试失败 */
        joyinside_log_info("BLE_GAP_EVENT_LINK_ESTAB: %s; status=%d",
                    event->connect.status == 0 ? "Success" : "Failed",
                    event->connect.status);

        if (event->connect.status != 0) {
            /* 连接失败，重新开始广播 */
            start_advertise();
        }
        return 0;
    case BLE_GAP_EVENT_CONNECT:
        current_conn = event->connect.conn_handle;
        if (!check_if_can_connect()) {
            return 0;
        }
        return 0;
    case BLE_GAP_EVENT_DISCONNECT:
        joyinside_log_info("BLE_GAP_EVENT_DISCONNECT; reason=%d", event->disconnect.reason);
        do_disconnect_action();
        /* 重置GATT TLS连接句柄 */
        ble_gatt_tls_reset_connection();
        
        if (!GET_FLAGS(ALWAYS_RUN_BIT) && !GET_FLAGS(HAS_CONFIGERED)) {
            /* 服务器连接断开，重新开始广播 */
            start_advertise();
        }
        return 0;

    case BLE_GAP_EVENT_CONN_UPDATE:
        /* 连接参数更新 */
        joyinside_log_info("BLE_GAP_EVENT_CONN_UPDATE; status=%d", event->conn_update.status);
        return 0;

    case BLE_GAP_EVENT_ADV_COMPLETE:
        joyinside_log_info("BLE_GAP_EVENT_ADV_COMPLETE; reason=%d", event->adv_complete.reason);
        return 0;

    case BLE_GAP_EVENT_SUBSCRIBE:
        joyinside_log_info("BLE_GAP_EVENT_SUBSCRIBE; conn_handle=%d attr_handle=%d "
                    "reason=%d prevn=%d curn=%d previ=%d curi=%d\n",
                    event->subscribe.conn_handle,
                    event->subscribe.attr_handle,
                    event->subscribe.reason,
                    event->subscribe.prev_notify,
                    event->subscribe.cur_notify,
                    event->subscribe.prev_indicate,
                    event->subscribe.cur_indicate);
        return 0;

    case BLE_GAP_EVENT_MTU:
        joyinside_log_info("BLE_GAP_EVENT_MTU; conn_handle=%d cid=%d mtu=%d\n",
                    event->mtu.conn_handle,
                    event->mtu.channel_id,
                    event->mtu.value);
        gatt_tls_ctx_t ctx;
        ctx.mtu = event->mtu.value - 3;
        ctx.role = GATT_TLS_ROLE_SERVER;
        ctx.type = GATT_TLS_TYPE_PROVISION;
        ctx.send_cb = ble_service_notify;
        ctx.recv_cb = app_data_recv;
        ctx.channel_destroyed_cb = channel_destroyed;
        ctx.channel_established_cb = channel_established_success;
        ctx.handshake_status_cb = handshake_status_recv;
        _current_conn_handle = event->mtu.conn_handle;
        jd_gatt_tls_connect(event->mtu.conn_handle, &ctx);
        last_handshake_time = esp_timer_get_time();
        handshake_succeed = false;
        return 0;
    }

    return 0;
}

void ble_server_disconnect_safe(void)
{
    if (_current_conn_handle != BLE_HS_CONN_HANDLE_NONE) {
        int rc = ble_gap_terminate(_current_conn_handle, BLE_ERR_REM_USER_CONN_TERM);
        if (rc != 0) {
            joyinside_log_err("ble_gap_terminate failed: %d\n", rc);
        }
    }
}

#ifdef RT_USING_FINSH

#include "rt_shell.h"
int cmd_ble_send(int argn, char **argv)
{
    if (argn < 3) {
        printf("usage: %s conn_handle data[xxx]", argv[0]);
        return 0;
    }

    int conn_handle = atoi(argv[1]);
    const char *dat = argv[2];
    printf("gatt send data: %s\n", dat);

    gatt_tls_notify(conn_handle, (const uint8_t *)dat, strlen(dat));
    return 0;
}
MSH_CMD_EXPORT_ALIAS(cmd_ble_send, ble_send, ble send data.);

#endif
