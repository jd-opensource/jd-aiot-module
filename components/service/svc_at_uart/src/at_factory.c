#include "at_factory.h"

#include <string.h>
#include <stdio.h>

#include "joyinside_log.h"
#include "esp_app_desc.h"

#include "app_event.h"
#include "wifi_manager.h"
#include "drv_at_uart.h"

static const char *TAG = "at_factory";

/* Factory command ids (on-wire contract fixed by the production tooling; only
   the names are re-styled). REQ = tool -> us, RSP = us -> tool (high bit set). */
#define AT_CMD_FACTORY_TEST_START            0x0F01
#define AT_CMD_FACTORY_TEST_START_RSP        0x8F01
#define AT_CMD_FACTORY_WRITE_WIFI            0x0F02
#define AT_CMD_FACTORY_WRITE_WIFI_RSP        0x8F02
#define AT_CMD_FACTORY_READ_VERSION          0x0F03
#define AT_CMD_FACTORY_READ_VERSION_RSP      0x8F03
#define AT_CMD_FACTORY_READ_WIFI_STATUS      0x0F04
#define AT_CMD_FACTORY_READ_WIFI_STATUS_RSP  0x8F04
#define AT_CMD_FACTORY_RAPID_TEST            0x0F05
#define AT_CMD_FACTORY_RAPID_TEST_RSP        0x8F05
#define AT_CMD_FACTORY_AUDIO_TEST            0x0F06
#define AT_CMD_FACTORY_AUDIO_TEST_RSP        0x8F06
#define AT_CMD_FACTORY_PLAY_PROMPT           0x0F07
#define AT_CMD_FACTORY_PLAY_PROMPT_RSP       0x8F07
#define AT_CMD_FACTORY_SET_DIALOGUE_MODE     0x0F08
#define AT_CMD_FACTORY_SET_DIALOGUE_MODE_RSP 0x8F08
#define AT_CMD_US673_PASSTHROUGH             0x0F0B   /* no response: enters the raw bridge */

#define FACTORY_STATUS_OK    0x00
#define FACTORY_STATUS_FAIL  0x01

#define FACTORY_SSID_MAX     31
#define FACTORY_PASSWORD_MAX 63

/* Wi-Fi status byte reported by 0x0F04 (wire values fixed by the tooling). The
   fine-grained password-error / ssid-not-exist states of the legacy firmware are
   not distinguishable through wifi_manager events, so only 0..3 are produced. */
typedef enum {
    FACTORY_WIFI_CONNECTED = 0,
    FACTORY_WIFI_DISCONNECTED,
    FACTORY_WIFI_CONNECTING,
    FACTORY_WIFI_CONNECT_FAILED,
    FACTORY_WIFI_PASSWORD_ERROR,
    FACTORY_WIFI_SSID_NOT_EXIST,
} factory_wifi_status_t;

/* idx-addressed factory prompt files (production tooling convention). */
static const char *const PROMPT_FILES[] = {
    "I_comeon",             /* 0  */
    "I_comeon_wakeup",      /* 1  */
    "I_here1",              /* 2  */
    "I_here2",              /* 3  */
    "bye",                  /* 4  */
    "config_connecting",    /* 5  */
    "net_connect_success",  /* 6  */
    "please_config",        /* 7  */
    "please_connect",       /* 8  */
    "reset",                /* 9  */
    "s",                    /* 10 */
    "voice_close",          /* 11 */
    "voice_exit",           /* 12 */
    "wifi_connect_failed",  /* 13 */
    "wifi_connecting",      /* 14 */
};

static svc_at_uart_factory_ops_t s_ops;
static void                     *s_ops_ctx;
static volatile factory_wifi_status_t s_wifi_status = FACTORY_WIFI_DISCONNECTED;
static bool s_wifi_taken_over;   /* wifi_manager init + event cb claimed once */

void at_factory_set_ops(const svc_at_uart_factory_ops_t *ops, void *ctx)
{
    if (ops) {
        s_ops = *ops;
    } else {
        memset(&s_ops, 0, sizeof(s_ops));
    }
    s_ops_ctx = ctx;
}

/* Runs on the esp_event task; the aligned 4-byte enum store is atomic on xtensa. */
static void factory_wifi_event(wifi_manager_event_t evt, void *ctx)
{
    (void)ctx;
    switch (evt) {
        case WIFI_MGR_EVT_CONNECTING:   s_wifi_status = FACTORY_WIFI_CONNECTING;    break;
        case WIFI_MGR_EVT_CONNECTED:
        case WIFI_MGR_EVT_GOT_IP:       s_wifi_status = FACTORY_WIFI_CONNECTED;     break;
        case WIFI_MGR_EVT_DISCONNECTED: s_wifi_status = FACTORY_WIFI_DISCONNECTED;  break;
        case WIFI_MGR_EVT_FAILED:       s_wifi_status = FACTORY_WIFI_CONNECT_FAILED; break;
        default: break;
    }
}

