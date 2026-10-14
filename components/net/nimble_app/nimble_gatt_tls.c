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
#include "nimble_gatt_tls.h"
#include "wifi_manager.h"

static const char *TAG = "ble_gatt";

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

static int _tls_chr_notify_cb(uint16_t conn_handle, uint16_t attr_handle, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    joyinside_log_warn(TAG, "assert 0");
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
        joyinside_log_info(TAG, "[%d] om_len=%d", tag++, om->om_len);
        jd_gatt_tls_recv(conn_handle, om->om_data, om->om_len);
        om = SLIST_NEXT(om, om_next);
    }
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
    joyinside_log_info(TAG, "ssid_len:%d,index:%d",ssid_len,index);
    if (len >= index + ssid_len && ssid_len > 0) {
        memmove(data + index - 1, data + index, ssid_len);
        ssid = (char *)(data + index - 1);
        data[index + ssid_len - 1] = 0;
        index = index + ssid_len;
    }
    if (len > index)
        psk_len = data[index++];
    joyinside_log_info(TAG, "psk_len:%d,index:%d",psk_len,index);
    if (len >= index + psk_len && psk_len > 0) {
        memmove(data + index - 1, data + index, psk_len);
        psk = (char *)(data + index - 1);
        data[index + psk_len - 1] = 0;
        index = index + psk_len;
    }
    if (len > index)
        token_len = data[index++];
    joyinside_log_info(TAG, "token_len:%d,index:%d",token_len,index);
    if (len >= index + token_len && token_len > 0) {
        memmove(data + index - 1, data + index, token_len);
        token = (char *)(data + index - 1);
        data[index + token_len - 1] = 0;
        index = index + token_len;
    }

    if (len > index)
        server_len = data[index++];
    joyinside_log_info(TAG, "server_len:%d,index:%d",server_len,index);
    if (len >= index + server_len && server_len > 0) {
        memmove(data + index - 1, data + index, server_len);
        server = (char *)(data + index - 1);
        data[index + server_len - 1] = 0;
        index = index + server_len;
    }

    if (len > index)
        timestamp_len = data[index++];
    joyinside_log_info(TAG, "timestamp_len:%d,index:%d",timestamp_len,index);
    if (len >= index + timestamp_len && timestamp_len > 0) {
        memmove(data + index - 1, data + index, timestamp_len);
        timestamp = (char *)(data + index - 1);
        data[index + timestamp_len - 1] = 0;
        index = index + timestamp_len;
    }

    joyinside_log_info(TAG, "Setup infomations:");
    joyinside_log_info(TAG, "\t ssid: %s", ssid?ssid:"NULL");
    joyinside_log_info(TAG, "\t psk: %s", psk?psk:"NULL");
    joyinside_log_info(TAG, "\t token: %s", token?token:"NULL");
    joyinside_log_info(TAG, "\t server: %s", server?server:"NULL");
    joyinside_log_info(TAG, "\t timestamp: %s", timestamp?timestamp:"NULL");

    ack[0] = 0;         // ack_type
    ack[1] = data[1];   // msg_id
    ack[2] = code;
    jd_gatt_tls_send(conn_id, ack, 3);

    if (_app_cb) {
        _app_cb(_user_data, server, token, ssid, psk, timestamp, NULL);
    }
    SET_FLAGS(HAS_CONFIGERED, 1);
}

/* 配网状态取值，用于 0x26 应答；此处只列本分支会上报的三种。
 * 协议另有 0x8001 连接 Wi-Fi 失败、0x0002/0x8002 取证书、0x0003/0x8003 连服务器、
 * 0xFFFE 未知错误，当前没有对应的状态来源，暂不上报。 */
enum {
    WIFI_STATUS_BLE_PAIR_SUCCESS    = 0x0000,   /* 配网成功 */
    WIFI_STATUS_WIFI_CONNECTING     = 0x0001,   /* 正在连接 Wi-Fi */
    WIFI_STATUS_NOT_RECEIVED_CONFIG = 0xFFFF,   /* 尚未收到配网消息 */
};

/* 应答配置状态查询。
 * 入口参数 conn_id 为发起查询的连接标识，data 为 APP 的 0x25 请求且格式为 | cmd | msgID |，
 * len 为请求字节数；无返回值。 */
