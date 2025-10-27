#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "host/ble_hs.h"
#include "os/os_mbuf.h"

#include "esp_timer.h"

#include "hal_log.h"
#include "nimble_app.h"
#include "aciga_gatt_tls.h"
#include "common.h"
#include "nimble_client.h"
#include "ble_gatt_tls.h"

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

void nimble_app_set_cb(nimble_app_cb_t cb, void *user_data)
{
    _app_cb = cb;
    _user_data = user_data;
}

void ble_gatt_tls_reset_connection(void)
{
    _current_conn_handle = BLE_HS_CONN_HANDLE_NONE;
}

static void update_handshake_fail_time(void)
{
    int min_idx;
    uint64_t min = 0xffffffffffffffff;
    for (int i = 0; i < CONTINUE_HANDSHAKE_FAILE_LIMIT_COUNT; i++) {
        if (handshake_fail_time[i] < min) {
            min = handshake_fail_time[i];
            min_idx = i;
        }
    }
    hal_log_info("min_idx = %d, time = %lld", min_idx, last_handshake_time);
    handshake_fail_time[min_idx] = last_handshake_time;
}

static void handshake_fail_time_reset(void)
{
    hal_log_info("handshake_fail_time_reset");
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
        hal_log_info("can't connect");
        return false;
    } else {
        hal_log_info("can connect");
        return true;
    }
}

static void handshake_timeout(void)
{
    hal_log_err("handshake timeout, close connection");
    
    nimble_client_disconnect();
}

