/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO., LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdio.h>
#include <stdbool.h>
#include <string.h>
#include <stdint.h>

#include "nvs_flash.h"

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"

#include "esp_check.h"
#include "esp_codec_dev.h"
#include "esp_console.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"

#include "audio_processor.h"
#include "esp_board_manager_adapter.h"

static const char *TAG = "AUDIO_POLICY_PLAYER";

#define CONSOLE_PROMPT "audio_policy> "
#define WIFI_SSID_MAX_LEN 32
#define WIFI_PASS_MAX_LEN 64
#define WIFI_CONNECT_TIMEOUT_MS 15000
#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT BIT1
#define FEEDER_SAMPLE_RATE 16000
#define FEEDER_SAMPLE_BITS 16
#define FEEDER_CHANNELS 1
#define FEEDER_FRAME_DURATION_MS 20
#define FEEDER_FRAME_SAMPLES ((FEEDER_SAMPLE_RATE * FEEDER_FRAME_DURATION_MS) / 1000)
#define FEEDER_FRAME_BYTES (FEEDER_FRAME_SAMPLES * sizeof(int16_t))
#define FEEDER_PCM_PATH "/sdcard/feeder.pcm"
#define FEEDER_PATH_MAX_LEN 128

typedef struct {
    const char          *name;
    int                  priority;
    audio_play_handle_t *handle;
} player_slot_t;

static audio_play_handle_t s_base_player = NULL;
static audio_play_handle_t s_high_player = NULL;
static audio_play_handle_t s_low_player = NULL;
static audio_feeder_handle_t s_feeder = NULL;
static TaskHandle_t s_feeder_task = NULL;
static bool s_feeder_enabled = false;
static char s_feeder_path[FEEDER_PATH_MAX_LEN] = FEEDER_PCM_PATH;
static volatile bool s_feeder_path_changed = false;
static EventGroupHandle_t s_wifi_event_group = NULL;
static esp_netif_t *s_wifi_netif = NULL;
static esp_event_handler_instance_t s_wifi_any_id_handler;
static esp_event_handler_instance_t s_wifi_got_ip_handler;
static bool s_wifi_initialized = false;
static bool s_wifi_connect_pending = false;
static bool s_wifi_connected = false;
static char s_wifi_ssid[WIFI_SSID_MAX_LEN + 1] = {0};
static char s_wifi_ip[16] = "0.0.0.0";

static esp_err_t board_audio_write_cb(uint8_t *data, int data_size, void *ctx)
{
    esp_codec_dev_handle_t play_dev = (esp_codec_dev_handle_t)ctx;
    return esp_codec_dev_write(play_dev, data, data_size) == ESP_CODEC_DEV_OK ? ESP_OK : ESP_FAIL;
}

static const char *audio_play_state_to_name(audio_play_state_t state)
{
    switch (state) {
        case AUDIO_PLAY_STATE_IDLE: return "IDLE";
        case AUDIO_PLAY_STATE_PLAYING: return "PLAYING";
        case AUDIO_PLAY_STATE_FINISHED: return "FINISHED";
        case AUDIO_PLAY_STATE_STOPPED: return "STOPPED";
        case AUDIO_PLAY_STATE_PAUSED: return "PAUSED";
        case AUDIO_PLAY_STATE_ERROR: return "ERROR";
        default: return "UNKNOWN";
    }
}

static void playback_event_cb(audio_play_state_t state, void *ctx)
{
    const char *name = ctx ? (const char *)ctx : "playback";
    ESP_LOGI(TAG, "%s event: %s (%d)", name, audio_play_state_to_name(state), state);
}

static size_t feeder_read_pcm_frame(FILE *fp, uint8_t *buffer, size_t buffer_size)
{
    size_t total_read = 0;

    if (!fp || !buffer || buffer_size == 0) {
        return 0;
    }
    while (total_read < buffer_size) {
        size_t read_size = fread(buffer + total_read, 1, buffer_size - total_read, fp);
        if (read_size > 0) {
            total_read += read_size;
            continue;
        }
        clearerr(fp);
        if (fseek(fp, 0, SEEK_SET) != 0) {
            break;
        }
    }
    return total_read;
}

