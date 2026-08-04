/* BLE */
#include "esp_nimble_hci.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_system.h"

/* GATT client headers */
#include "joyinside_log.h"
#include "nimble_gatt_tls.h"
#include "nimble_app.h"
#include "mbedtls/sha256.h"
#include "jd_gatt_tls.h"

static const char *TAG = "nimble";

/* ========== Globals and data structures ========== */



/* BLE store config init */
void ble_store_config_init(void);

/* Server globals */

static uint8_t _b_running = 0;

static uint8_t _svc_dat[24];
static uint8_t _dev_mac[6];

/* GAP event handler declaration */
static uint8_t own_addr_type = 0;

/* ========== Server implementation ========== */

/**
 * @brief  Build the BLE advertising service-data payload.
 * @return Payload length
 */
static int svc_dat_set(uint8_t *svc_dat, uint32_t pid, const char *did, const uint8_t *mac, uint16_t model_id)
{
    int svc_len = 0;

    // uuid
    svc_dat[svc_len ++] = 0x70;
    svc_dat[svc_len ++] = 0xFE;

    // flag
    svc_dat[svc_len ++] = 0x04;
    if (did) {
        svc_dat[svc_len ++] = 0x00;
    } else {
        svc_dat[svc_len ++] = 0x02;
    }

    // pid
    svc_dat[svc_len ++] = (pid >> 24) & 0xFF;
    svc_dat[svc_len ++] = (pid >> 16) & 0xFF;
    svc_dat[svc_len ++] = (pid >> 8) & 0xFF;
    svc_dat[svc_len ++] = pid & 0xFF;

    // did
    if (did) {
        size_t dlen = strlen(did);
        if (dlen > 8) {
            dlen = 8;   /* field is fixed at 8 bytes; truncate */
        }
        memcpy(svc_dat + svc_len, did, dlen);
        if (dlen < 8) {
            memset(svc_dat + svc_len + dlen, 0, 8 - dlen);
        }
    } else {
        memset(svc_dat + svc_len, 0, 8);
    }
    svc_len += 8;

    // mac
    uint8_t reversed_mac[6];
    for (int i = 0; i < 6; i++) {
        reversed_mac[i] = mac[5 - i];
    }
    // mac
    memcpy(svc_dat + svc_len, reversed_mac, 6);
    svc_len += 6;

    svc_dat[svc_len++] = (model_id >> 8) & 0xFF;
    svc_dat[svc_len++] = (model_id) & 0xFF;

    return svc_len;
}

/**
 * @brief  Start BLE advertising (general discoverable, undirected connectable).
 */
void start_advertise(void)
{
    struct ble_gap_adv_params adv_params = {0x00};
    struct ble_hs_adv_fields fields = {0x00};

    const char *name;
    int rc;

    memset(&fields, 0, sizeof fields);

    fields.svc_data_uuid16 = _svc_dat;
    fields.svc_data_uuid16_len = sizeof(_svc_dat);

    rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) {
        joyinside_log_err(TAG, "ble_gap_adv_set_fields Failed; rc=%d", rc);
        return;
    }

    memset(&fields, 0, sizeof(fields));
    name = ble_svc_gap_device_name();
    fields.name = (uint8_t *)name;
    fields.name_len = strlen(name);
    fields.name_is_complete = 1;

    rc = ble_gap_adv_rsp_set_fields(&fields);
    if (rc != 0) {
        joyinside_log_err(TAG, "ble_gap_adv_rsp_set_fields Failed; rc=%d", rc);
        return;
    }

    /* Start advertising */
    adv_params.conn_mode = BLE_GAP_CONN_MODE_UND;
    adv_params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    adv_params.itvl_min = 160;
    adv_params.itvl_max = 160;
    rc = ble_gap_adv_start(own_addr_type, NULL, BLE_HS_FOREVER,
                           &adv_params, nimble_server_gap_event, NULL);
    if (rc != 0) {
        joyinside_log_err(TAG, "ble_gap_adv_start Failed; rc=%d", rc);
        return;
    }

    joyinside_log_info(TAG, "ble_gap_adv_start success");
}

/* ========== Init and control ========== */

/**
 * @brief  NimBLE sync callback: called once the host has synced.
 */
static void nimble_on_sync(void)
{
    int rc;

    rc = ble_hs_util_ensure_addr(0);
    if (rc != 0) {
        joyinside_log_err(TAG, "ble_hs_util_ensure_addr failed: %d", rc);
        return;
    }

    /* Resolve address type used for advertising (no privacy). */
    rc = ble_hs_id_infer_auto(0, &own_addr_type);
    if (rc != 0) {
        joyinside_log_err(TAG, "ble_hs_id_infer_auto failed; rc=%d", rc);
        return;
    }

    #define GATT_REMOTE_MTU_MAX             247                     // Preferred remote GATT MTU size
    ble_att_set_preferred_mtu(GATT_REMOTE_MTU_MAX);

   
    /* Start server advertising and client scan. */
    start_advertise();
}