static int _tls_chr_notify_cb(uint16_t conn_handle, uint16_t attr_handle, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    hal_log_warn("assert 0");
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
        hal_log_info("[%d] om_len=%d", tag++, om->om_len);
        aciga_gatt_tls_recv(conn_handle, om->om_data, om->om_len);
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

static void app_data_recv(int conn_id, uint8_t *data, size_t len)
{
    uint8_t cmd = data[0];
    hal_log_info("data(%d)", len);
    hal_log_hex_info(data, len);

    if (cmd == ACIGA_DEV_MODEL_CMD_WIFI_UPDATE) {
        hal_log_warn("ACIGA_DEV_MODEL_CMD_WIFI_UPDATE");
    } else if (cmd == ACIGA_DEV_MODEL_CMD_WIFI_STATUS_GET) {
        hal_log_warn("ACIGA_DEV_MODEL_CMD_WIFI_STATUS_GET");
        uint8_t code = ACIGA_DEV_MODEL_CMD_WIFI_STATUS_REPORT;
    } else if (cmd == ACIGA_DEV_MODEL_CMD_WIFI_CONFIGURE) {
        uint8_t code = 0;
        uint16_t access_token_len = 0, index = 2;
        uint8_t ack[3];
        char *token = NULL, *ssid = NULL, *psk = NULL, *psk64 = NULL, *timezone = "GMT-8", *region = NULL;
        char *access_token = NULL, *domain_url = NULL, *client_id = NULL, *client_secret = NULL, *system_code = NULL;

        uint8_t ssid_len = 0, psk_len = 0, psk64_len = 0, token_len = 0, timezone_len = 0, region_len = 0, server_len = 0;
        uint8_t domain_url_len = 0, client_id_len = 0, client_secret_len = 0, system_code_len = 0;
        uint8_t owner_id_len = 0, timestamp_len = 0, httpsurl_len = 0, httpsak_len = 0, httpssk_len = 0;
        char *owner_id = NULL, *timestamp = NULL, *httpsurl = NULL, *httpsak = NULL, *httpssk = NULL;
        char *server = NULL;
        int server_count = 0;

        if (len > index)
            ssid_len = data[index++];
        hal_log_info("ssid_len:%d,index:%d",ssid_len,index);
        if (len >= index + ssid_len && ssid_len > 0) {
            memmove(data + index - 1, data + index, ssid_len);
            ssid = (char *)(data + index - 1);
            data[index + ssid_len - 1] = 0;
            index = index + ssid_len;
        }
        if (len > index)
            psk_len = data[index++];
        hal_log_info("psk_len:%d,index:%d",psk_len,index);
        if (len >= index + psk_len && psk_len > 0) {
            memmove(data + index - 1, data + index, psk_len);
            psk = (char *)(data + index - 1);
            data[index + psk_len - 1] = 0;
            index = index + psk_len;
        }
        if (len > index)
            token_len = data[index++];
        hal_log_info("token_len:%d,index:%d",token_len,index);
        if (len >= index + token_len && token_len > 0) {
            memmove(data + index - 1, data + index, token_len);
            token = (char *)(data + index - 1);
            data[index + token_len - 1] = 0;
            index = index + token_len;
        }
        if (len > index)
            timezone_len = data[index++];
        hal_log_info("timezone_len:%d,index:%d",timezone_len,index);
        if (len >= index + timezone_len && timezone_len > 0) {
            memmove(data + index - 1, data + index, timezone_len);
            timezone = (char *)(data + index - 1);
            data[index + timezone_len - 1] = 0;
            index = index + timezone_len;
        }

        if (len > index)
            region_len = data[index++];
        hal_log_info("region_len:%d,index:%d",region_len,index);
        if (len >= index + region_len && region_len > 0) {
            memmove(data + index - 1, data + index, region_len);
            region = (char *)(data + index - 1);
            data[index + region_len - 1] = 0;
            index = index + region_len;
        }

        if (len > index)
            server_len = data[index++];
        hal_log_info("server_len:%d,index:%d",server_len,index);
        if (len >= index + server_len && server_len > 0) {
            memmove(data + index - 1, data + index, server_len);
            server = (char *)(data + index - 1);
            data[index + server_len - 1] = 0;
            index = index + server_len;
        }

        if (len > index + 1) {
            access_token_len = data[index++];
            access_token_len = data[index++] | (access_token_len << 8);
            hal_log_info("access_token_len:0x%x,index:%d",access_token_len,index);
            if (len >= index + access_token_len && access_token_len > 0) {
                memmove(data + index - 1, data + index, access_token_len);
                data[index + access_token_len - 1] = 0;
                access_token = (char *)(data + index - 1);
            }
            index += access_token_len;
        }

        if (len > index)
            domain_url_len = data[index++];
        hal_log_info("domain_url_len:%d,index:%d",domain_url_len,index);
        if (len >= index + domain_url_len && domain_url_len > 0) {
            memmove(data + index - 1, data + index, domain_url_len);
            domain_url = (char *)(data + index - 1);
            data[index + domain_url_len - 1] = 0;
            index = index + domain_url_len;
        }

        if (len > index)
            client_id_len = data[index++];
        hal_log_info("client_id_len:%d,index:%d",client_id_len,index);
        if (len >= index + client_id_len && client_id_len > 0) {
            memmove(data + index - 1, data + index, client_id_len);
            client_id = (char *)(data + index - 1);
            data[index + client_id_len - 1] = 0;
            index = index + client_id_len;
        }

        if (len > index)
            client_secret_len = data[index++];
        hal_log_info("client_secret_len:%d,index:%d",client_secret_len,index);
        if (len >= index + client_secret_len && client_secret_len > 0) {
            memmove(data + index - 1, data + index, client_secret_len);
            client_secret = (char *)(data + index - 1);
            data[index + client_secret_len - 1] = 0;
            index = index + client_secret_len;
        }

        if (len > index)
            system_code_len = data[index++];
        hal_log_info("system_code_len:%d,index:%d",system_code_len,index);
        if (len >= index + system_code_len && system_code_len > 0) {
            memmove(data + index - 1, data + index, system_code_len);
            system_code = (char *)(data + index - 1);
            data[index + system_code_len - 1] = 0;
            index = index + system_code_len;
        }

        if (len > index)
            owner_id_len = data[index++];
        hal_log_info("owner_id_len:%d,index:%d",owner_id_len,index);
        if (len >= index + owner_id_len && owner_id_len > 0) {
            memmove(data + index - 1, data + index, owner_id_len);
            owner_id = (char *)(data + index - 1);
            data[index + owner_id_len - 1] = 0;
            index = index + owner_id_len;
        }

        if (len > index)
            timestamp_len = data[index++];
        hal_log_info("timestamp_len:%d,index:%d",timestamp_len,index);
        if (len >= index + timestamp_len && timestamp_len > 0) {
            memmove(data + index - 1, data + index, timestamp_len);
            timestamp = (char *)(data + index - 1);
            data[index + timestamp_len - 1] = 0;
            index = index + timestamp_len;
        }

        if (len > index)
            httpsurl_len = data[index++];
        hal_log_info("httpsurl_len:%d,index:%d",httpsurl_len,index);
        if (len >= index + httpsurl_len && httpsurl_len > 0) {
            memmove(data + index - 1, data + index, httpsurl_len);
            httpsurl = (char *)(data + index - 1);
            data[index + httpsurl_len - 1] = 0;
            index = index + httpsurl_len;
        }

        if (len > index)
            httpsak_len = data[index++];
        hal_log_info("httpsak_len:%d,index:%d",httpsak_len,index);
        if (len >= index + httpsak_len && httpsak_len > 0) {
            memmove(data + index - 1, data + index, httpsak_len);
            httpsak = (char *)(data + index - 1);
            data[index + httpsak_len - 1] = 0;
            index = index + httpsak_len;
        }

        if (len > index)
            httpssk_len = data[index++];
        hal_log_info("httpssk_len:%d,index:%d",httpssk_len,index);
        if (len >= index + httpssk_len && httpssk_len > 0) {
            memmove(data + index - 1, data + index, httpssk_len);
            httpssk = (char *)(data + index - 1);
            data[index + httpssk_len - 1] = 0;
            index = index + httpssk_len;
        }

        if (len > index)
            psk64_len = data[index++];
        hal_log_info("psk64_len:%d,index:%d",psk64_len,index);
        if (len >= index + psk64_len && psk64_len > 0) {
            memmove(data + index - 1, data + index, psk64_len);
            psk64 = (char *)(data + index - 1);
            data[index + psk64_len - 1] = 0;
            index = index + psk64_len;
        }

        hal_log_info("Setup infomations:");
        hal_log_info("\t access_token: %s\n", access_token?access_token:"NULL");
        hal_log_info("\t domain_url: %s\n", domain_url?domain_url:"NULL");
        hal_log_info("\t client_id: %s\n", client_id?client_id:"NULL");
        hal_log_info("\t client_secret: %s\n", client_secret?client_secret:"NULL");
        hal_log_info("\t system_code: %s\n", system_code?system_code:"NULL");
        hal_log_info("\t token: %s\n", token?token:"NULL");
        hal_log_info("\t ssid: %s\n", ssid?ssid:"NULL");
        hal_log_info("\t psk: %s\n", psk?psk:"NULL");
        hal_log_info("\t timezone: %s\n", timezone?timezone:"NULL");
        hal_log_info("\t region: %s\n", region?region:"NULL");
        hal_log_info("\t httpsurl: %s\n", httpsurl?httpsurl:"NULL");
        hal_log_info("\t httpsak: %s\n", httpsak?httpsak:"NULL");
        hal_log_info("\t httpssk: %s\n", httpssk?httpssk:"NULL");
        hal_log_info("\t psk64: %s\n", psk64?psk64:"NULL");
        hal_log_info("\t server: %s\n", server?server:"NULL");

        ack[0] = 0;         // ack_type
        ack[1] = data[1];   // msg_id
        ack[2] = code;
        aciga_gatt_tls_send(conn_id, ack, 3);

        if (_app_cb) {
            _app_cb(_user_data, server, token, ssid, psk, NULL);
        }
    }
}

static void do_disconnect_action(void)
{
    nimble_client_disconnect();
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

    aciga_gatt_tls_init();

    return 0;
}

int nimble_server_gap_event(struct ble_gap_event *event, void *arg)
{
    switch (event->type) {
    case BLE_GAP_EVENT_LINK_ESTAB:
        /* 新连接建立或连接尝试失败 */
        hal_log_info("BLE_GAP_EVENT_LINK_ESTAB: %s; status=%d",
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
            nimble_client_disconnect();
            return 0;
        }
        return 0;
    case BLE_GAP_EVENT_DISCONNECT:
        hal_log_info("BLE_GAP_EVENT_DISCONNECT; reason=%d", event->disconnect.reason);
        // do_disconnect_action();
        /* 重置GATT TLS连接句柄 */
        ble_gatt_tls_reset_connection();
        
        /* 服务器连接断开，重新开始广播 */
        start_advertise();
        return 0;

    case BLE_GAP_EVENT_CONN_UPDATE:
        /* 连接参数更新 */
        hal_log_info("BLE_GAP_EVENT_CONN_UPDATE; status=%d", event->conn_update.status);
        return 0;

    case BLE_GAP_EVENT_ADV_COMPLETE:
        hal_log_info("BLE_GAP_EVENT_ADV_COMPLETE; reason=%d", event->adv_complete.reason);
        return 0;

    case BLE_GAP_EVENT_SUBSCRIBE:
        hal_log_info("BLE_GAP_EVENT_SUBSCRIBE; conn_handle=%d attr_handle=%d "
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
        hal_log_info("BLE_GAP_EVENT_MTU; conn_handle=%d cid=%d mtu=%d\n",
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
        aciga_gatt_tls_connect(event->mtu.conn_handle, &ctx);
        last_handshake_time = esp_timer_get_time();
        handshake_succeed = false;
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
