#include "iot_xmodem_ota.h"

#include <string.h>

#include "joyinside_log.h"

#include "app_mem.h"
#include "svc_dev_info.h"
#include "svc_at_uart.h"
#include "drv_at_uart.h"
#include "xmodem.h"          /* joyinside_calculate_file_crc32 */

#include "iot_ota.h"         /* xiot_ota_param_t, iot_ota_state_report, OTA_STATE_* */
#include "iot_spec.h"        /* iot_spec_arm_notify_all */
#include "ota.h"             /* OTA_STATE_* codes */

static const char *TAG = "iot_xmodem_ota";

/* True across the whole logical MCU OTA (WRITE_OTA_START sent -> transfer done /
   declined). The transfer is async and outlives the triggering action, so this
   guards a second OTA (or a staged-file delete) from disrupting it. Touched from
   the xcp worker (set), the RX task (cleared on response/transfer-done) and the
   host handler; a volatile bool suffices — only the xcp worker sets it, and it is
   the single thread that starts an OTA, so its check-then-set is race-free. */
static volatile bool s_running;

bool iot_xmodem_ota_is_running(void)
{
    return s_running;
}

/* AT control-plane OTA command ids (module <-> external MCU host). On-wire
   contract fixed by the host firmware; only the names are re-styled. */
#define AT_CMD_WRITE_OTA_START      0x0801   /* us -> host: update ready */
#define AT_CMD_WRITE_OTA_START_RSP  0x8801
#define AT_CMD_READ_OTA_START       0x0802   /* host -> us: request the image */
#define AT_CMD_READ_OTA_START_RSP   0x8802

#define READ_OTA_START_SUCCESS      0x01
#define READ_OTA_START_FAIL         0x00

#define WRITE_OTA_START_RSP_TIMEOUT_MS  400

/* Big-endian pack (wire byte order matches the reference / the AT command set). */
#define PUT_U32_BE(buf, off, val)                          \
    do {                                                   \
        (buf)[(off)++] = (uint8_t)(((val) >> 24) & 0xFF);  \
        (buf)[(off)++] = (uint8_t)(((val) >> 16) & 0xFF);  \
        (buf)[(off)++] = (uint8_t)(((val) >> 8) & 0xFF);   \
        (buf)[(off)++] = (uint8_t)((val) & 0xFF);          \
    } while (0)

/* ── us -> host: announce an available MCU firmware (WRITE_OTA_START) ──────── */

static void write_ota_start_rsp(const uint8_t *payload, uint16_t len, void *user_data)
{
    (void)len;
    /* drv_at_uart guarantees exactly one call: payload==NULL means the host did
       not ack within the timeout. Either way we own user_data and free it. The
       real transfer is not started here — it begins when the host sends
       READ_OTA_START (the reference likewise only logs this ack). */
    if (payload == NULL) {
        joyinside_log_warn(TAG, "WRITE_OTA_START: host ack timeout");
        s_running = false;
    } else if (payload[0] == 0) {
        joyinside_log_info(TAG, "WRITE_OTA_START: host accepted");
        /* Keep s_running set: the host will request the image (READ_OTA_START). */
    } else {
        joyinside_log_warn(TAG, "WRITE_OTA_START: host busy (0x%02X)", payload[0]);
        s_running = false;
    }
    app_mem_free(user_data);
}

int iot_xmodem_ota_start_at_protocol(void *user_data)
{
    if (user_data == NULL) {
        joyinside_log_err(TAG, "start_at_protocol: NULL param");
        return -1;
    }
    xiot_ota_param_t *param = (xiot_ota_param_t *)user_data;

    uint8_t payload[128] = {0};
    uint16_t off = 0;
    PUT_U32_BE(payload, off, param->fireware_size);
    uint8_t ver_len = (uint8_t)strnlen(param->version, IOT_OTA_VERSION_MAX_LEN);
    payload[off++] = ver_len;
    memcpy(&payload[off], param->version, ver_len);
    off += ver_len;
    PUT_U32_BE(payload, off, param->crc32);
    memcpy(&payload[off], param->md5, IOT_OTA_MD5_MAX_LEN);
    off += IOT_OTA_MD5_MAX_LEN;

    s_running = true;
    if (!drv_at_uart_send(AT_CMD_WRITE_OTA_START, AT_CMD_WRITE_OTA_START_RSP,
                          payload, off, WRITE_OTA_START_RSP_TIMEOUT_MS,
                          write_ota_start_rsp, param)) {
        /* Not enqueued -> the response callback will never run, so release the
           param here (ownership was transferred to this call) and clear the flag. */
        joyinside_log_err(TAG, "WRITE_OTA_START enqueue failed");
        s_running = false;
        app_mem_free(param);
        return -1;
    }
    return 0;
}