static void feeder_task(void *arg)
{
    uint8_t pcm_frame[FEEDER_FRAME_BYTES];
    FILE *fp = NULL;

    (void)arg;
    ESP_LOGI(TAG, "Feeder task started");
    while (1) {
        if (!s_feeder_enabled) {
            if (fp) {
                fclose(fp);
                fp = NULL;
            }
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        if (s_feeder_path_changed) {
            if (fp) {
                fclose(fp);
                fp = NULL;
            }
            s_feeder_path_changed = false;
        }
        if (!fp) {
            fp = fopen(s_feeder_path, "rb");
            if (!fp) {
                ESP_LOGW(TAG, "Failed to open feeder file: %s", s_feeder_path);
                vTaskDelay(pdMS_TO_TICKS(1000));
                continue;
            }
            ESP_LOGI(TAG, "Opened feeder file: %s", s_feeder_path);
        }
        if (feeder_read_pcm_frame(fp, pcm_frame, sizeof(pcm_frame)) != sizeof(pcm_frame)) {
            ESP_LOGW(TAG, "Failed to read enough PCM data from %s", s_feeder_path);
            fclose(fp);
            fp = NULL;
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }
        if (audio_feeder_feed_data(s_feeder, pcm_frame, sizeof(pcm_frame)) != ESP_OK) {
            ESP_LOGW(TAG, "Failed to feed PCM data");
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        vTaskDelay(pdMS_TO_TICKS(FEEDER_FRAME_DURATION_MS));
    }
}

static const player_slot_t *player_slot_from_name(const char *name)
{
    static const player_slot_t slots[] = {
        {.name = "base", .priority = 10, .handle = &s_base_player},
        {.name = "high", .priority = 100, .handle = &s_high_player},
        {.name = "low",  .priority = 1, .handle = &s_low_player},
    };

    for (size_t i = 0; i < sizeof(slots) / sizeof(slots[0]); i++) {
        if (strcmp(name, slots[i].name) == 0) {
            return &slots[i];
        }
    }
    return NULL;
}

static bool url_requires_network(const char *url)
{
    if (url == NULL) {
        return false;
    }
    return strncmp(url, "http://", 7) == 0 || strncmp(url, "https://", 8) == 0;
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    (void)arg;

    if (event_base == WIFI_EVENT) {
        if (event_id == WIFI_EVENT_STA_DISCONNECTED) {
            wifi_event_sta_disconnected_t *disconn = (wifi_event_sta_disconnected_t *)event_data;
            s_wifi_connected = false;
            snprintf(s_wifi_ip, sizeof(s_wifi_ip), "0.0.0.0");
            ESP_LOGW(TAG, "Wi-Fi disconnected, reason=%d", disconn ? disconn->reason : -1);
            if (s_wifi_connect_pending && s_wifi_event_group) {
                s_wifi_connect_pending = false;
                xEventGroupSetBits(s_wifi_event_group, WIFI_FAIL_BIT);
            }
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        s_wifi_connected = true;
        s_wifi_connect_pending = false;
        snprintf(s_wifi_ip, sizeof(s_wifi_ip), IPSTR, IP2STR(&event->ip_info.ip));
        ESP_LOGI(TAG, "Wi-Fi got IP: %s", s_wifi_ip);
        if (s_wifi_event_group) {
            xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
        }
    }
}

static esp_err_t wifi_ensure_initialized(void)
{
    if (s_wifi_initialized) {
        return ESP_OK;
    }
    if (!s_wifi_event_group) {
        s_wifi_event_group = xEventGroupCreate();
        ESP_RETURN_ON_FALSE(s_wifi_event_group != NULL, ESP_ERR_NO_MEM, TAG, "Failed to create Wi-Fi event group");
    }

    esp_err_t ret = esp_netif_init();
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        return ret;
    }
    ret = esp_event_loop_create_default();
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        return ret;
    }
    if (!s_wifi_netif) {
        s_wifi_netif = esp_netif_create_default_wifi_sta();
        ESP_RETURN_ON_FALSE(s_wifi_netif != NULL, ESP_FAIL, TAG, "Failed to create default Wi-Fi STA netif");
    }

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&cfg), TAG, "Failed to init Wi-Fi");
    ESP_RETURN_ON_ERROR(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                            &wifi_event_handler, NULL, &s_wifi_any_id_handler),
                        TAG, "Failed to register Wi-Fi event handler");
    ESP_RETURN_ON_ERROR(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                                            &wifi_event_handler, NULL, &s_wifi_got_ip_handler),
                        TAG, "Failed to register IP event handler");
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), TAG, "Failed to set Wi-Fi storage");
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "Failed to set Wi-Fi mode");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "Failed to start Wi-Fi");

    s_wifi_initialized = true;
    ESP_LOGI(TAG, "Wi-Fi initialized. Use `wifi <ssid> <password>` to connect.");
    return ESP_OK;
}