static void configure_status_get(int conn_id, uint8_t *data, size_t len)
{
    /* 请求不足 2 字节时缺少 msgID，无法应答 */
    if (len < 2)
    {
        joyinside_log_warn(TAG, "configure status get: request too short (%d)", (int)len);
        return;
    }

    uint8_t msg_id = data[1];   /* 请求消息号，原样回填供 APP 匹配应答 */

    /* 默认按未收到配网消息应答，只有收到过 0x11 配网消息后才按实际连接进展取值 */
    uint16_t status = WIFI_STATUS_NOT_RECEIVED_CONFIG;

    /* 已收到过配网消息，按 Wi-Fi 实际进展取值 */
    if (GET_FLAGS(HAS_CONFIGERED))
    {
        /* 已取到 IP，配网已成功 */
        if (wifi_manager_is_connected())
        {
            status = WIFI_STATUS_BLE_PAIR_SUCCESS;
        }
        /* 已关联或正在关联但尚未取到 IP */
        else if (wifi_manager_is_connecting())
        {
            status = WIFI_STATUS_WIFI_CONNECTING;
        }
        /* 已配置但当前既未连接也不在连接：协议无对应取值，保持未收到配网消息 */
    }

    joyinside_log_info(TAG, "configure status get: status=0x%04X", status);

    /* 应答格式 | cmd(0x26) | msgID | status(2 bytes) |，status 为大端 */
    uint8_t resp[4];
    resp[0] = JD_DEV_MODEL_CMD_CONFIGURE_STATUS;
    resp[1] = msg_id;
    resp[2] = (status >> 8) & 0xFF;   /* status 高字节 */
    resp[3] = status & 0xFF;          /* status 低字节 */

    jd_gatt_tls_send(conn_id, resp, sizeof(resp));
}

/* 组包应答配网期间的附近 Wi-Fi 列表。
 * 入口参数 conn_id 为发起查询的连接标识，data 为 APP 的 0x28 请求且格式为 | cmd | msgID | max_count |，
 * len 为请求字节数；无返回值。 */
static void wifi_info_list_get(int conn_id, uint8_t *data, size_t len)
{
    /* 请求不足 3 字节时缺少 msgID 与 max_count，无法应答 */
    if (len < 3)
    {
        joyinside_log_warn(TAG, "wifi list get: request too short (%d)", (int)len);
        return;
    }

    uint8_t msg_id = data[1];      /* 请求消息号，原样回填供 APP 匹配应答 */
    uint8_t max_count = data[2];   /* APP 期望的最大热点数量，0 表示用默认上限 */

    uint8_t out_buf[256];          /* 应答缓冲区，先按协议头占位再逐条追加热点 */
    out_buf[0] = JD_DEV_MODEL_CMD_WIFI_LIST;
    out_buf[1] = msg_id;
    out_buf[2] = 0;                /* 热点数量占位，组包完成后回填 */

    uint8_t limit = (max_count == 0) ? WIFI_SCAN_MAX_AP_NUM : max_count;   /* 本次应答最多返回的热点数量 */
    /* APP 请求数量超过快照上限时按上限截断 */
    if (limit > WIFI_SCAN_MAX_AP_NUM)
    {
        limit = WIFI_SCAN_MAX_AP_NUM;
    }

    uint16_t offset = 3;           /* 应答写入位置，前 3 字节为协议头 */
    uint8_t actual_cnt = 0;        /* 实际写入应答的热点数量 */

    const wifi_mgr_ap_info_t *ap_list = NULL;   /* 周期扫描缓存的热点快照 */
    uint16_t ap_count = 0;                      /* 快照中的热点数量 */
    esp_err_t err = wifi_manager_get_scan_result(&ap_list, &ap_count);
    /* 首次扫描尚未出结果时无可上报内容，本轮不应答 */
    if (err != ESP_OK)
    {
        joyinside_log_warn(TAG, "wifi list get: no scan result yet");
        return;
    }

    uint16_t i;
    /* 按信号强度顺序遍历快照，直到取满 limit */
    for (i = 0; i < ap_count && actual_cnt < limit; i++)
    {
        const wifi_mgr_ap_info_t *ap = &ap_list[i];   /* 当前待上报的热点 */
        uint8_t ssid_len = (uint8_t)strnlen(ap->ssid, sizeof(ap->ssid) - 1);
        /* 隐藏热点没有名称，跳过 */
        if (ssid_len == 0)
        {
            continue;
        }

        bool duplicate = false;   /* 快照中更靠前的位置是否已有同名热点 */
        uint16_t j;
        /* 与更靠前的热点逐个比较，屏蔽同一 SSID 的多个 BSSID */
        for (j = 0; j < i; j++)
        {
            size_t prev_len = strnlen(ap_list[j].ssid, sizeof(ap_list[j].ssid));
            /* 名称长度相同且内容一致即视为重复 */
            if (prev_len == ssid_len && memcmp(ap->ssid, ap_list[j].ssid, ssid_len) == 0)
            {
                duplicate = true;
                break;
            }
        }
        /* 重复热点不再重复上报 */
        if (duplicate)
        {
            continue;
        }

        uint16_t entry_size = 1 + ssid_len + 1;   /* 单条热点占用字节数：名称长度 + 名称 + 信号强度 */
        /* 缓冲区剩余空间不足时截断本次应答 */
        if (offset + entry_size > sizeof(out_buf))
        {
            joyinside_log_warn(TAG, "wifi list full, truncate at %d APs", actual_cnt);
            break;
        }

        out_buf[offset++] = ssid_len;
        memcpy(&out_buf[offset], ap->ssid, ssid_len);
        offset += ssid_len;
        out_buf[offset++] = (uint8_t)ap->rssi;   /* 信号强度按单字节原样上报，由 APP 侧按有符号解析 */

        actual_cnt++;
    }

    out_buf[2] = actual_cnt;

    joyinside_log_info(TAG, "wifi list get: %d APs, total %d bytes", actual_cnt, offset);
    joyinside_log_printf_hex(JOYINSIDE_LOG_LEVEL_DEBUG, out_buf, offset);

    jd_gatt_tls_send(conn_id, out_buf, offset);
}

