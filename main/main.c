#include "joyinside_log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <errno.h>

#include <esp_err.h>
#include <esp_system.h>
#include <nvs_flash.h>
#include <esp_mac.h>
#include <esp_partition.h>

#include "freertos/freertos.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"

//#include "joyinside_player.h"
#include "audio.h"

#include "esp_efuse.h"

#include "esp_spiffs.h"
#include "esp_ota_ops.h"
#include "esp_image_format.h"

#include "esp_sleep.h"
#include "driver/gpio.h"

#define _USE_MATH_DEFINES
#include <math.h>
#define _USE_MATH_DEFINES

#include "joyinside_event.h"
#include "joyinside_kv.h"

#include "state.h"

#include "wifi_manager.h"


#include "ws_connect.h"

#include "cias_uart_codec.h"
#include "cias_ota.h"
#include "ota.h"

#include "joyinside_timer.h"
#include "joyinside_time.h"

#include "battery.h"
#include "cloud.h"
#include "dev_info.h"
#include "timestamp_calc.h"

#include "uart_handler.h"
#include "protocol.h"
#include "device_timer.h"

#include "version.h"

#include "display_co5300.h"


#define AIOT_PID 14776067


// JOYINSIDE_WAKEUP_EVENT 定义在 cias_uart_codec.h(唤醒源头), 此处共用

void ntp_init();
void ntp_restart(void);
extern bool app_audio_asr_prompt();

typedef enum  {
    JOYINSIDE_SYSTEM_STATUS_WAIT_UART_INFO,    //等待串口信息 APPID+ACCESSKEY+ACCESSSECRET+PID
    JOYINSIDE_SYSTEM_STATUES_NOT_CONFIG,       //未配网
    JOYINSIDE_SYSTEM_STATUES_CONFIGED_NOT_WIFI, //已配网未连WiFi
    JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_AND_INIT, //已配网已连WiFi已初始化
    JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_NOT_CLOUD, //已配网已连WiFi未连云
    JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_CLOUDED,   //已配网已连WiFi已连云
    JOYINSIDE_SYSYTEM_STATUES_UNKONW = 0xFF,   //未知状态
}system_status_t;

typedef struct {
    char *did;
    system_status_t state;
    char *token;
    int fisrt;
    
    bool multi_dialogue;
    uint8_t audio_tts_enable;
    bool audio_enable;

    bool chat;
    bool force_exit;    //显式退出(云端退出事件/MCU停止), 不受"AI在播放"守卫拦截

    joyinside_timer_t *chat_timer;

    int notify_voice_num;

}joyinside_global_t;


#define ERROR_MAX_CONT         9
//static int post_error_cont = 0;
//static void *g_cloud = NULL;
joyinside_global_t *_global = NULL;

bool multi_dialogue_enable(bool enable)
{
    #if 0
    if (set_info_by_key(JOYINSIDE_KV_JOYINSIDE_MUTLI_DIALOG, 
            (char *)&_global->multi_dialogue, sizeof(_global->multi_dialogue)) != JOYINSIDE_OK) {
        joyinside_log_err("Save the dialogue enable(%s) failed", enable?"true":"false");
        return false;
    }
    #endif
    _global->multi_dialogue = enable;
    return true;
}

bool multi_dialogue_is_enable()
{
    return _global?_global->multi_dialogue:true;
}

bool get_chat_status() {
    return _global?_global->chat:false;
}

#define CHAT_TIMEOUT (15*1000)          //15s
#define CHAT_WSS_TIMEOUT (30*(60*1000)) //30m

void reset_chat_timer()
{
    if(_global->chat_timer) {
        //joyinside_timer_stop(_global->chat_timer);
        joyinside_timer_reset(_global->chat_timer, CHAT_WSS_TIMEOUT); 
    }
}

void set_chat_exit_voice_num(int num)
{
    if (_global) {
        _global->notify_voice_num = num;
    }
}

void set_chat_timer(bool value)
{
    if (!get_chat_status()) {
        return;
    }
    if( !_global->chat_timer ) {
        return;
    }
    if (value) {
        _global->force_exit = false;
        joyinside_timer_reset(_global->chat_timer, CHAT_TIMEOUT);
    } else {
        _global->force_exit = true;
        joyinside_timer_reset(_global->chat_timer, 1);
    }
}

extern int audio_book_stop(void);   // 有声书: 会话结束时停播(前向声明, 定义在 joyinside_book.c)

void set_chat_status(bool chat)
{
    if (!_global) {
        return;
    }
    _global->chat = chat;
    protocol_write_talk_status(chat ? UART_CHAT_START : UART_CHAT_OVER);
    if (chat) {
    } else {
        //会话结束(超时/断连/出错/退出): 主动停有声书, 否则 book 任务会残留(卡在等TTS或拉流),
        //空等超时、还可能与重连后的新会话争用播放通道。stop_by_wake=false → book 自行 reset+END 收尾。
        audio_book_stop();
        //半双工: 退出对话时清除上行抑制状态
        cias_hd_block_clear();
        //Clear the input data
        app_audio_record_reset();
        //Clear the output data
        app_audio_play_reset();
        //Notify US673 to exit wakeup so it stops uploading PCM
        cias_message_send(BYLE_CODEC_EXIT_WAKE_UP, DEF_FILL, 0, NULL);
    }
}

static void chat_timeout(joyinside_timer_t *timer, void *param)
{
    if (get_chat_status()) {
        // AI还在说话(US673正在播放云音频), 重置计时器等待播放完成
        // 但显式退出(云端退出事件/MCU停止)必须立即退出, 不受此限制
        if (!_global->force_exit && cias_play_is_active()) {
            joyinside_log_info("chat timeout but AI is still playing, reset timer");
            joyinside_timer_reset(_global->chat_timer, CHAT_TIMEOUT);
            return;
        }
        _global->force_exit = false;
        joyinside_cloud_chat_interrupt();
        set_chat_status(false);
        joyinside_timer_reset(_global->chat_timer, CHAT_WSS_TIMEOUT);

        if (_global && _global->notify_voice_num > 0) {
            char __file[64] = {0x00};
            snprintf(__file, sizeof(__file), "file://v/d/voice_exit_%d.wav",
                    _global->notify_voice_num-1);
            joyinside_log_debug("output file: %s", __file);
            app_audio_play_prompt_wav(__file);
            _global->notify_voice_num = 0;
        } else {
            app_audio_play_prompt_wav("file://v/d/voice_exit.wav");
        }
    } else {
        joyinside_cloud_disconnect();
        joyinside_timer_stop(_global->chat_timer);
    }
}