static esp_err_t wifi_connect_to_ap(const char *ssid, const char *password)
{
    wifi_config_t wifi_cfg = {0};
    EventBits_t bits = 0;
    size_t ssid_len = 0;
    size_t pass_len = 0;

    ESP_RETURN_ON_FALSE(ssid != NULL && password != NULL, ESP_ERR_INVALID_ARG, TAG, "Invalid Wi-Fi credentials");
    ssid_len = strlen(ssid);
    pass_len = strlen(password);
    ESP_RETURN_ON_FALSE(ssid_len > 0 && ssid_len <= WIFI_SSID_MAX_LEN, ESP_ERR_INVALID_ARG, TAG,
                        "SSID length must be 1-%d", WIFI_SSID_MAX_LEN);
    ESP_RETURN_ON_FALSE(pass_len <= WIFI_PASS_MAX_LEN, ESP_ERR_INVALID_ARG, TAG,
                        "Password length must be 0-%d", WIFI_PASS_MAX_LEN);

    ESP_RETURN_ON_ERROR(wifi_ensure_initialized(), TAG, "Failed to initialize Wi-Fi");

    if (s_wifi_connected) {
        esp_wifi_disconnect();
    }
    memcpy(wifi_cfg.sta.ssid, ssid, ssid_len + 1);
    memcpy(wifi_cfg.sta.password, password, pass_len + 1);
    wifi_cfg.sta.pmf_cfg.capable = true;
    wifi_cfg.sta.pmf_cfg.required = false;

    s_wifi_connected = false;
    s_wifi_connect_pending = true;
    snprintf(s_wifi_ssid, sizeof(s_wifi_ssid), "%s", ssid);
    snprintf(s_wifi_ip, sizeof(s_wifi_ip), "0.0.0.0");
    xEventGroupClearBits(s_wifi_event_group, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT);

    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg), TAG, "Failed to set Wi-Fi config");
    ESP_RETURN_ON_ERROR(esp_wifi_connect(), TAG, "Failed to start Wi-Fi connection");

    bits = xEventGroupWaitBits(s_wifi_event_group, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT,
                               pdTRUE, pdFALSE, pdMS_TO_TICKS(WIFI_CONNECT_TIMEOUT_MS));
    if (bits & WIFI_CONNECTED_BIT) {
        ESP_LOGI(TAG, "Wi-Fi connected to \"%s\"", s_wifi_ssid);
        return ESP_OK;
    }
    s_wifi_connect_pending = false;
    if (bits & WIFI_FAIL_BIT) {
        ESP_LOGE(TAG, "Wi-Fi failed to connect to \"%s\"", s_wifi_ssid);
        return ESP_FAIL;
    }
    ESP_LOGE(TAG, "Wi-Fi connect timeout for \"%s\"", s_wifi_ssid);
    esp_wifi_disconnect();
    return ESP_ERR_TIMEOUT;
}

static esp_err_t wifi_disconnect_from_ap(void)
{
    if (!s_wifi_initialized) {
        ESP_LOGI(TAG, "Wi-Fi is not initialized");
        return ESP_OK;
    }
    s_wifi_connect_pending = false;
    s_wifi_connected = false;
    snprintf(s_wifi_ip, sizeof(s_wifi_ip), "0.0.0.0");
    if (s_wifi_event_group) {
        xEventGroupClearBits(s_wifi_event_group, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT);
    }
    esp_err_t ret = esp_wifi_disconnect();
    if (ret == ESP_ERR_WIFI_NOT_CONNECT) {
        ESP_LOGI(TAG, "Wi-Fi already disconnected");
        return ESP_OK;
    }
    return ret;
}

static void wifi_log_status(void)
{
    if (!s_wifi_initialized) {
        ESP_LOGI(TAG, "Wi-Fi: not initialized");
        return;
    }
    ESP_LOGI(TAG, "Wi-Fi: %s ssid=%s ip=%s",
             s_wifi_connected ? "connected" : (s_wifi_connect_pending ? "connecting" : "idle"),
             s_wifi_ssid[0] ? s_wifi_ssid : "-",
             s_wifi_ip);
}

