#include "hal_log.h"
#include "event_definitions.h"
#include "http_auth.h"
#include "global.h"
#include "wifi_manager.h"
#include "timestamp_calc.h"
#include "dev_info.h"
#include "voice.h"
#include "cloud.h"

ESP_EVENT_DEFINE_BASE(APP_EVENTS);

#define ERROR_MAX_CONT         9
static int post_error_cont = 0;

static void app_auth_handler(void *handler_args, esp_event_base_t base, int32_t id, void *event_data)
{
    hal_log_info("app_auth_handler event received %d", id);
    if (base == APP_EVENTS) {
        switch (id) {
        case APP_EVENT_RECV_WIFI_CONFIG_SUCCEED:
            // 保存配置
            break;
        case APP_EVENT_RECV_WIFI_CONFIG_FAILED:
            break;
        case APP_EVENT_TIME_INIT_SUCCEED:
            // 请求公共配置
            public_config_post(CONFIG_POST_BODY);
            break;
        case APP_EVENT_PUBLIC_CONFIG_POST_SUCCEED:
            // 请求证书
            ai_voice_config_analysis(global_ai_config_get());
            post_error_cont = 0;
            if (global_did_get() == NULL || global_dev_cert_get() == NULL) {
                cert_register_post();
            } else {
                event_manager_post_event(APP_EVENT_CERT_POST_SUCCEED, NULL, 0, portMAX_DELAY);
            }
            
            break;
        case APP_EVENT_PUBLIC_CONFIG_POST_FAILED:
            if (post_error_cont <= ERROR_MAX_CONT) {
                post_error_cont++;
                int delay_ms = 5000 * post_error_cont;
                vTaskDelay(delay_ms / portTICK_PERIOD_MS);
                event_manager_post_event(APP_EVENT_TIME_INIT_SUCCEED, NULL, 0, portMAX_DELAY);
            }
            break;
        case APP_EVENT_CERT_POST_SUCCEED:
            // 连接XIOT
            post_error_cont = 0;
            connect_cloud();
            break;
        case APP_EVENT_CERT_POST_FAILED:
            if (post_error_cont <= ERROR_MAX_CONT) {
                post_error_cont ++;
                int delay_ms = 5000 * post_error_cont;
                vTaskDelay(delay_ms / portTICK_PERIOD_MS);
                event_manager_post_event(APP_EVENT_PUBLIC_CONFIG_POST_FAILED, NULL, 0, portMAX_DELAY);
            } else {
                // 重启wifi
                wifi_manager_stop_wifi();
                vTaskDelay(5000 / portTICK_RATE_MS);
                char ssid[128] = {0};
                char psk[128] = {0};
                int ret = wifi_manage_load_config(ssid, psk);
                wifi_manager_connect(ssid, psk);
            }
            break;
        case APP_EVENT_XIOT_CONNECT_SUCCEED:
            time_sync_timer_create();
            // 获取accessKey
            break;
        case APP_EVENT_XIOT_CONNECT_FAILED:
            break;
        case APP_EVENT_DEVICE_TOKEN_SUCCEED:
            vTaskDelay(5000 / portTICK_RATE_MS);
            // BOTID请求
            if (global_botid_get() == NULL) {
                botid_register_post();
            } else {
                event_manager_post_event(APP_EVENT_BOTID_POST_SUCCEED, NULL, 0, portMAX_DELAY);
            }
            device_prop_air_conditioner_notify(get_xcp_client_ctx(), NULL);
            device_info_notify(get_xcp_client_ctx());
            device_timer_notify(get_xcp_client_ctx());
            
            break;
        case APP_EVENT_DEVICE_TOKEN_FAILED:
            break;
        case APP_EVENT_BOTID_POST_SUCCEED:
            post_error_cont = 0;
            break;
        case APP_EVENT_BOTID_POST_FAILED:
            if (post_error_cont <= ERROR_MAX_CONT) {
                post_error_cont ++;
                int delay_ms = 5000 * post_error_cont;
                vTaskDelay(delay_ms / portTICK_PERIOD_MS);
                event_manager_post_event(APP_EVENT_DEVICE_TOKEN_SUCCEED, NULL, 0, portMAX_DELAY);
            } else {
                post_error_cont = 0;
                disconnect_cloud();
                vTaskDelay(5000 / portTICK_RATE_MS);
                event_manager_post_event(APP_EVENT_TIME_INIT_SUCCEED, NULL, 0, portMAX_DELAY);
            }
            break;
        default:
            break;
        }
    }
}


void register_app_event_handlers(void)
{
    event_manager_register_handler(APP_EVENTS, APP_EVENT_RECV_WIFI_CONFIG_SUCCEED, app_auth_handler, NULL);
    event_manager_register_handler(APP_EVENTS, APP_EVENT_RECV_WIFI_CONFIG_FAILED, app_auth_handler, NULL);
    event_manager_register_handler(APP_EVENTS, APP_EVENT_TIME_INIT_SUCCEED, app_auth_handler, NULL);
    event_manager_register_handler(APP_EVENTS, APP_EVENT_PUBLIC_CONFIG_POST_SUCCEED, app_auth_handler, NULL);
    event_manager_register_handler(APP_EVENTS, APP_EVENT_PUBLIC_CONFIG_POST_FAILED, app_auth_handler, NULL);
    event_manager_register_handler(APP_EVENTS, APP_EVENT_CERT_POST_SUCCEED, app_auth_handler, NULL);
    event_manager_register_handler(APP_EVENTS, APP_EVENT_CERT_POST_FAILED, app_auth_handler, NULL);
    event_manager_register_handler(APP_EVENTS, APP_EVENT_XIOT_CONNECT_SUCCEED, app_auth_handler, NULL);
    event_manager_register_handler(APP_EVENTS, APP_EVENT_DEVICE_TOKEN_SUCCEED, app_auth_handler, NULL);
    event_manager_register_handler(APP_EVENTS, APP_EVENT_DEVICE_TOKEN_FAILED, app_auth_handler, NULL);
    event_manager_register_handler(APP_EVENTS, APP_EVENT_BOTID_POST_SUCCEED, app_auth_handler, NULL);
    event_manager_register_handler(APP_EVENTS, APP_EVENT_BOTID_POST_FAILED, app_auth_handler, NULL);
}