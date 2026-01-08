#include <string.h>
#include <stdlib.h>
#include <sys/time.h>
#include "esp_system.h"
#include "wifi_manager.h"
#include "dev_info.h"
#include "hal_log.h"
#include "ac_protocol.h"
#include "uart_factory.h"
#include "wifi_manager.h"
#include "object_model.h"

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
static uint8_t uart_factory_initialize = UART_FACTORY_DEINIT;
static factory_wifi_status_t factory_wifi_status = FACTORY_WIFI_DISCONNECTED;

static char ssid[16] = {0};
static char password[32] = {0};

static void uart_factory_wifi_event_callback(wifi_mgr_event_t event, void *data)
{
    if (event == WIFI_MGR_EVENT_SCAN_DONE) {
        uint16_t ap_num = (uint16_t)data;
        if (ap_num == 0) {
            factory_wifi_status = FACTORY_WIFI_SSID_NOT_EXIST;
        } else {
            factory_wifi_status = FACTORY_WIFI_CONNECTING;
            esp_err_t err = wifi_manager_connect(ssid, password);
            if (err != ESP_OK) {
                hal_log_err("wifi_manager_connect Failed");
            }
        }
        
    } else if (event == WIFI_MGR_EVENT_GOT_IP) {
        factory_wifi_status = FACTORY_WIFI_CONNECTED;
    } else if (event == WIFI_MGR_EVENT_DISCONNECTED) {
        factory_wifi_status = FACTORY_WIFI_DISCONNECTED;
    } else if (event == WIFI_MGR_EVENT_CONNECTED) {
        factory_wifi_status = FACTORY_WIFI_CONNECTED;
    } else if (event == WIFI_MGR_EVENT_FAILED) {
        factory_wifi_status = FACTORY_WIFI_CONNECT_FAILED;
    }
}

int uart_factory_process(const int action_id, const uint8_t *payload, size_t payload_len)
{
    if (uart_factory_initialize == UART_FACTORY_DEINIT) {
        wifi_manager_unregister_callback();
        int ret = wifi_manager_register_callback(uart_factory_wifi_event_callback);
        if (ret != ESP_OK) {
            factory_wifi_status = FACTORY_WIFI_CONNECT_FAILED;
            return -1;
        }
    }
    switch (action_id) {
    case UART_FACTORY_QUERY_WRITE_WIFI_INFO:
        {
            if (payload == NULL || payload_len < 2) {
                hal_log_err("Invalid WiFi info payload");
                uart_factory_write_wifi_info_rsp(1);
                break;
            }
            
            uint8_t ssid_len = payload[0];
            if (ssid_len == 0 || ssid_len > 15 || payload_len < (1 + ssid_len + 1)) {
                hal_log_err("Invalid SSID length: %d", ssid_len);
                uart_factory_write_wifi_info_rsp(1);
                break;
            }
            
            uint8_t password_len = payload[1 + ssid_len];
            if (payload_len < (1 + ssid_len + 1 + password_len) || password_len > 31) {
                hal_log_err("Invalid password length: %d", password_len);
                uart_factory_write_wifi_info_rsp(1);
                break;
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
            
            hal_log_info("Parsed WiFi info - SSID: %s, Password length: %d", ssid, password_len);
            wifi_manager_disconnect();
            esp_err_t err = wifi_manager_start_scan(ssid);
            if (err != ESP_OK) {
                hal_log_err("wifi_manager_start_scan Failed!");
                uart_factory_write_wifi_info_rsp(1);
                break;
            }
            
            uart_factory_write_wifi_info_rsp(0);
        }

        break;
    case UART_FACTORY_QUERY_READ_PID:
        uart_factory_read_pid_rsp();
        break;
    case UART_FACTORY_QUERY_READ_VERSION:
        uart_factory_read_version_rsp();
        break;
    case UART_FACTORY_QUERY_READ_WIFI_STATUS:
        uart_factory_read_wifi_status_rsp();
        break;
    default:
        break;
    }

    return 0;
}


void uart_factory_write_wifi_info_rsp(int status)
{
    uint8_t payload[1] = {0};
    if (status != 0) {
        payload[0] = 0x01;
    } else {
        payload[0] = 0x00;
    }
    ac_send_protocol_data(FACTORY_PROTOCOL_VERSION, UART_FACTORY_RESPONSE_WRITE_WIFI_INFO, payload, sizeof(payload));
}

#define AC_PROJECT_ID_LEN_MAX           5
void uart_factory_read_pid_rsp(void)
{
    uint8_t product_id[AC_PROJECT_ID_LEN_MAX] = {0};
    uint32_t pid = PID_XINFEI_IDU_WALL_MOUNTED_ONLY_COOL;
    product_id[0] = 0x00;
    product_id[1] = (pid >> 24) & 0xFF;
    product_id[2] = (pid >> 16) & 0xFF;
    product_id[3] = (pid >> 8) & 0xFF;
    product_id[4] = (pid >> 0) & 0xFF;
    ac_send_protocol_data(FACTORY_PROTOCOL_VERSION, UART_FACTORY_RESPONSE_READ_PID, product_id, AC_PROJECT_ID_LEN_MAX);
}

void uart_factory_read_version_rsp(void)
{
    uint8_t *version = (uint8_t *)FIRM_VERSION;
    size_t version_len = strlen(FIRM_VERSION);
    ac_send_protocol_data(FACTORY_PROTOCOL_VERSION, UART_FACTORY_RESPONSE_READ_VERSION, version, version_len);
}

void uart_factory_read_wifi_status_rsp(void)
{
    uint8_t payload[1] = {0x00};
    payload[0] = (uint8_t)factory_wifi_status;
    ac_send_protocol_data(FACTORY_PROTOCOL_VERSION, UART_FACTORY_RESPONSE_READ_WIFI_STATUS, payload, sizeof(payload));
}