static void flash_mount_init()
{
    esp_vfs_spiffs_conf_t voice_conf = {
        .base_path = "/v",
        .partition_label = "voice",
        .max_files = 5,
        .format_if_mount_failed = false,
    };

    esp_err_t ret = esp_vfs_spiffs_register(&voice_conf);
    if (ret != ESP_OK) {
        joyinside_log_err("Failed to mount voice SPIFFS (%s)", esp_err_to_name(ret));
    }

    esp_vfs_spiffs_conf_t mcu_conf = {
        .base_path = "/mcu",
        .partition_label = "mcu",
        .max_files = 3,
        .format_if_mount_failed = true,
    };

    ret = esp_vfs_spiffs_register(&mcu_conf);
    if (ret != ESP_OK) {
        joyinside_log_err("Failed to mount mcu SPIFFS (%s)", esp_err_to_name(ret));
        return;
    }

    size_t total = 0, used = 0;
    ret = esp_spiffs_info(voice_conf.partition_label, &total, &used);
    if (ret == ESP_OK) {
        joyinside_log_info("Partition %s size: total: %d, used: %d, free: %d",
                           voice_conf.partition_label,
                           total,
                           used,
                           total - used);
    }
    ret = esp_spiffs_info(mcu_conf.partition_label, &total, &used);
    if (ret == ESP_OK) {
        joyinside_log_info("Partition %s size: total: %d, used: %d, free: %d",
                           mcu_conf.partition_label,
                           total,
                           used,
                           total - used);
    }
}

extern void joyinside_cloud_audio_send_start();
extern void audio_book_on_wake(void);   // 有声书: 唤醒即停播并上报进度
static void wake_up_process(int state, void *arg)
{
    //Clear the input data
    app_audio_record_reset();
    //Clear the output data
    app_audio_play_reset();
    //唤醒即打断: 复位播放归属权, 否则上一段播放(提示音/云)被唤醒打断而US673没回0x020d时,
    //play_owner会永久卡死, 之后云答复音频只缓存不下发, 表现为"用着用着没声音, 需重启"。
    cias_play_reset_owner();
    //半双工: 唤醒(含答复中再喊唤醒词插话)立即解除上行抑制
    cias_hd_block_clear();
    //有声书: 播放中被唤醒 → 停播并上报进度(finish=false), 转入正常对话
    audio_book_on_wake();

    if (wifi_manager_is_connected()) {
        if (joyinside_cloud_is_conneced()) {
            goto wifi_and_joyinside_cloud_ready;
        } else {
            int ret = joyinside_cloud_connect();
            if (ret == JOYINSIDE_OK || ret == JOYINSIDE_ERR_BUSY) {
                 goto wifi_and_joyinside_cloud_ready;
            } else {
                goto wifi_or_cloud_failed;
            }
        }
    } else {
        goto wifi_or_cloud_failed;
    }

wifi_and_joyinside_cloud_ready:
    if (get_chat_status()) {
        // 唤醒即告知智能体"用户插话"(barge-in), 由智能体据话音意图决定停/续书(实验C配套: 设备不再擅自上报停播)。
        joyinside_cloud_chat_interrupt();
        app_audio_play_prompt_wav("file://v/d/I_here2.wav");
        set_chat_timer(true);
    } else {
        // 仅热连接(WS已连上)时才直接发会话初始化; 冷连接(刚发起异步连接, 尚未连上)时这里发必失败(-1),
        // 且 WS 真正连上时 joyinside_cloud_connected() 会补发, 故跳过, 避免无谓的 -1 报错。
        if (joyinside_cloud_is_conneced()) {
            joyinside_cloud_chat_update();
        }
        set_chat_status(true);
        set_chat_timer(true);
        app_audio_play_prompt_wav("file://v/d/I_comeon.wav");
    }
    return;

wifi_or_cloud_failed:
    app_audio_play_prompt_wav("file://v/d/wifi_connect_failed.wav");
    //app_audio_play_prompt_wav("http://www.voiptroubleshooter.com/open_speech/american/OSR_us_000_0010_8k.wav");
    set_chat_status(false);
    return;
}

void print_mem(char *msg)
{
#if 0
    joyinside_log_info("%s meminfo: INTERNAL free=%u largest=%u | DMA free=%u largest=%u | SPIRAM free=%u | stack_hwm=%u", msg,
            heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
            heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
            heap_caps_get_free_size(MALLOC_CAP_DMA),
            heap_caps_get_largest_free_block(MALLOC_CAP_DMA),
            heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
            uxTaskGetStackHighWaterMark(NULL));
#endif
}

extern void print_tasks_info(void);
void print_task(char *msg)
{
    //print_tasks_info();
#if 0
    char task_stats_buffer[400] = {0x00};
    // 1. 获取任务状态列�?
    joyinside_log_info("%s --- task info.", msg);
    printf("\n--- Task Status Overview ---\n");
    printf("Name\tStatus\tPrio\tStack\tCore#\n"); // 标题�?
    vTaskList(task_stats_buffer);
    task_stats_buffer[399] = '\0';
    printf("%s", task_stats_buffer);
#else
    #if 0
    char run_time_stats_buffer[900] = {0x00};
    // 2. 获取任务CPU占用率统�?
    printf("\n--- CPU Usage Statistics ---\n");
    printf("Task Name\tAbs Time\t%%Usage\n"); // 标题�?
    vTaskGetRunTimeStats(run_time_stats_buffer);
    run_time_stats_buffer[899] = '\0';
    printf("%s", run_time_stats_buffer);
    #endif
#endif
}

#define GLOBAL_TIMER_RESET_SEC 10

static void global_timer(joyinside_timer_t *timer, void *param)
{
    print_mem("timer");
    print_task("timer");

    req_notify_all(GLOBAL_TIMER_RESET_SEC);
    joyinside_timer_reset(timer, 10*1000);

}

static void joyinside_info_check(int event, void *params)
{
    info_status_t state = devinfo_check();
    switch ( state ) {
    case JOYINSIDE_INFO_STATE_SUCCESS:
        joyinside_log_info("The devinfo all ready, start to connect wifi and cloud.");
        joyinside_set_event(JOYINSIDE_EVENT_START_WIFI_CONNECT);
        //set_system_status(JOYINSIDE_SYSTEM_STATUES_CONFIGED_NOT_WIFI);
        break;

    case JOYINSIDE_INFO_STATE_NOT_WIFI:
        joyinside_log_info("The devinfo not the wifi infomart. start ble configure.");
        joyinside_set_event(JOYINSIDE_EVENT_START_BLE);
        //set_system_status(JOYINSIDE_SYSTEM_STATUES_NOT_CONFIG);
        break;

    case JOYINSIDE_INFO_STATE_NOT_XIOT_INFO: //need bind or disable XioT
        joyinside_log_info("Not find the xiot info.");
        joyinside_set_event(JOYINSIDE_EVENT_START_BLE);
        //set_system_status(JOYINSIDE_SYSTEM_STATUES_NOT_CONFIG);
        break;

    case JOYINSIDE_INFO_STATE_NOT_JOYINSIDE_INFO:
    case JOYINSIDE_INFO_STATE_NOT_XIOT_PID:
        joyinside_log_info("The system not has the runing info. Wait uart info.");
        set_system_status(JOYINSIDE_SYSTEM_STATUS_WAIT_UART_INFO);
        break;
#if 0
    case JOYINISDE_INFO_STATE_NOT_BOTID:
        joyinside_log_info("Not find the botid, start to proper init.");
        joyinside_set_event(JOYINSIDE_EVENT_PROPARE_INIT);
        break;
#endif
    case JOYINSIDE_INFO_STATE_NOT_DID:
    case JOYINSIDE_INFO_STATE_UNKONW:
    default:
        joyinside_log_err("Error in info check(%d), Please check the system log. And restart it.", state);
        // board_enable removed: US673 mode, no local codec board to disable
        esp_restart();
        break;    
    }
    return;
}