static void app_data_recv(int conn_id, uint8_t *data, size_t len)
{
    uint8_t cmd = data[0];
    joyinside_log_info(TAG, "data(%d)", len);
    joyinside_log_printf_hex(JOYINSIDE_LOG_LEVEL_DEBUG, data, len);

    if (cmd == JD_DEV_MODEL_CMD_WIFI_UPDATE) {
        joyinside_log_warn(TAG, "JD_DEV_MODEL_CMD_WIFI_UPDATE");
        
    } else if (cmd == JD_DEV_MODEL_CMD_WIFI_STATUS_GET) {
        joyinside_log_warn(TAG, "JD_DEV_MODEL_CMD_WIFI_STATUS_GET");
        uint8_t code = JD_DEV_MODEL_CMD_WIFI_STATUS_REPORT;
    } else if (cmd == JD_DEV_MODEL_CMD_WIFI_CONFIGURE) {
        ble_wifi_config(conn_id, data, len);
    } else if (cmd == JD_DEV_MODEL_CMD_WIFI_LIST_GET) {
        joyinside_log_warn(TAG, "JD_DEV_MODEL_CMD_WIFI_LIST_GET");
        wifi_info_list_get(conn_id, data, len);
    } else if (cmd == JD_DEV_MODEL_CMD_CONFIGURE_STATUS_GET) {
        joyinside_log_warn(TAG, "JD_DEV_MODEL_CMD_CONFIGURE_STATUS_GET");
        configure_status_get(conn_id, data, len);
    }
}

static void do_disconnect_action(void)
{
    jd_gatt_tls_disconnect(current_conn);
    current_conn = INVALID_CONN_ID;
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
        /* Link established or connect attempt failed */
        joyinside_log_info(TAG, "BLE_GAP_EVENT_LINK_ESTAB: %s; status=%d",
                    event->connect.status == 0 ? "Success" : "Failed",
                    event->connect.status);

        if (event->connect.status != 0) {
            /* Connect failed: restart advertising */
            start_advertise();
        }
        return 0;
    case BLE_GAP_EVENT_CONNECT:
        current_conn = event->connect.conn_handle;
        return 0;
    case BLE_GAP_EVENT_DISCONNECT:
        joyinside_log_info(TAG, "BLE_GAP_EVENT_DISCONNECT; reason=%d", event->disconnect.reason);
        do_disconnect_action();
        /* Reset GATT TLS connection handle */
        ble_gatt_tls_reset_connection();
        
        if (!GET_FLAGS(ALWAYS_RUN_BIT) && !GET_FLAGS(HAS_CONFIGERED)) {
            /* Disconnected: restart advertising */
            start_advertise();
        }
        return 0;

    case BLE_GAP_EVENT_CONN_UPDATE:
        /* Connection parameters updated */
        joyinside_log_info(TAG, "BLE_GAP_EVENT_CONN_UPDATE; status=%d", event->conn_update.status);
        return 0;

    case BLE_GAP_EVENT_ADV_COMPLETE:
        joyinside_log_info(TAG, "BLE_GAP_EVENT_ADV_COMPLETE; reason=%d", event->adv_complete.reason);
        return 0;

    case BLE_GAP_EVENT_SUBSCRIBE:
        joyinside_log_info(TAG, "BLE_GAP_EVENT_SUBSCRIBE; conn_handle=%d attr_handle=%d "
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
        joyinside_log_info(TAG, "BLE_GAP_EVENT_MTU; conn_handle=%d cid=%d mtu=%d",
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
        ctx.handshake_status_cb = NULL;
        _current_conn_handle = event->mtu.conn_handle;
        jd_gatt_tls_connect(event->mtu.conn_handle, &ctx);
        return 0;
    }

    return 0;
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
