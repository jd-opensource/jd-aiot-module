#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <sys/time.h>
#include "esp_system.h"
#include "dev_info.h"
#include "joyinside_log.h"
#include "uart_factory.h"
#include "wifi_manager.h"
#include "object_model.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_event.h"

#include "version.h"
#include "uart_handler.h"
#include "protocol.h"
#include "cias_uart_codec.h"

typedef enum {
    FACTORY_WIFI_CONNECTED = 0,
    FACTORY_WIFI_DISCONNECTED,
    FACTORY_WIFI_CONNECTING,
    FACTORY_WIFI_CONNECT_FAILED,
    FACTORY_WIFI_PASSWORD_ERROR,
    FACTORY_WIFI_SSID_NOT_EXIST,
} factory_wifi_status_t;

#define UART_FACTORY_INIT           0
#define UART_FACTORY_DEINIT         1
static uint8_t g_uart_factory_initialize = UART_FACTORY_DEINIT;

static factory_wifi_status_t g_factory_wifi_status = FACTORY_WIFI_DISCONNECTED;

static char ssid[32] = {0};
static char password[64] = {0};

static void uart_factory_initialize_rsp(int status);
static void uart_factory_write_wifi_info_rsp(int status);
static void uart_factory_read_version_rsp(void);
static void uart_factory_read_wifi_status_rsp(void);
static void uart_factory_rapid_test_cmd_rsp(int rssi);


extern void ble_stop();

static void uart_factory_wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    joyinside_log_debug("uart_factory_wifi_event_handler process.");
    switch (event_id) {
        case WIFI_EVENT_STA_START:
            //joyinside_log_debug("WIFI_EVENT_STA_START");
            break;
            
        case WIFI_EVENT_STA_CONNECTED:
            g_factory_wifi_status = FACTORY_WIFI_CONNECTED;
            break;
            
        case WIFI_EVENT_STA_DISCONNECTED:
            g_factory_wifi_status = FACTORY_WIFI_DISCONNECTED;
            break;
        case WIFI_EVENT_SCAN_DONE:
            {
                uint16_t ap_num = 0;
                esp_wifi_scan_get_ap_num(&ap_num);
                if (ap_num == 0) {
                    g_factory_wifi_status = FACTORY_WIFI_SSID_NOT_EXIST;
                } else {
                    g_factory_wifi_status = FACTORY_WIFI_CONNECTING;
                    esp_err_t err = wifi_manager_connect(ssid, password);
                    if (err != ESP_OK) {
                        joyinside_log_err("wifi_manager_connect Failed");
                    }
                }
            }
            break;
            
        default:
            break;
    }
    return;
}

void uart_factory_initialize(uint8_t *payload, uint16_t payload_len, void *user_data)
{
    if (g_uart_factory_initialize == UART_FACTORY_DEINIT) {
        ble_stop();
        wifi_manager_init();
        wifi_manager_stop();
        esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &uart_factory_wifi_event_handler, user_data);
        int ret = esp_wifi_start();
        
        if (ret == ESP_OK ) {
            uart_factory_initialize_rsp(0);
            return;
        } else {
            joyinside_log_err("esp_wifi_start error: %d", ret);
        }
    }
    uart_factory_initialize_rsp(1);
}

void uart_factory_wifi_info(uint8_t *payload, uint16_t payload_len, void *user_data)
{
    if (payload == NULL || payload_len < 2) {
        joyinside_log_err("Invalid WiFi info payload");
        uart_factory_write_wifi_info_rsp(1);
        return;
    }
    ble_stop();
    wifi_manager_init();
    
    uint8_t ssid_len = payload[0];
    if (ssid_len == 0 || ssid_len > 31 || payload_len < (1 + ssid_len + 1)) {
        joyinside_log_err("Invalid SSID length: %d", ssid_len);
        uart_factory_write_wifi_info_rsp(1);
        return;
    }
    
    uint8_t password_len = payload[1 + ssid_len];
    if (payload_len < (1 + ssid_len + 1 + password_len) || password_len > 63) {
        joyinside_log_err("Invalid password length: %d", password_len);
        uart_factory_write_wifi_info_rsp(1);
        return;
    }
    
    // 清空全局变量
    memset(ssid, 0, sizeof(ssid));
    memset(password, 0, sizeof(password));
    
    // 复制SSID
    memcpy(ssid, &payload[1], ssid_len);
    ssid[ssid_len] = '\0';  // 确保字符串结尾
    
    // 复制密码
    memcpy(password, &payload[1 + ssid_len + 1], password_len);
    password[password_len] = '\0';  // 确保字符串结尾
    
    joyinside_log_info("Parsed WiFi info - SSID: %s, Password length: %d", ssid, password_len);
    wifi_manager_disconnect();
    // esp_err_t err = wifi_manager_start_scan(ssid);
    joyinside_err_t err = wifi_manager_connect(ssid, password);
    if (err != JOYINSIDE_ERR_OK) {
        joyinside_log_err("wifi_manager_start_scan Failed!");
        uart_factory_write_wifi_info_rsp(1);
        return;
    }
    
    uart_factory_write_wifi_info_rsp(0);
}

void uart_read_version(uint8_t *payload, uint16_t payload_len, void *user_data)
{
    uart_factory_read_version_rsp();
}

void uart_read_wifi_status(uint8_t *payload, uint16_t payload_len, void *user_data)
{
    uart_factory_read_wifi_status_rsp();
}