/**
 * @brief  NimBLE host FreeRTOS task.
 */
static void nimble_host_task(void *param)
{
    joyinside_log_info(TAG, "NimBLE host start");
    /* Returns only when nimble_port_stop() is called. */
    nimble_port_run();

    joyinside_log_info(TAG, "NimBLE host stop");
    nimble_port_freertos_deinit();
}

/* ========== Public API ========== */

/* GATT TLS service init declaration */
/**
 * @brief  Start NimBLE (BLE server + client).
 */
void nimble_app_start(const char *name, const char *did, const uint8_t *mac, uint32_t pid, uint16_t model_id)
{
    if (_b_running) {
        joyinside_log_info(TAG, "NimBLE is running!");
        return;
    }
    _b_running = 1;

    joyinside_log_debug(TAG, "nimble_app_start start: %u.", _b_running);

    /* Init the NimBLE port. */
    nimble_port_init();
    joyinside_log_info(TAG, "NimBLE 3 running: %u", _b_running);
    /* Configure the NimBLE host. */
    ble_hs_cfg.sync_cb = nimble_on_sync;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;

    /* Init GAP and GATT services. */
    ble_svc_gap_init();
    ble_svc_gatt_init();

    /* Init the GATT TLS service. */
    int rc = gatt_tls_srv_init();
    if (rc != 0) {
        joyinside_log_err(TAG, "gatt_tls_srv_init failed: %d", rc);
        return;
    }
    joyinside_log_info(TAG, "NimBLE  1 running: %u", _b_running);
    /* Build service data and store the device MAC. */
    svc_dat_set(_svc_dat, pid, did, mac, model_id);
    memcpy(_dev_mac, mac, 6);
    joyinside_log_info(TAG, "NimBLE 2 running: %u", _b_running);

    /* Set the default device name. */
    rc = ble_svc_gap_device_name_set(name);
    if (rc != 0) {
        joyinside_log_err(TAG, "ble_svc_gap_device_name_set failed: %d", rc);
        return;
    }

    /* Init the BLE store config. */
    ble_store_config_init();

    /* Start the NimBLE host task. */
    nimble_port_freertos_init(nimble_host_task);

    joyinside_log_info(TAG, "NimBLE has completed startup");

    joyinside_log_info(TAG, "NimBLE app_start running: %u", _b_running);
}

/**
 * @brief  Stop the NimBLE application.
 */
/* Heap-trace helper: logs free and minimum free heap. */
static void print_mem(const char *msg)
{
    joyinside_log_info(TAG, "[mem] %s: free heap=%u, min=%u", msg,
                       (unsigned)esp_get_free_heap_size(),
                       (unsigned)esp_get_minimum_free_heap_size());
}
void nimble_app_stop(void)
{
    print_mem("app stop start");
    joyinside_log_debug(TAG, "nimble_app_stop start.");
    if ( !_b_running ) {
        joyinside_log_info(TAG, "NimBLE is not running: %u", _b_running);
        return;
    }
    joyinside_log_info(TAG, "NimBLE running: %u", _b_running);
    _b_running = 0;
    joyinside_log_info(TAG, "NimBLE running: %u", _b_running);

    nimble_adv_stop();

    // Log heap before stopping
    size_t heap_before = esp_get_free_heap_size();
    joyinside_log_info(TAG, "stop nimble_app, heap_before_stop=%u", (unsigned)heap_before);

    /* Stop the NimBLE port. */
    nimble_port_stop();
    nimble_port_deinit();
    // Log heap after stop and diff
    size_t heap_after = esp_get_free_heap_size();
    int heap_diff = (int)heap_after - (int)heap_before;
    joyinside_log_info(TAG, "nimble_app stopped, heap_after_stop=%u, diff=%d", (unsigned)heap_after, heap_diff);

    print_mem("app stop end");
}

/**
 * @brief  Get the device MAC address.
 * @return 6-byte MAC, or NULL if unset.
 */
const uint8_t* nimble_app_get_mac_address(void)
{
    return _dev_mac;
}

void nimble_adv_start(void)
{
    joyinside_log_info(TAG, "NimBLE adv start running: %u", _b_running);
    start_advertise();
}

void nimble_adv_stop(void)
{
    joyinside_log_info(TAG, "NimBLE adv stop running: %u", _b_running);
    ble_gap_adv_stop();
}