static void log_status(void)
{
    ESP_LOGI(TAG, "players: base=%p(priority=10) high=%p(priority=100) low=%p(priority=1) feeder=%p feeder_enabled=%s feeder_path=%s wifi=%s ssid=%s ip=%s",
             s_base_player, s_high_player, s_low_player, s_feeder,
             s_feeder_enabled ? "true" : "false",
             s_feeder_path,
             s_wifi_connected ? "connected" : (s_wifi_initialized ? "idle" : "disabled"),
             s_wifi_ssid[0] ? s_wifi_ssid : "-",
             s_wifi_ip);
    ESP_LOGI(TAG, "commands:");
    ESP_LOGI(TAG, "  play <base|high|low> <url>");
    ESP_LOGI(TAG, "  stop <base|high|low|all>");
    ESP_LOGI(TAG, "  pause <base|high|low>");
    ESP_LOGI(TAG, "  resume <base|high|low>");
    ESP_LOGI(TAG, "  focus <playback|feeder|balanced>");
    ESP_LOGI(TAG, "  feeder <on|off|status>");
    ESP_LOGI(TAG, "  feeder_path <path>");
    ESP_LOGI(TAG, "  wifi <ssid> <password>");
    ESP_LOGI(TAG, "  wifi status");
    ESP_LOGI(TAG, "  wifi disconnect");
    ESP_LOGI(TAG, "  status");
    ESP_LOGI(TAG, "feeder PCM format: %d Hz, %d-bit, %d channel, raw PCM from SD card",
             FEEDER_SAMPLE_RATE, FEEDER_SAMPLE_BITS, FEEDER_CHANNELS);
}

static int play_cmd(int argc, char **argv)
{
    const player_slot_t *slot = NULL;
    esp_err_t ret = ESP_OK;

    if (argc != 3) {
        ESP_LOGI(TAG, "Usage: play <base|high|low> <url>");
        return 0;
    }
    slot = player_slot_from_name(argv[1]);
    if (slot == NULL || slot->handle == NULL || *slot->handle == NULL) {
        ESP_LOGE(TAG, "Unknown player slot: %s", argv[1]);
        return 1;
    }
    if (url_requires_network(argv[2])) {
        if (!s_wifi_initialized) {
            ESP_LOGE(TAG, "Wi-Fi is not initialized. Run: wifi <ssid> <password>");
            return 1;
        }
        if (!s_wifi_connected) {
            ESP_LOGE(TAG, "Wi-Fi is not connected. Run: wifi <ssid> <password>");
            return 1;
        }
    }
    ret = audio_playback_play(*slot->handle, argv[2]);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "%s play failed: %s", slot->name, esp_err_to_name(ret));
        return 1;
    }
    ESP_LOGI(TAG, "%s play started: %s", slot->name, argv[2]);
    return 0;
}

static int stop_cmd(int argc, char **argv)
{
    esp_err_t ret = ESP_OK;

    if (argc != 2) {
        ESP_LOGI(TAG, "Usage: stop <base|high|low|all>");
        return 0;
    }
    if (strcmp(argv[1], "all") == 0) {
        if (s_base_player) {
            ret = audio_playback_stop(s_base_player);
            if (ret != ESP_OK) {
                ESP_LOGE(TAG, "stop base failed: %s", esp_err_to_name(ret));
            }
        }
        if (s_high_player) {
            ret = audio_playback_stop(s_high_player);
            if (ret != ESP_OK) {
                ESP_LOGE(TAG, "stop high failed: %s", esp_err_to_name(ret));
            }
        }
        if (s_low_player) {
            ret = audio_playback_stop(s_low_player);
            if (ret != ESP_OK) {
                ESP_LOGE(TAG, "stop low failed: %s", esp_err_to_name(ret));
            }
        }
        return 0;
    }

    const player_slot_t *slot = player_slot_from_name(argv[1]);
    if (slot == NULL || slot->handle == NULL || *slot->handle == NULL) {
        ESP_LOGE(TAG, "Unknown player slot: %s", argv[1]);
        return 1;
    }
    ret = audio_playback_stop(*slot->handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "%s stop failed: %s", slot->name, esp_err_to_name(ret));
        return 1;
    }
    return 0;
}