/* Production-line takeover: stop BLE provisioning and claim wifi_manager's event
   callback for factory status. Clobbers svc_wifi's callback by design — factory
   test is an exclusive mode. Idempotent: init happens once. */
static bool factory_wifi_takeover(void)
{
    app_event_post(APP_EVT_BLE_STOP);
    if (s_wifi_taken_over) {
        return true;
    }
    if (wifi_manager_init() != JOYINSIDE_OK) {
        joyinside_log_err(TAG, "Factory Wi-Fi init failed");
        return false;
    }
    wifi_manager_set_event_cb(factory_wifi_event, NULL);
    s_wifi_taken_over = true;
    return true;
}

static void handle_test_start(const uint8_t *payload, uint16_t len)
{
    (void)payload;
    (void)len;
    uint8_t rsp = factory_wifi_takeover() ? FACTORY_STATUS_OK : FACTORY_STATUS_FAIL;
    drv_at_uart_raw_send(AT_CMD_FACTORY_TEST_START_RSP, &rsp, 1);
}

static void handle_write_wifi(const uint8_t *payload, uint16_t len)
{
    uint8_t rsp = FACTORY_STATUS_OK;
    char ssid[FACTORY_SSID_MAX + 1] = {0};
    char password[FACTORY_PASSWORD_MAX + 1] = {0};

    if (!payload || len < 2) {
        rsp = FACTORY_STATUS_FAIL;
        goto out;
    }
    uint8_t ssid_len = payload[0];
    if (ssid_len == 0 || ssid_len > FACTORY_SSID_MAX || len < (uint16_t)(1 + ssid_len + 1)) {
        joyinside_log_err(TAG, "Invalid SSID length: %u", (unsigned)ssid_len);
        rsp = FACTORY_STATUS_FAIL;
        goto out;
    }
    uint8_t password_len = payload[1 + ssid_len];
    if (password_len > FACTORY_PASSWORD_MAX || len < (uint16_t)(1 + ssid_len + 1 + password_len)) {
        joyinside_log_err(TAG, "Invalid password length: %u", (unsigned)password_len);
        rsp = FACTORY_STATUS_FAIL;
        goto out;
    }
    memcpy(ssid, &payload[1], ssid_len);
    memcpy(password, &payload[1 + ssid_len + 1], password_len);

    if (!factory_wifi_takeover()) {
        rsp = FACTORY_STATUS_FAIL;
        goto out;
    }
    wifi_manager_disconnect();
    if (wifi_manager_connect(ssid, password_len ? password : NULL) != JOYINSIDE_OK) {
        joyinside_log_err(TAG, "Factory Wi-Fi connect failed");
        rsp = FACTORY_STATUS_FAIL;
    }

out:
    drv_at_uart_raw_send(AT_CMD_FACTORY_WRITE_WIFI_RSP, &rsp, 1);
}

static void handle_read_version(const uint8_t *payload, uint16_t len)
{
    (void)payload;
    (void)len;
    const esp_app_desc_t *desc = esp_app_get_description();
    const char *ver = desc ? desc->version : "";
    drv_at_uart_raw_send(AT_CMD_FACTORY_READ_VERSION_RSP, (const uint8_t *)ver, (uint16_t)strlen(ver));
}

static void handle_read_wifi_status(const uint8_t *payload, uint16_t len)
{
    (void)payload;
    (void)len;
    uint8_t st = (uint8_t)s_wifi_status;
    drv_at_uart_raw_send(AT_CMD_FACTORY_READ_WIFI_STATUS_RSP, &st, 1);
}

static void handle_rapid_test(const uint8_t *payload, uint16_t len)
{
    int8_t rssi = 0;
    if (payload && len > 0) {
        char ssid[FACTORY_SSID_MAX + 2] = {0};
        uint16_t n = len < FACTORY_SSID_MAX + 1 ? len : FACTORY_SSID_MAX + 1;
        memcpy(ssid, payload, n);
        if (factory_wifi_takeover()) {
            int r = wifi_scan_target(ssid);
            if (r == -127) {   /* not found */
                r = 0;
            }
            rssi = (int8_t)r;
        }
    }
    uint8_t out = (uint8_t)rssi;
    drv_at_uart_raw_send(AT_CMD_FACTORY_RAPID_TEST_RSP, &out, 1);
}