/* ── host -> us: serve the image over XMODEM (READ_OTA_START) ──────────────── */

/* Terminal failure while answering READ_OTA_START: tell the host the start
   failed, report the OTA failure to the cloud (so it does not hang pending), and
   clear the in-progress flag. */
static void read_ota_fail(void)
{
    uint8_t fail = READ_OTA_START_FAIL;
    drv_at_uart_raw_send(AT_CMD_READ_OTA_START_RSP, &fail, 1);
    iot_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_WRITE_FLASH_FAILED, 0);
    s_running = false;
}

static void on_read_ota_start(uint16_t action_id, const uint8_t *payload, uint16_t len, void *ctx)
{
    (void)action_id;
    (void)ctx;
    if (payload && len >= 1) {
        joyinside_log_info(TAG, "READ_OTA_START: host requested (ver_len=%u)", (unsigned)payload[0]);
    }

    xiot_ota_param_t *param = (xiot_ota_param_t *)app_mem_calloc_psram(1, sizeof(*param));
    if (!param) {
        joyinside_log_err(TAG, "READ_OTA_START: OOM");
        read_ota_fail();
        return;
    }

    if (dev_info_get(KV_MCU_OTA_PARAMS, (char *)param, sizeof(*param)) != ESP_OK) {
        joyinside_log_err(TAG, "READ_OTA_START: no stored MCU OTA params");
        read_ota_fail();
        app_mem_free(param);
        return;
    }
    if (joyinside_calculate_file_crc32(param->fireware_path, param->fireware_size, &param->crc32) != 0) {
        joyinside_log_err(TAG, "READ_OTA_START: crc32 of %s failed", param->fireware_path);
        read_ota_fail();
        app_mem_free(param);
        return;
    }

    /* Open the transmitter first (the only fallible step) while still in AT mode,
       so the start-response reflects it and can still be sent. */
    if (drv_at_uart_xmodem_prepare(param->fireware_path, param->fireware_size) != ESP_OK) {
        joyinside_log_err(TAG, "READ_OTA_START: xmodem prepare failed");
        read_ota_fail();
        app_mem_free(param);
        return;
    }

    /* Build and send the success response, then commit (which drains this frame
       to the wire before the transfer's first byte). */
    uint8_t rsp[128] = {0};
    uint16_t off = 0;
    rsp[off++] = READ_OTA_START_SUCCESS;
    PUT_U32_BE(rsp, off, param->fireware_size);
    uint8_t ver_len = (uint8_t)strnlen(param->version, IOT_OTA_VERSION_MAX_LEN);
    rsp[off++] = ver_len;
    memcpy(&rsp[off], param->version, ver_len);
    off += ver_len;
    PUT_U32_BE(rsp, off, param->crc32);
    memcpy(&rsp[off], param->md5, IOT_OTA_MD5_MAX_LEN);
    off += IOT_OTA_MD5_MAX_LEN;

    joyinside_log_info(TAG, "READ_OTA_START: serving %s (%u bytes, crc32=0x%08X)",
             param->fireware_path, (unsigned)param->fireware_size, (unsigned)param->crc32);
    if (!drv_at_uart_raw_send(AT_CMD_READ_OTA_START_RSP, rsp, off)) {
        joyinside_log_err(TAG, "READ_OTA_START: send response failed; aborting");
        drv_at_uart_xmodem_abort();
        read_ota_fail();
        app_mem_free(param);
        return;
    }
    drv_at_uart_xmodem_commit();
    app_mem_free(param);
}

/* ── transfer completion -> report to cloud ───────────────────────────────── */

static void on_xmodem_done(bool success, void *ctx)
{
    (void)ctx;
    s_running = false;
    joyinside_log_info(TAG, "XMODEM OTA %s", success ? "success" : "failed");
    if (success) {
        iot_ota_state_report(NULL, OTA_STATE_SUCCESS, 0, 100);
    } else {
        iot_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_WRITE_FLASH_FAILED, 0);
    }
    /* Re-poll the host's full property set shortly after (the reference delays
       ~10s then re-arms notify-all; the one-shot timer does the same without
       blocking the RX task). */
    iot_spec_arm_notify_all(10);
}

void iot_xmodem_ota_init(void)
{
    svc_at_uart_set_ota_handler(on_read_ota_start, NULL);
    drv_at_uart_set_xmodem_done_cb(on_xmodem_done, NULL);
}