extern void joyinside_cloud_event(int event, void *usr_ptr);

static void wifi_connect_start(int event, void *params)
{
    wifi_manager_init();  
    joyinside_cloud_init(joyinside_cloud_event, NULL);
    joyinside_iot_cloud_init();    

    if (wifi_manager_is_connected() || wifi_manager_is_connecting()) {
        return;
    }
    if (_global->fisrt)
        app_audio_play_prompt_wav("file://v/d/wifi_connecting.wav");

    char ssid[32] = {0x00}, psk[64] = {0x00};
    if (get_info_by_key(JOYINSIDE_KV_SSID, ssid, sizeof(ssid)) != JOYINSIDE_OK) {
        joyinside_log_warn("Get the wifi ssid error int wifi connect start.");
        joyinside_set_event(JOYINSIDE_EVENT_INFO_CHECK);
        return;
    }
    int ret = get_info_by_key(JOYINSIDE_KV_PSK, psk, sizeof(psk));
    
    //TBD. check the connect reset to set the event.
    wifi_manager_connect(ssid, (ret == JOYINSIDE_OK) ? psk : NULL);

    set_system_status(JOYINSIDE_SYSTEM_STATUES_CONFIGED_NOT_WIFI);

    return;
}

static void wifi_connect_stop(int event, void *params)
{
    joyinside_log_info("Stop the wifi connect.");
    wifi_manager_disconnect();
    return;
}

extern void ble_stop();
void ble_config_timeout(joyinside_timer_t *t, void *p)
{
    joyinside_log_err(" BLE configure timeout.");
    set_system_status(JOYINSIDE_SYSYTEM_STATUES_UNKONW);

    //ble_stop();
    joyinside_set_event(JOYINSIDE_EVENT_STOP_BLE);
    joyinside_timer_stop(t);
    app_audio_play_prompt_wav("file://v/d/wifi_connect_failed.wav");
}

extern void ble_start(unsigned char mac[6], char *did, uint32_t pid, uint16_t model_id, joyinside_timer_t *timer);
static void ble_config_start(int event, void *params)
{
    if (_global->state == JOYINSIDE_SYSTEM_STATUES_NOT_CONFIG) {
        return;
    }
    app_audio_play_prompt_wav("file://v/d/please_connect.wav");

    print_mem("ble start 1");
    unsigned char btmac[6] = {0x00};
    ESP_ERROR_CHECK(esp_read_mac(btmac, ESP_MAC_BT));
    uint32_t pid = 0;
    uint16_t model_id = 0;
    if (get_info_by_key(JOYINSIDE_KV_DEV_PID, (char *)&pid, sizeof(pid)) != JOYINSIDE_OK) {
        joyinside_log_err("Get device pid in start ble configure.");
    }
    if (get_info_by_key(JOYINSIDE_KV_DEV_MODEL_ID, (char *)&model_id, sizeof(model_id)) != JOYINSIDE_OK ) {
        joyinside_log_warn("Get device model id error.");
    }
    #define CONFIG_TIMEOUT_SEC (30*60)
    joyinside_timer_t *config_timer = joyinside_timer_create("conf_timer", CONFIG_TIMEOUT_SEC * 1000, ble_config_timeout, NULL);
    if (!config_timer) {
        joyinside_log_err("Create config timeout timer failed.");
    }

    ble_start(btmac, global_get_did(), pid, model_id, config_timer);
    print_mem("ble start 2");
    set_system_status(JOYINSIDE_SYSTEM_STATUES_NOT_CONFIG);
    _global->fisrt = 1;
    return;
}

static void ble_config_stop(int event, void *params)
{
    joyinside_log_info("Stop ble server.");
    ble_stop();
}

static void net_ready(int event, void *params)
{
    if (event == JOYINSIDE_EVENT_NTP_SYNC_SUCCESS) {
        protocol_write_time(NULL, 0, NULL);
    } else {
        ntp_restart();
        #define TIMESTAMP_LIMIT 1750219200 //2025.6.18 12:00:00
        uint64_t timestamp = joyinside_get_timestamp_sec();
        if (timestamp < TIMESTAMP_LIMIT) {
            joyinside_log_warn("Not the time, wait the ntp time.");   
            return;
        }
    } 

    if (_global->state == JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_CLOUDED ||
        _global->state >= JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_AND_INIT) {
        //do nothing.
        joyinside_log_debug("net ready but not do something, status: %d", _global->state);
        return;
    }
    
    //WIFI Ready
    set_system_status(JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_AND_INIT);
    joyinside_set_event(JOYINSIDE_EVENT_PROPARE_INIT);
    return;
}

static void connect_cloud()
{
    if (joyinside_iot_cloud_is_connected()) {
        return;
    }
    set_system_status(JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_NOT_CLOUD);
    //Start to connect IOT
    if (joyinside_iot_cloud_start() != JOYINSIDE_OK) {
        joyinside_set_event(JOYINSIDE_EVENT_INFO_CHECK);
    }

    //Start to connect JoyInside AI cloud
    int ret = joyinside_cloud_connect();
    if (ret == JOYINSIDE_ERR_INVALID_ARG) {
        joyinside_set_event(JOYINSIDE_EVENT_INFO_CHECK); 
    } 
}