static void handle_audio_test(const uint8_t *payload, uint16_t len)
{
    uint8_t mode = (payload && len >= 1) ? payload[0] : 0;
    if (mode > 3 || !s_ops.factory_audio) {
        uint8_t rsp = FACTORY_STATUS_FAIL;
        joyinside_log_err(TAG, "Invalid/unhandled factory audio mode: %u", (unsigned)mode);
        drv_at_uart_raw_send(AT_CMD_FACTORY_AUDIO_TEST_RSP, &rsp, 1);
        return;
    }
    /* Answer OK first: mode 0 power-cycles US673 (~1 s block) inside the op, so
       respond before running it to avoid a tool-side RSP timeout. */
    uint8_t rsp = FACTORY_STATUS_OK;
    drv_at_uart_raw_send(AT_CMD_FACTORY_AUDIO_TEST_RSP, &rsp, 1);
    s_ops.factory_audio((int)mode, s_ops_ctx);
}

static void handle_play_prompt(const uint8_t *payload, uint16_t len)
{
    const int prompt_num = sizeof(PROMPT_FILES) / sizeof(PROMPT_FILES[0]);
    int idx = (payload && len >= 1) ? payload[0] : -1;
    uint8_t rsp = FACTORY_STATUS_OK;
    if (idx < 0 || idx >= prompt_num || !s_ops.play_prompt) {
        joyinside_log_err(TAG, "Invalid prompt idx: %d (valid 0~%d)", idx, prompt_num - 1);
        rsp = FACTORY_STATUS_FAIL;
    } else {
        char uri[64];
        snprintf(uri, sizeof(uri), "%s.mp3", PROMPT_FILES[idx]);
        if (s_ops.play_prompt(uri, s_ops_ctx) != 0) {
            joyinside_log_err(TAG, "Factory play prompt failed: %s", uri);
            rsp = FACTORY_STATUS_FAIL;
        }
    }
    drv_at_uart_raw_send(AT_CMD_FACTORY_PLAY_PROMPT_RSP, &rsp, 1);
}

static void handle_passthrough(const uint8_t *payload, uint16_t len)
{
    (void)payload;
    (void)len;
    /* No AT response: entering the bridge silences logs and the byte stream
       becomes raw CIAS; an AT frame here would corrupt the tool's parser. */
    if (s_ops.us673_passthrough) {
        s_ops.us673_passthrough(s_ops_ctx);
    }
}

static void handle_set_dialogue_mode(const uint8_t *payload, uint16_t len)
{
    uint8_t rsp = FACTORY_STATUS_OK;
    /* Missing payload -> 0xFF sentinel (falls into the >1 FAIL branch). Unlike
       handle_audio_test (which defaults missing to 0/"off" — a legal mode),
       a missing dialogue-mode byte must NOT silently read as 0 (single-turn):
       it would flip a live session's duplex without the tool's intent. */
    uint8_t mode = (payload && len >= 1) ? payload[0] : 0xFF;
    if (mode > 1 || !s_ops.set_dialogue_mode) {
        joyinside_log_err(TAG, "Invalid/unhandled dialogue mode: %u (expect 0=single/1=multi)",
                 (unsigned)mode);
        rsp = FACTORY_STATUS_FAIL;
    } else {
        s_ops.set_dialogue_mode((int)mode, s_ops_ctx);
    }
    drv_at_uart_raw_send(AT_CMD_FACTORY_SET_DIALOGUE_MODE_RSP, &rsp, 1);
}

typedef void (*at_factory_fn_t)(const uint8_t *payload, uint16_t len);

typedef struct {
    uint16_t        req_id;
    at_factory_fn_t handler;
} at_factory_entry_t;

static const at_factory_entry_t s_factory_table[] = {
    {AT_CMD_FACTORY_TEST_START,        handle_test_start       },
    {AT_CMD_FACTORY_WRITE_WIFI,        handle_write_wifi       },
    {AT_CMD_FACTORY_READ_VERSION,      handle_read_version     },
    {AT_CMD_FACTORY_READ_WIFI_STATUS,  handle_read_wifi_status },
    {AT_CMD_FACTORY_RAPID_TEST,        handle_rapid_test       },
    {AT_CMD_FACTORY_AUDIO_TEST,        handle_audio_test       },
    {AT_CMD_FACTORY_PLAY_PROMPT,       handle_play_prompt      },
    {AT_CMD_FACTORY_SET_DIALOGUE_MODE, handle_set_dialogue_mode},
    {AT_CMD_US673_PASSTHROUGH,         handle_passthrough      },
};

void at_factory_dispatch(uint16_t action_id, const uint8_t *payload, uint16_t len)
{
    for (size_t i = 0; i < sizeof(s_factory_table) / sizeof(s_factory_table[0]); i++) {
        if (s_factory_table[i].req_id == action_id) {
            s_factory_table[i].handler(payload, len);
            return;
        }
    }
    joyinside_log_warn(TAG, "Unhandled factory cmd 0x%04X (len=%u)", action_id, (unsigned)len);
}