static int pause_cmd(int argc, char **argv)
{
    const player_slot_t *slot = NULL;
    esp_err_t ret = ESP_OK;

    if (argc != 2) {
        ESP_LOGI(TAG, "Usage: pause <base|high|low>");
        return 0;
    }
    slot = player_slot_from_name(argv[1]);
    if (slot == NULL || slot->handle == NULL || *slot->handle == NULL) {
        ESP_LOGE(TAG, "Unknown player slot: %s", argv[1]);
        return 1;
    }
    ret = audio_playback_pause(*slot->handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "%s pause failed: %s", slot->name, esp_err_to_name(ret));
        return 1;
    }
    return 0;
}

static int resume_cmd(int argc, char **argv)
{
    const player_slot_t *slot = NULL;
    esp_err_t ret = ESP_OK;

    if (argc != 2) {
        ESP_LOGI(TAG, "Usage: resume <base|high|low>");
        return 0;
    }
    slot = player_slot_from_name(argv[1]);
    if (slot == NULL || slot->handle == NULL || *slot->handle == NULL) {
        ESP_LOGE(TAG, "Unknown player slot: %s", argv[1]);
        return 1;
    }
    ret = audio_playback_resume(*slot->handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "%s resume failed: %s", slot->name, esp_err_to_name(ret));
        return 1;
    }
    return 0;
}

static int focus_cmd(int argc, char **argv)
{
    audio_mixer_focus_mode_t mode = AUDIO_MIXER_FOCUS_BALANCED;
    esp_err_t ret = ESP_OK;

    if (argc != 2) {
        ESP_LOGI(TAG, "Usage: focus <playback|feeder|balanced>");
        return 0;
    }
    if (strcmp(argv[1], "playback") == 0) {
        mode = AUDIO_MIXER_FOCUS_PLAYBACK;
    } else if (strcmp(argv[1], "feeder") == 0) {
        mode = AUDIO_MIXER_FOCUS_FEEDER;
    } else if (strcmp(argv[1], "balanced") == 0) {
        mode = AUDIO_MIXER_FOCUS_BALANCED;
    } else {
        ESP_LOGI(TAG, "Usage: focus <playback|feeder|balanced>");
        return 0;
    }
    ret = audio_processor_ramp_control(mode);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "focus failed: %s", esp_err_to_name(ret));
        return 1;
    }
    ESP_LOGI(TAG, "mixer focus set to %s", argv[1]);
    return 0;
}

static int feeder_cmd(int argc, char **argv)
{
    if (argc != 2) {
        ESP_LOGI(TAG, "Usage: feeder <on|off|status>");
        return 0;
    }
    if (strcmp(argv[1], "status") == 0) {
        ESP_LOGI(TAG, "feeder=%s path=%s", s_feeder_enabled ? "on" : "off", s_feeder_path);
        return 0;
    }
    if (strcmp(argv[1], "on") == 0) {
        esp_err_t ret = audio_feeder_start(s_feeder);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "failed to start feeder: %s", esp_err_to_name(ret));
            return 1;
        }
        s_feeder_enabled = true;
        ESP_LOGI(TAG, "feeder enabled and running");
        return 0;
    }
    if (strcmp(argv[1], "off") == 0) {
        s_feeder_enabled = false;
        esp_err_t ret = audio_feeder_stop(s_feeder);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "failed to stop feeder: %s", esp_err_to_name(ret));
            return 1;
        }
        ESP_LOGI(TAG, "feeder disabled and stopped");
        return 0;
    }
    ESP_LOGI(TAG, "Usage: feeder <on|off|status>");
    return 0;
}

static int feeder_path_cmd(int argc, char **argv)
{
    size_t path_len = 0;

    if (argc != 2) {
        ESP_LOGI(TAG, "Usage: feeder_path <path>");
        return 0;
    }
    path_len = strlen(argv[1]);
    if (path_len == 0 || path_len >= sizeof(s_feeder_path)) {
        ESP_LOGE(TAG, "Invalid feeder path length: %u", (unsigned)path_len);
        return 1;
    }
    memcpy(s_feeder_path, argv[1], path_len + 1);
    s_feeder_path_changed = true;
    ESP_LOGI(TAG, "feeder path set to %s", s_feeder_path);
    return 0;
}

static int status_cmd(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    log_status();
    return 0;
}