#define REQUESET_TRY_MAX 3
#define TMP_MAX_LEN 1024
extern int request_public_config(char *url, char **devcert_url);
extern int request_dev_cert(char *token, char *url);
extern int request_botid(char *acccesskey_id, char *accesskey_secert, char *did, char *vendorid);
void prepare_init_task(void *p)
{
    int n_event = -1, try_times = 0;;
    char *dev_cert_url = NULL;
    char *tmp = (char *)heap_caps_malloc(TMP_MAX_LEN, MALLOC_CAP_SPIRAM);
    if ( !tmp ) {
        joyinside_log_err("OOM at alloc(%d) url buffer int prepare init.", TMP_MAX_LEN);
        //usleep(10);
        vTaskDelay(pdMS_TO_TICKS(500));
        n_event = JOYINSIDE_EVENT_PROPARE_INIT;
        goto prepare_init_task_end;
    }

    //request iot info
    if ((get_info_by_key(JOYINSIDE_KV_ACCESS_POINT_URL, tmp, TMP_MAX_LEN) != JOYINSIDE_OK) ||
        (get_info_by_key(JOYINSIDE_KV_DEV_DID, tmp, TMP_MAX_LEN) != JOYINSIDE_OK) ||
        (get_info_by_key(JOYINSIDE_KV_DEV_CERT, tmp, TMP_MAX_LEN) != JOYINSIDE_OK) ||
        (get_info_by_key(JOYINSIDE_KV_DEV_PRIVATE_KEY, tmp, TMP_MAX_LEN) != JOYINSIDE_OK)) {

            memset(tmp, 0x00, TMP_MAX_LEN);
        if (get_info_by_key(JOYINSIDE_KV_CONFIG_REQUEST_URL, tmp, TMP_MAX_LEN) != JOYINSIDE_OK) {
            joyinside_log_err("Get config request url error.");
            n_event = JOYINSIDE_EVENT_INFO_CHECK;//not find bind info, jump the info check
            goto prepare_init_task_end;
        }
        print_mem("init task");
        try_times = 0;
        while ( try_times++ < REQUESET_TRY_MAX) {
            if (request_public_config(tmp, &dev_cert_url) == JOYINSIDE_OK ) {
                break;
            }
        }
        if (dev_cert_url == NULL) {
            joyinside_log_err("Request public config error.");
            n_event = JOYINSIDE_EVENT_PROPARE_INIT;
            goto prepare_init_task_end;
        }
        joyinside_log_info("Request dev_cert_url: %s", dev_cert_url?dev_cert_url:"NULL");

        if (dev_cert_url && global_get_cert_token()) {
            joyinside_log_debug("Need to request dev cert.");
            if (request_dev_cert(global_get_cert_token(), dev_cert_url) != JOYINSIDE_OK) {
                joyinside_log_err("Failed to request the dev cert");
                n_event = JOYINSIDE_EVENT_PROPARE_INIT;
                goto prepare_init_task_end;
            }
        } else {
            joyinside_log_err("not the dev_cert_url or token.");
            n_event = JOYINSIDE_EVENT_INFO_CHECK;//not find bind info, jump the info check
            goto prepare_init_task_end;
        }

        print_mem("init task2");
    }
    #if 1
    //request bot id
    if (get_info_by_key(JOYINSIDE_KV_JOYINSIDE_BOTID, tmp, TMP_MAX_LEN) != JOYINSIDE_OK) {
        char accesskey_id[64] = {0x00}, accesskey_secert[64] = {0x00}, vendorid[32] = {0x00};
        if (get_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_ID, accesskey_id, sizeof(accesskey_id)) != JOYINSIDE_OK) {
            joyinside_log_err("Get accesskey_id error.");
            n_event = JOYINSIDE_EVENT_INFO_CHECK; //not find bind info, jump the info check
            goto prepare_init_task_end;
        }
        if (get_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_SECERT, accesskey_secert, sizeof(accesskey_secert)) != JOYINSIDE_OK) {
            joyinside_log_err("Get accesskey_id error.");
            n_event = JOYINSIDE_EVENT_INFO_CHECK; //not find bind info, jump the info check
            goto prepare_init_task_end;
        }
        if (get_info_by_key(JOYINSIDE_KV_JOYINSIDE_VENDORID, vendorid, sizeof(vendorid)) != JOYINSIDE_OK ) {
            joyinside_log_err("Get accesskey_id error.");
            n_event = JOYINSIDE_EVENT_INFO_CHECK; //not find bind info, jump the info check
            goto prepare_init_task_end;
        }
        try_times = 0;
        while (try_times++ < REQUESET_TRY_MAX) {
            if (request_botid(accesskey_id, accesskey_secert, global_get_did(), vendorid) == JOYINSIDE_OK) {
                break;
            }
            joyinside_log_err("Request botid %d times error.", try_times);
        }
        if (get_info_by_key(JOYINSIDE_KV_JOYINSIDE_BOTID, tmp, TMP_MAX_LEN) != JOYINSIDE_OK) {
            joyinside_log_err("Request botid error.");
            n_event = JOYINSIDE_EVENT_PROPARE_INIT;
            goto prepare_init_task_end;
        }
    }
    #endif

    n_event = JOYINSIDE_EVENT_CONNECT_CLOUD;
    if (_global->fisrt) {
        app_audio_play_prompt_wav("file://v/d/net_connect_success.wav");
        _global->fisrt = 0;
    }

prepare_init_task_end:
    if (tmp) {
        heap_caps_free(tmp);
    }
    if (n_event != -1) {
        joyinside_set_event(n_event);
    }
    if (dev_cert_url) {
        free(dev_cert_url);
    }
    vTaskDelete(NULL);
    return;
}

static void joyinside_prepare_init(int event, void *params)
{
    print_mem("joyinside_prepare_init");
#if 0
    prepare_init_task(NULL);
#else
#define INIT_TASK_STACK (8*1024)  
   // int ret = xTaskCreate(prepare_init_task, "init_task", INIT_TASK_STACK, NULL, 4, NULL);
    int ret = xTaskCreatePinnedToCoreWithCaps(prepare_init_task, "init_task", 
            4 * 1024, NULL, 4, NULL, tskNO_AFFINITY, MALLOC_CAP_INTERNAL);
    if (ret != pdPASS) {
        print_mem("init task failed");
        joyinside_log_err("Create proare init task error: %d", ret);
    }
    print_mem("joyinside_prepare_init 2");
    return;
#endif
}

// ---- joyinside WS 掉线自动重连(有界+退避) ----
// 背景(见 ai_docs/debug-no-pong.md 定论): no-PONG 掉线经硬证据(lwIP ip.drop 不涨 + 同期 CDN/xcp 收发正常)
// 已排除设备侧, 是外部(路由器NAT/上游/服务端)单掐 joyinside 这一条连接的瞬时事件, 设备无 bug 可修。
// 故掉线后自动重连+等服务端重推续播是正当处理; 但必须有界+退避, 否则网络真断时会反复重连刷屏(见 lessons.md)。
#define RECONNECT_MAX 5                 // 最多重试次数, 超过判网络真断→放弃(回落到"网络失败"提示音)
static int _reconnect_attempts = 0;     // 已发起的重连次数(成功即清零)
static bool _reconnecting = false;      // 正处于重连周期(掉线→重连中, 未成功也未放弃)
static joyinside_timer_t *_reconnect_timer = NULL;

extern int joyinside_cloud_connect();
extern int joyinside_cloud_disconnect();

// 供有声书查询: 重连进行中时, book 不应因心跳发送失败而自我终止(让重连去决定命运:
// 成功→书继续; 放弃→由 set_chat_status(false)→audio_book_stop 停书)。见 joyinside_book.c 心跳失败分支。
bool joyinside_reconnecting(void)
{
    return _reconnecting;
}