static void uart_factory_initialize_rsp(int status)
{
    uint8_t payload[1] = {0};
    if (status != 0) {
        payload[0] = 0x01;
    } else {
        payload[0] = 0x00;
    }
    uart_protocol_raw_send(PROTOCOL_CMD_FACTORY_TEST_START_RSP, payload, sizeof(payload));
}

static void uart_factory_write_wifi_info_rsp(int status)
{
    uint8_t payload[1] = {0};
    if (status != 0) {
        payload[0] = 0x01;
    } else {
        payload[0] = 0x00;
    }
    uart_protocol_raw_send(PROTOCOL_CMD_FACTORY_WRITE_WIFI_INFO_RSP, payload, sizeof(payload));
}

static void uart_factory_read_version_rsp(void)
{
    uint8_t *version = (uint8_t *)FIRM_VERSION;
    size_t version_len = strlen(FIRM_VERSION);

    uart_protocol_raw_send(PROTOCOL_CMD_FACTORY_READ_VERSION_RSP, version, version_len);
}

static void uart_factory_read_wifi_status_rsp(void)
{
    uint8_t payload[1] = {0x00};
    payload[0] = (uint8_t)g_factory_wifi_status;
    uart_protocol_raw_send(PROTOCOL_CMD_FACTORY_READ_WIFI_STATUS_RSP, payload, sizeof(payload));
}

void uart_factory_rapid_test_cmd(uint8_t *payload, uint16_t payload_len, void *user_data)
{
    if (payload == NULL) {
        joyinside_log_err("Invalid WiFi info payload");
        uart_factory_rapid_test_cmd_rsp(0);
        return;
    }
    ble_stop();
    wifi_manager_init();
    
    memset(ssid, 0, sizeof(ssid));
    memcpy(ssid, payload, payload_len);
    ssid[payload_len] = '\0';  // 确保字符串结尾

    int rssi = wifi_scan_target(ssid);
    if (rssi == -127) {
        joyinside_log_warn("SSID not found");
        rssi = 0;
    }
    joyinside_log_debug("rssi: %d", rssi);
    uart_factory_rapid_test_cmd_rsp(rssi);
}

static void uart_factory_rapid_test_cmd_rsp(int rssi)
{
    int8_t rssi_data = (int8_t)rssi;
    uint8_t payload[1] = {0x00};
    payload[0] = (uint8_t)rssi_data;

    uart_protocol_raw_send(PROTOCOL_CMD_FACTORY_RAPID_TEST_CMD_RSP, payload, sizeof(payload));
}

// 产测放音: payload[0] = 0停止(切回MP3) / 1播1kHz信号 / 2播静音(测底噪)。
void uart_factory_audio_test(uint8_t *payload, uint16_t payload_len, void *user_data)
{
    uint8_t mode = (payload != NULL && payload_len >= 1) ? payload[0] : 0;
    if (mode > 3) {
        uint8_t rsp = 0x01;
        joyinside_log_err("Invalid factory audio mode: %d", mode);
        uart_protocol_raw_send(PROTOCOL_CMD_FACTORY_AUDIO_TEST_RSP, &rsp, sizeof(rsp));
        return;
    }
    // 先回OK再执行: mode=0会断电重启US673(阻塞~1-2s), 先应答避免产测端等RSP超时。
    uint8_t rsp = 0x00;
    uart_protocol_raw_send(PROTOCOL_CMD_FACTORY_AUDIO_TEST_RSP, &rsp, sizeof(rsp));
    cias_factory_audio(mode);
}

// 产测按idx播放提示音: payload[0]=idx。经现有提示音通路(US673 MP3解码)播一遍。
// 前提: US673 处于MP3解码态(正常态即是; 若刚用过0x0F06放音/回环, 先发mode=0恢复)。
void uart_factory_play_prompt(uint8_t *payload, uint16_t payload_len, void *user_data)
{
    static const char *const PROMPT_FILES[] = {
        "I_comeon",            // 0
        "I_comeon_wakeup",     // 1
        "I_here1",             // 2
        "I_here2",             // 3
        "bye",                 // 4
        "config_connecting",   // 5
        "net_connect_success", // 6
        "please_config",       // 7
        "please_connect",      // 8
        "reset",               // 9
        "s",                   // 10
        "voice_close",         // 11
        "voice_exit",          // 12
        "wifi_connect_failed", // 13
        "wifi_connecting",     // 14
    };
    const int prompt_num = sizeof(PROMPT_FILES) / sizeof(PROMPT_FILES[0]);
    int idx = (payload != NULL && payload_len >= 1) ? payload[0] : -1;
    uint8_t rsp = 0x00;
    if (idx < 0 || idx >= prompt_num) {
        joyinside_log_err("Invalid prompt idx: %d (valid 0~%d)", idx, prompt_num - 1);
        rsp = 0x01;
    } else {
        char uri[64];
        snprintf(uri, sizeof(uri), "file://v/d/%s.mp3", PROMPT_FILES[idx]);
        if (!cias_play_wav_prompt(uri, NULL)) {
            joyinside_log_err("play prompt failed: %s", uri);
            rsp = 0x01;
        }
    }
    uart_protocol_raw_send(PROTOCOL_CMD_FACTORY_PLAY_PROMPT_RSP, &rsp, sizeof(rsp));
}