static int wifi_cmd(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "status") == 0) {
        wifi_log_status();
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "disconnect") == 0) {
        esp_err_t ret = wifi_disconnect_from_ap();
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Wi-Fi disconnect failed: %s", esp_err_to_name(ret));
            return 1;
        }
        ESP_LOGI(TAG, "Wi-Fi disconnected");
        return 0;
    }
    if (argc == 3) {
        esp_err_t ret = wifi_connect_to_ap(argv[1], argv[2]);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Wi-Fi connect failed: %s", esp_err_to_name(ret));
            return 1;
        }
        return 0;
    }
    ESP_LOGI(TAG, "Usage:");
    ESP_LOGI(TAG, "  wifi <ssid> <password>");
    ESP_LOGI(TAG, "  wifi status");
    ESP_LOGI(TAG, "  wifi disconnect");
    return 0;
}

static esp_err_t console_init(void)
{
    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t repl_config = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    repl_config.prompt = CONSOLE_PROMPT;
    repl_config.task_priority = 23;
    repl_config.task_core_id = 1;

    const esp_console_cmd_t play_cmd_desc = {
        .command = "play",
        .help = "play <base|high|low> <url>",
        .func = play_cmd,
    };
    const esp_console_cmd_t stop_cmd_desc = {
        .command = "stop",
        .help = "stop <base|high|low|all>",
        .func = stop_cmd,
    };
    const esp_console_cmd_t pause_cmd_desc = {
        .command = "pause",
        .help = "pause <base|high|low>",
        .func = pause_cmd,
    };
    const esp_console_cmd_t resume_cmd_desc = {
        .command = "resume",
        .help = "resume <base|high|low>",
        .func = resume_cmd,
    };
    const esp_console_cmd_t focus_cmd_desc = {
        .command = "focus",
        .help = "focus <playback|feeder|balanced>",
        .func = focus_cmd,
    };
    const esp_console_cmd_t feeder_cmd_desc = {
        .command = "feeder",
        .help = "feeder <on|off|status>",
        .func = feeder_cmd,
    };
    const esp_console_cmd_t feeder_path_cmd_desc = {
        .command = "feeder_path",
        .help = "feeder_path <path>",
        .func = feeder_path_cmd,
    };
    const esp_console_cmd_t status_cmd_desc = {
        .command = "status",
        .help = "show audio policy example status",
        .func = status_cmd,
    };
    const esp_console_cmd_t wifi_cmd_desc = {
        .command = "wifi",
        .help = "wifi <ssid> <password> | wifi status | wifi disconnect",
        .func = wifi_cmd,
    };

#if CONFIG_ESP_CONSOLE_UART
    {
        esp_console_dev_uart_config_t uart_config = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
        ESP_RETURN_ON_ERROR(esp_console_new_repl_uart(&uart_config, &repl_config, &repl), TAG,
                            "Failed to create UART console");
    }
#elif CONFIG_ESP_CONSOLE_USB_CDC
    {
        esp_console_dev_usb_cdc_config_t cdc_config = ESP_CONSOLE_DEV_CDC_CONFIG_DEFAULT();
        ESP_RETURN_ON_ERROR(esp_console_new_repl_usb_cdc(&cdc_config, &repl_config, &repl), TAG,
                            "Failed to create USB CDC console");
    }
#elif CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    {
        esp_console_dev_usb_serial_jtag_config_t usbjtag_config = ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
        ESP_RETURN_ON_ERROR(esp_console_new_repl_usb_serial_jtag(&usbjtag_config, &repl_config, &repl), TAG,
                            "Failed to create USB Serial JTAG console");
    }
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif

    ESP_RETURN_ON_ERROR(esp_console_register_help_command(), TAG, "Failed to register help command");
    ESP_RETURN_ON_ERROR(esp_console_cmd_register(&play_cmd_desc), TAG, "Failed to register play command");
    ESP_RETURN_ON_ERROR(esp_console_cmd_register(&stop_cmd_desc), TAG, "Failed to register stop command");
    ESP_RETURN_ON_ERROR(esp_console_cmd_register(&pause_cmd_desc), TAG, "Failed to register pause command");
    ESP_RETURN_ON_ERROR(esp_console_cmd_register(&resume_cmd_desc), TAG, "Failed to register resume command");
    ESP_RETURN_ON_ERROR(esp_console_cmd_register(&focus_cmd_desc), TAG, "Failed to register focus command");
    ESP_RETURN_ON_ERROR(esp_console_cmd_register(&feeder_cmd_desc), TAG, "Failed to register feeder command");
    ESP_RETURN_ON_ERROR(esp_console_cmd_register(&feeder_path_cmd_desc), TAG, "Failed to register feeder_path command");
    ESP_RETURN_ON_ERROR(esp_console_cmd_register(&status_cmd_desc), TAG, "Failed to register status command");
    ESP_RETURN_ON_ERROR(esp_console_cmd_register(&wifi_cmd_desc), TAG, "Failed to register wifi command");
    ESP_RETURN_ON_ERROR(esp_console_start_repl(repl), TAG, "Failed to start REPL");
    return ESP_OK;
}