static void do_reconnect_cb(joyinside_timer_t *timer, void *param)
{
    (void)timer; (void)param;
    // 反馈式 bounce 守卫(评审P1): 若在本定时器触发前 WS 已经连上(上一次 connect 成功 / CONNECTED 事件已到),
    // 就不要再 disconnect+connect —— 否则会亲手掐掉刚恢复的健康连接; 且 disconnect 经事件派发又产生一次
    // DISCONNECTED → 再 schedule 一个重连定时器 → 每几秒自我 bounce 一次。已连上则清态收手即可。
    if (joyinside_cloud_is_conneced()) {
        _reconnect_attempts = 0;
        _reconnecting = false;
        return;
    }
    _reconnect_attempts++;
    joyinside_log_info("joyinside reconnect attempt %d/%d", _reconnect_attempts, RECONNECT_MAX);
    joyinside_cloud_disconnect();   // 先干净关闭上一条(幂等), 再重新 start
    joyinside_cloud_connect();      // 异步: 成功→CONNECTED, 失败→ERROR/DISCONNECTED 再进 schedule_reconnect
}

// 掉线入口(ERROR/DISCONNECTED)统一调此: 退避重排一次重连; 超过上限则放弃并回落原行为。
// ERROR 与 DISCONNECTED 在一次掉线里会先后各触发一次, 二者都只是 reset 同一个定时器(幂等),
// 实际重连计数只在 do_reconnect_cb 里 +1, 不会因双事件翻倍。
static void schedule_reconnect(void)
{
    if (!get_chat_status()) {
        return;   // 空闲(非会话)掉线: 不重连, 与原逻辑一致
    }
    if (_reconnect_attempts >= RECONNECT_MAX) {
        // 网络真断: 放弃重连, 回落到原 connect_err 行为(停会话/停书 + 提示音), 不再循环(防风暴)
        joyinside_log_err("joyinside reconnect gave up after %d tries", _reconnect_attempts);
        _reconnect_attempts = 0;
        _reconnecting = false;
        set_chat_status(false);
        joyinside_timer_stop(_global->chat_timer);
        app_audio_play_prompt_wav("file://v/d/wifi_connect_failed.wav");
        return;
    }
    _reconnecting = true;   // 进入/维持重连周期: book 心跳失败期间不自我终止(等重连成功续播 或 放弃时被停)
    // 退避: 2s,4s,8s,16s,30s(封顶)
    uint32_t backoff = 2000u << _reconnect_attempts;
    if (backoff > 30000u) backoff = 30000u;
    // 重连期间停 chat_timer, 否则 15s 会话静默超时会抢先 set_chat_status(false) 把会话+书毙了
    joyinside_timer_stop(_global->chat_timer);
    if (!_reconnect_timer) {
        _reconnect_timer = joyinside_timer_create("reconn", backoff, do_reconnect_cb, NULL);
    } else {
        joyinside_timer_reset(_reconnect_timer, backoff);
    }
    joyinside_log_info("joyinside schedule reconnect in %ums (attempt %d)", (unsigned)backoff, _reconnect_attempts);
}

static void joyinside_cloud_connected(int event, void *params)
{
    //joyinside_cloud_audio_send_start();
    joyinside_log_info("joyinside cloud connected.");
    // 重连成功: 清零重试计数, 恢复会话静默计时(重连期间被 schedule_reconnect 停掉了)。
    // 续播由服务端在握手后重推 AUDIO_BOOK_PLAY 驱动(设备无"请求播书"上行, 见 joyinside_book.c)。
    _reconnect_attempts = 0;
    _reconnecting = false;
    if (_reconnect_timer) joyinside_timer_stop(_reconnect_timer);   // 连上后停掉尚未触发的重连定时器, 消除"已连上却仍有待触发重连"的残留态 → 防其 fire 后 bounce(评审P1)
    if (get_chat_status() && _global->chat_timer) {
        joyinside_timer_reset(_global->chat_timer, CHAT_TIMEOUT);
    }
    joyinside_cloud_chat_update();
}

static void joyinside_cloud_disconnected(int event, void *params)
{
    joyinside_cloud_disconnect();
    // 断连即本轮云播放被中断: 复位播放状态机并清下行缓冲。否则连接在云播放中(PLAY_CLOUD)掉线时,
    // 断连路径不收尾, _g.play 永久卡在非IDLE → cias_play_is_active() 恒真 → chat_timeout 每次都
    // 只重置计时不退出 → chat_status 恒真 → 持续重连且永等不到新的0x020d复位, 表现为反复重连
    // 无法自愈、需断电重启。仅在确有播放/缓存残留时清理, 空闲断连不向US673发多余STOP。
    // 但有声书例外: 掉线时 book 任务并未停(CDN 独立连接照拉、US673 照播), ring 里还缓着~十几秒音频,
    // 正好盖住重连间隙。此时若清 ring+发END, 反而造成 underrun 无声(~1-2s)+丢几秒已缓冲的书内容。
    // 故有声书播放中掉线不动播放缓冲, 让它无缝续播; 只对云TTS(答复已被打断)做清理。
    if (cias_play_is_active() && !cias_play_is_book()) {
        cias_play_data_reset();
        cias_send_play_data_end();
    }
    // 原为 if(chat_status) joyinside_cloud_connect() 立即重连一次; 改为有界+退避重连(防风暴)
    schedule_reconnect();
}

static void joyinside_cloud_connect_err(int event, void *paams)
{
    // 原为直接 set_chat_status(false)+提示音放弃(一次抖动=永久判死)。
    // 改为交给 schedule_reconnect: 先退避重连, 连续 RECONNECT_MAX 次失败才回落到原放弃行为。
    schedule_reconnect();
}

static void xiot_cloud_connected(int event, void *params)
{
    set_system_status(JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_CLOUDED);
    //app_audio_play_prompt_wav("file://v/d/net_connect_success.wav");
}

static void xiot_cloud_disconnected(int event, void *params)
{
    set_system_status(JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_NOT_CLOUD);
    //app_audio_play_prompt_wav("file://v/d/net_connect_success.wav")
}

static void system_reboot(int event, void *params)
{
    esp_restart();
}

extern void protocol_reset_notify(void);

static void system_reset(int event, void *params)
{
    protocol_reset_notify();//uart send the reset notify
    joyinside_kv_del(JOYINSIDE_KV_SSID);
    joyinside_kv_del(JOYINSIDE_KV_PSK);
    joyinside_kv_del(JOYINSIDE_KV_JOYINSIDE_BOTID);
    joyinside_kv_del(JOYINSIDE_KV_DEV_VOL);
    joyinside_kv_del(JOYINSIDE_KV_TIMER_CONFIG);   // 修: 原漏删定时器配置, 致恢复出厂重启后又加载旧定时器并全量上报, app仍显示已删的定时器

    app_audio_play_prompt_wav("file://v/d/reset.wav");
    vTaskDelay(1500/portTICK_PERIOD_MS);
    esp_restart();
}

/**
 * @brief 进入深度睡眠，由触摸 INT(IO2) 低电平唤醒。
 *
 * IO2 是触摸芯片的中断脚，归显示模块管理：唤醒脚的 RTC/ext1 配置统一放在
 * display_co5300_touch_set_wakeup() 一处，避免在多处重复维护同一段代码。
 * 本函数只负责：关 US673 → 关屏断电 → 配唤醒源 → 进睡眠。
 *
 * 注意：唤醒后芯片完全复位，从 app_main() 重新开始；IO2 会在 display_co5300_init()
 * 里自动从“唤醒脚”切回“下降沿中断脚”，无需在这里手动恢复。
 */
void board_dcdc_5v_enable(bool on);   // 定义在本文件后面，这里前向声明供 enter_deep_sleep 调用
void enter_deep_sleep(void)
{
    cias_us673_power_off();                 // 关 US673
#ifdef CONFIG_JOYINSIDE_LCD_CO5300_ENABLE
    display_co5300_screen_off();            // 关显示+断 VBAT + 触摸进双击手势(深睡也双击唤醒)
    display_co5300_touch_set_wakeup();      // IO2 → ext1 低电平唤醒源（双击拉低 INT → 唤醒=复位重启）
#endif
    board_dcdc_5v_enable(false);            // 关 5V 升压(IO8)，升压芯片待机 <1uA(只喂外设/SPK，不影响 VCC/ESP32)
    esp_deep_sleep_start();                 // 进入深度睡眠
}

// 主板 5V DCDC 使能 (原理图 SCH_ZYXM2604-01: ESP模组脚12 = IO8 = DCDC_5V_EN, 高有效)
// 该 5V 为下游 (SPK 功放/MIC/US673 等) 供电, 必须在使用音频前拉高使能
#define BOARD_DCDC_5V_EN_PIN  GPIO_NUM_8

void board_dcdc_5v_enable(bool on)
{
    gpio_config_t io_conf = {
        .pin_bit_mask = 1ULL << BOARD_DCDC_5V_EN_PIN,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io_conf);
    gpio_set_level(BOARD_DCDC_5V_EN_PIN, on ? 1 : 0);
}

// us673 volume 100 levels (dB-uniform), 0~100 passthrough via cias_set_volume
#define PLAYER_DEFAULT_VOLUME 80

struct event_hander {
    int event;
    joyinside_event_cb_t event_cb;
};

struct event_hander events[] = {
    {JOYINSIDE_EVENT_INFO_CHECK,                joyinside_info_check},          //验证设备信息
    {JOYINSIDE_EVENT_START_WIFI_CONNECT,        wifi_connect_start},            //开始连接WIFI
    //{JOYINSIDE_EVENT_WIFI_CONNECTING,         NULL},                          //WIFI正在连接，不处理
    //{JOYINSIDE_EVENT_WIFI_CONNECTED,          NULL},                          //WIFI连接成功不处�?
    {JOYINSIDE_EVENT_PROPARE_INIT,              joyinside_prepare_init},        //设备初始化准�?
    {JOYINSIDE_EVENT_WIFI_NET_READY,            net_ready},                     //获取IP和一切正常后，开始连接正常业务逻辑处理
    {JOYINSIDE_EVENT_NTP_SYNC_SUCCESS,          net_ready},                     //获取NTP时间成功
    {JOYINSIDE_EVENT_CONNECT_CLOUD,             connect_cloud},                 //
    {JOYINSIDE_EVENT_XIOT_CLOUD_CONNECTED,      xiot_cloud_connected},
    {JOYINSIDE_EVENT_XIOT_CLOUD_DISCONNECT,     xiot_cloud_disconnected},
    {JOYINSIDE_EVENT_AI_CLOUD_CONNECTED,        joyinside_cloud_connected},
    {JOYINSIDE_EVENT_AI_CLOUD_DISCONNECT,       joyinside_cloud_disconnected},
    {JOYINSIDE_EVENT_AI_CLOUD_CONNECT_ERR,      joyinside_cloud_connect_err},
    //{JOYINSIDE_EVENT_WIFI_CONNECT_FAILED,     NULL},                          //WIFI连接失败，不处理，由WIFI模块继续重连
    {JOYINSIDE_EVENT_STOP_WIFI,                 wifi_connect_stop},             //停止和断开WIFI连接
    {JOYINSIDE_EVENT_START_BLE,                 ble_config_start},              //开始启动ble server
    {JOYINSIDE_EVENT_STOP_BLE,                  ble_config_stop},               //停止BLE Server
    {JOYINSIDE_EVENT_REBOOT,                    system_reboot},                 //系统重启
    {JOYINSIDE_EVENT_RESET,            system_reset},                  //设备重置

};

char *global_get_did()
{
    if (!_global) {
        return NULL;
    }

    if (_global->did) 
        return _global->did;
    
    char did[32] = {0x00};
    if (get_info_by_key(JOYINSIDE_KV_DEV_DID, did, sizeof(did)) == JOYINSIDE_OK) {
        _global->did = strdup(did);
    }

    return _global->did;
}

int global_set_did(char *did)
{
    if (!did) {
        return JOYINSIDE_ERR_INVALID_ARG;
    }
    char *old_did = global_get_did();
    if (did && old_did && 
        (strlen(did) == strlen(old_did)) && 
        (strncmp(old_did, did, strlen(did)) == 0)) {
        return JOYINSIDE_OK;
    }

    if (_global) {
        if ( _global->did ) {
            free(_global->did);
            _global->did = NULL;
        }
        _global->did = strdup(did);
    }
    return set_info_by_key(JOYINSIDE_KV_DEV_DID, did, strlen(did));
}

char *global_get_cert_token()
{
    if (_global) {
        return _global->token;
    }
    return NULL;
}

int global_set_cert_token(char *token)
{
    if (!token) {
        return JOYINSIDE_ERR_INVALID_ARG;
    }
    if (!_global) {
        return JOYINSIDE_ERR_NOT_INIT;
    }
    if (_global->token) {
        free(_global->token);
        _global->token = NULL;
    }
    _global->token = strdup(token);
    return JOYINSIDE_OK;
}
void global_free_token()
{
    if (_global && _global->token) {
        free(_global->token);
        _global->token = NULL;
    }
    return;
}

int get_system_status()
{
    return _global?_global->state:0xFF;
}

void set_system_status(int status)
{
    if (_global && _global->state != status) {
        joyinside_log_info("System status: %d", status);
        _global->state = status;
        protocol_write_model_status(NULL, 0, NULL);
    }
}