static esp_err_t app_audio_init(void)
{
    esp_board_manager_adapter_info_t bsp_info = {0};
    esp_board_manager_adapter_config_t bsp_config = ESP_BOARD_MANAGER_ADAPTER_CONFIG_DEFAULT();
    audio_manager_config_t manager_config = DEFAULT_AUDIO_MANAGER_CONFIG();
    audio_play_config_t base_config = DEFAULT_AUDIO_PLAY_CONFIG();
    audio_play_config_t high_config = DEFAULT_AUDIO_PLAY_CONFIG();
    audio_play_config_t low_config = DEFAULT_AUDIO_PLAY_CONFIG();
    audio_feeder_config_t feeder_config = DEFAULT_AUDIO_FEEDER_CONFIG();

    ESP_RETURN_ON_ERROR(esp_board_manager_adapter_init(&bsp_config, &bsp_info), TAG,
                        "Failed to init board manager adapter");

    manager_config.play_io.write_cb = board_audio_write_cb;
    manager_config.play_io.write_ctx = bsp_info.play_dev;
    audio_manager_config_set_play_io_format(&manager_config, 16000, 16, 1);
    ESP_RETURN_ON_ERROR(audio_manager_init(&manager_config), TAG, "Failed to init audio manager");
    ESP_RETURN_ON_ERROR(wifi_ensure_initialized(), TAG, "Failed to initialize Wi-Fi subsystem");

    {
        esp_codec_dev_sample_info_t play_fs = {
            .sample_rate = 16000,
            .bits_per_sample = 16,
            .channel = 1,
            .channel_mask = 0x01,
        };
        esp_codec_dev_open(bsp_info.play_dev, &play_fs);
    }

    ESP_RETURN_ON_ERROR(esp_codec_dev_set_out_vol(bsp_info.play_dev, 60), TAG, "Failed to set output volume");

    base_config.priority = 10;
    base_config.event_cb = playback_event_cb;
    base_config.event_cb_ctx = "base";
    ESP_RETURN_ON_ERROR(audio_playback_open(&base_config, &s_base_player), TAG, "Failed to open base player");

    high_config.priority = 100;
    high_config.event_cb = playback_event_cb;
    high_config.event_cb_ctx = "high";
    ESP_RETURN_ON_ERROR(audio_playback_open(&high_config, &s_high_player), TAG, "Failed to open high player");

    low_config.priority = 1;
    low_config.event_cb = playback_event_cb;
    low_config.event_cb_ctx = "low";
    ESP_RETURN_ON_ERROR(audio_playback_open(&low_config, &s_low_player), TAG, "Failed to open low player");

    feeder_config.decoder_cfg.format = AV_PROCESSOR_FORMAT_ID_PCM;
    feeder_config.decoder_cfg.params.pcm.audio_info.sample_rate = 16000;
    feeder_config.decoder_cfg.params.pcm.audio_info.sample_bits = 16;
    feeder_config.decoder_cfg.params.pcm.audio_info.channels = 1;
    feeder_config.decoder_cfg.params.pcm.audio_info.frame_duration = 20;
    feeder_config.priority = 10;
    ESP_RETURN_ON_ERROR(audio_feeder_open(&feeder_config, &s_feeder), TAG, "Failed to open feeder");
    ESP_RETURN_ON_ERROR(audio_processor_mixer_open(s_base_player, s_feeder), TAG, "Failed to open audio mixer");
    ESP_RETURN_ON_ERROR(audio_processor_ramp_control(AUDIO_MIXER_FOCUS_BALANCED), TAG,
                        "Failed to set default mixer focus");
    if (xTaskCreate(feeder_task, "feeder_task", 4096, NULL, 5, &s_feeder_task) != pdPASS) {
        return ESP_FAIL;
    }

    log_status();
    return ESP_OK;
}

void app_main(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    ESP_ERROR_CHECK(app_audio_init());
    ESP_ERROR_CHECK(console_init());

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