void *psram_malloc(size_t sz)
{
    return heap_caps_malloc(sz, MALLOC_CAP_SPIRAM);
}

// 有声书(joyinside_book.c)
extern int  audio_book_play(void);
extern int  audio_book_stop(void);
extern void audio_book_on_wake(void);

void joyinside_cloud_event(int state, void *usr_ptr)
{
    switch (state)
    {
    case JOYINSIDE_CLOUD_CLIENT_EVENT_INIT:
    break;
    case JOYINSIDE_CLOUD_CLIENT_EVENT_INFO_CHECK:
        joyinside_set_event(JOYINSIDE_EVENT_INFO_CHECK);
    break;
    case JOYINSIDE_CLOUD_CLIENT_EVENT_CONNETTINT:
    break;
    case JOYINSIDE_CLOUD_CLIENT_EVENT_CONNECTED:
        joyinside_set_event(JOYINSIDE_EVENT_AI_CLOUD_CONNECTED);
        //set_talk_status(1);
        //protocol_write_talk_status(NULL, 0, NULL);
    break;
    case JOYINSIDE_CLOUD_CLIENT_EVENT_DISCONNECTED:
        joyinside_set_event(JOYINSIDE_EVENT_AI_CLOUD_DISCONNECT);
    break;
    case JOYINSIDE_CLOUD_CLIENT_EVENT_ERROR:
        joyinside_set_event(JOYINSIDE_EVENT_AI_CLOUD_CONNECT_ERR);
    break;
    case JOYINSIDE_CLOUD_CHAT_INTERRUPT:
    break;
    case JOYINSIDE_CLOUD_CHAT_EXIT:

        //set_capture_status(0);
        
        joyinside_cloud_audio_send_stop();

        app_audio_record_reset();
        app_audio_play_reset();
        
        set_chat_exit_voice_num(0);
        set_chat_timer(false);
        
    break;
    case JOYINSIDE_CLOUD_TTS_COMPLETE:
        if (get_chat_status()) {
            // 标记云答复已全部下发(单/多轮都需要): 之后环形缓冲播空即发0x020c收尾结束播放;
            // 在此之前若分段合成出现间隙欠载, 由CIAS层喂静音帧维持播放会话(防US673停拉取)。
            cias_cloud_tts_done();
        }
    break;
    case JOYINSIDE_CLOUD_CHAT_ASR:
    break;
    case JOYINISDE_CLOUD_CHAT_ASR_FINAL:
        if (get_chat_status()) {
            app_audio_asr_prompt();
            if (!multi_dialogue_is_enable()) {
                // 半双工: 用户问完即进入抑制, AI答复期间丢弃上行, 不可被语音打断
                cias_hd_block_begin();
            }
        }
        break;
    case JOYINSIDE_CLOUD_BOOK_PLAY:
        // 有声书开播(下行 AUDIO_BOOK_PLAY): 等串场词TTS播完后拉流播放正文, 并起心跳
        audio_book_play();
        break;
    case JOYINSIDE_CLOUD_BOOK_STOP:
        // 有声书停播(下行 AUDIO_BOOK_STOP): 中止播放并上报进度
        audio_book_stop();
        break;
    default:
    break;

#if 0
    case JOYINSIDE_CLOUD_EVENT_INIT:
        break;
    case JOYINSIDE_CLOUD_EVENT_INFO_CHECK:
        joyinside_set_event(JOYINSIDE_EVENT_PROPARE_INIT);
        break;
    case JOYINSIDE_AI_CLOUD_STATE_START_CONNECT:
        //joyinside_set_event(JOYINSIDE_EVENT_AI_CLOUD_CONNECTED);
        break;
    case JOYINSIDE_AI_CLOUD_STATE_CONNECT_SUCCESS:
        joyinside_set_event(JOYINSIDE_EVENT_AI_CLOUD_CONNECTED);
        //set_talk_status(1);
        protocol_write_talk_status(UART_CHAT_START);
        break;
    case JOYINSIDE_AI_CLOUD_STATE_DISCONNECT:
    case JOYINSIDE_AI_CLOUD_STATE_DISCONNECT_NOTICY_0:
    case JOYINSIDE_AI_CLOUD_STATE_DISCONNECT_NOTICY_1:

        joyinside_set_event(JOYINSIDE_EVENT_AI_CLOUD_DISCONNECT);
        set_talk_status(0);
        protocol_write_talk_status(UART_CHAT_OVER);

        if (state == JOYINSIDE_AI_CLOUD_STATE_DISCONNECT) {
            app_audio_play_prompt_wav("file://v/d/voice_exit.wav");
        }
        else {
            char __file[64] = {0x00};
            snprintf(__file, sizeof(__file), "file://v/d/voice_exit_%d.wav", 
                    state-JOYINSIDE_AI_CLOUD_STATE_DISCONNECT_NOTICY_0);
            joyinside_log_debug("output file: %s", __file);
            app_audio_play_prompt_wav(__file);
        }
        break;
    case JOYINSIDE_AI_CLOUD_STATE_WANT_CLOSE:
        joyinside_set_event(JOYINSIDE_EVENT_AI_CLOUD_WANT_DISCONNECT);
        break;
    default:
        break;
#endif
    }
}

void joyinside_set_vol(int vol)
{
    if (set_info_by_key(JOYINSIDE_KV_DEV_VOL, (char *)&vol, sizeof(int)) == JOYINSIDE_OK) {
        cias_set_volume((uint8_t)vol);
    }
}

static void set_default_vol()
{
    int vol = PLAYER_DEFAULT_VOLUME;
    if (get_info_by_key(JOYINSIDE_KV_DEV_VOL, (char *)&vol, sizeof(int)) == JOYINSIDE_OK) {
        cias_set_volume((uint8_t)vol);
    } else {
        cias_set_volume(PLAYER_DEFAULT_VOLUME);
    }
}

#define AUDIO_SAMPLE_RATE 16000
#define AUDIO_CHANNEL_BITS 16

#ifdef CONFIG_VENDOR_DEMO
extern void set_default_product_info();
extern void botton_init();
#endif

void app_main(void)
{
    // 最先使能主板 5V DCDC (IO8), 为 SPK/MIC/US673 等下游电路供电
    board_dcdc_5v_enable(true);

    // 检查是否从deep-sleep唤醒(IO2)
    esp_sleep_wakeup_cause_t wakeup_reason = esp_sleep_get_wakeup_cause();
    joyinside_log_info("wakeup reason: %d", wakeup_reason);
    if (wakeup_reason == ESP_SLEEP_WAKEUP_EXT1) {
        joyinside_log_info("Wakeup from deep sleep by touch IO2, power on US673");
        cias_us673_power_on();
        // IO2 的 RTC hold 释放与“切回下降沿中断脚”由 display_co5300_init() 统一处理，这里不再重复
    }

    joyinside_log_info("Joyinside S3 model version: %s", FIRM_VERSION);

    TaskHandle_t main_task_handle = xTaskGetCurrentTaskHandle();
    vTaskPrioritySet(main_task_handle, 12);

    _global = (joyinside_global_t *)malloc(sizeof(joyinside_global_t));
    if (!_global) {
        print_mem("OOM global");
        joyinside_log_err("OOM at alloc global information.\n");
        return;
    }

    print_mem("_global");
    memset(_global, 0x00, sizeof(joyinside_global_t));

    _global->notify_voice_num = -1;

#ifdef CONFIG_VENDOR_DEMO
    botton_init();
#endif

#ifdef CONFIG_JOYINSIDE_LCD_NV3002B_ENABLE
    esp_err_t lcd_ret = lcd_nv3002b_init();
    if (lcd_ret != ESP_OK) {
        joyinside_log_warn("NV3002B init failed: %s", esp_err_to_name(lcd_ret));
    } else {
        lcd_ret = lcd_nv3002b_show_hello();
        if (lcd_ret != ESP_OK) {
            joyinside_log_warn("NV3002B hello display failed: %s", esp_err_to_name(lcd_ret));
        }
    }
#endif

#ifdef CONFIG_JOYINSIDE_LCD_CO5300_ENABLE
    display_co5300_init();
#endif
    cJSON_Hooks hooks = {
        .malloc_fn = psram_malloc,
        .free_fn = heap_caps_free,
    };
    cJSON_InitHooks(&hooks);

    joyinside_kv_init();

    _global->multi_dialogue = false;
    #ifdef CONFIG_DIALOGUE_MULITI
    _global->multi_dialogue = true;
    #endif

    #if 0
    get_info_by_key(JOYINSIDE_KV_JOYINSIDE_MUTLI_DIALOG, 
        (char *)&_global->multi_dialogue, sizeof(_global->multi_dialogue));
    #endif
    
    _global->audio_tts_enable = 0;
    get_info_by_key(JOYINSIDE_KV_JOYINSIDE_AUDIO_TTS_ENABLE, 
        (char *)&_global->audio_tts_enable, sizeof(_global->audio_tts_enable));

    _global->audio_enable = true;

    flash_mount_init();

#ifdef CONFIG_VENDOR_DEMO
    set_default_product_info();
#endif
    
#define AUDIO_SAMPLE_RATE 16000
#define AUDIO_CHANNEL_BITS 16

    joyinside_timer_init();    
    joyinside_event_init(0);
    //joyinside_player_init();
    audio_init();
    
    #if 0
    int t_vol = 100;
    while(1) {
        printf("\n\n\n>>>>>>this time vol = %d\n\n\n", t_vol);
        board_set_output_volume(92);
        app_audio_play_prompt_wav("file://v/d/1k.wav");
        //vTaskDelay(pdMS_TO_TICKS(35*1000));
        //t_vol += 5;
       
    }
    #endif

    wifi_manager_init();
    joyinside_event_register(JOYINSIDE_WAKEUP_EVENT, wake_up_process, NULL);
    cias_uart_codec_init();
    ota_register_us673_ota(us673_ota_start);
    uart_init();
    uart_handler();

#if 0
    while(1) {
        app_audio_play_prompt_wav("/voice/1khz_5s.wav");
        vTaskDelay(pdMS_TO_TICKS(5*1000));
    }
    return;
#endif

    set_default_vol();

    joyinside_timer_create("global_timer", 3000, global_timer, NULL);

    _global->chat_timer = joyinside_timer_create("chat_timer", 0, chat_timeout, NULL);
    if (!_global->chat_timer) {
        joyinside_log_err("joyinside_timer_create chat timer error.");
    }

    //UART_INIT();

    //battery_init();
    //battery_calc();
    //return; 
    set_system_status(JOYINSIDE_SYSYTEM_STATUES_UNKONW);

    _global->fisrt = 0;

    #if 1
    int state = JOYINSIDE_EVENT_INFO_CHECK, i;
    for ( i = 0; i < sizeof(events)/sizeof(struct event_hander); i ++) {
        if (joyinside_event_register(events[i].event, events[i].event_cb, (void *)_global) != ESP_OK) {
            joyinside_log_err("register state(%d) process error.\n", state);
            return;
        }
    }
    #endif

    device_timer_init();

    print_mem("event");
    joyinside_set_event(JOYINSIDE_EVENT_INFO_CHECK);
    
    while (1) {
        //timer_callback();   
        //vTaskDelay(pdMS_TO_TICKS(1000));
        //esp_event_loop_run(event_loop, portMAX_DELAY);
        joyinside_event_run();
    }
    joyinside_event_finish();

    return;
}

bool get_audio_enable() {
    return _global?_global->audio_enable:true;
}

void audio_enable(bool enable)
{
    if (_global && _global->audio_enable == enable) {
        return;
    }
    if (_global) {
        _global->audio_enable = enable;
    }
    // 关麦时抑制 US673 的 KWS 唤醒(收到唤醒词也不打断当前播放/不录音/不上报), 使关麦期间有声书继续播;
    // 开麦时恢复正常唤醒。见 cias_set_wake_enable 与 US673 侧 g_wake_enabled。
    cias_set_wake_enable(enable);
}

void audio_tts_enable(uint8_t enable)
{
    if (_global) {
        _global->audio_tts_enable = enable;
    }
    set_info_by_key(JOYINSIDE_KV_JOYINSIDE_AUDIO_TTS_ENABLE, (char *)&enable, sizeof(enable));
    return;
}

int get_audio_tts_enable()
{
    return _global?_global->audio_tts_enable:0;
}

#define DEV_PID 14776067
#define ACCESSKEY_ID "bfffdef5c2ea4f05aa175cfd"
#define ACCESSKEY_SECRET "a509b775092643eab6a4fb7a791214a7"
#define APPID "10792"
#define VENDORID "100294"

void set_default_product_info()
{
    int pid = 0;
    if (get_info_by_key(JOYINSIDE_KV_DEV_PID, (char *)&pid, sizeof(pid)) != JOYINSIDE_ERR_OK) {
        pid = DEV_PID;
        set_info_by_key(JOYINSIDE_KV_DEV_PID, (char *)&pid, sizeof(pid));
        set_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_ID, ACCESSKEY_ID, strlen(ACCESSKEY_ID));
        set_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_SECERT, ACCESSKEY_SECRET, strlen(ACCESSKEY_SECRET));
        set_info_by_key(JOYINSIDE_KV_JOYINSIDE_APPID, APPID, strlen(APPID));
        set_info_by_key(JOYINSIDE_KV_JOYINSIDE_VENDORID, VENDORID, strlen(VENDORID));
        uint8_t feature_version = 1;
        set_info_by_key(JOYINSIDE_KV_DEV_FEATURE_VERSION, (char *)&feature_version, sizeof(feature_version));
    }
}
