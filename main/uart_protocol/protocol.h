#ifndef __PROTOCOL_H__
#define __PROTOCOL_H__



/**
 * @brief Upstream instruction
 * 
 */
// 模组状态获取
#define PROTOCOL_CMD_RAED_MAC_REQ               (0x0101)
#define PROTOCOL_CMD_RAED_MAC_RSP               (0x8101)
#define PROTOCOL_CMD_READ_TIME_REQ              (0x0102)
#define PROTOCOL_CMD_READ_TIME_RSP              (0x8102)
#define PROTOCOL_CMD_READ_VERSION_REQ           (0x0103)
#define PROTOCOL_CMD_READ_VERSION_RSP           (0x8103)
#define PROTOCOL_CMD_MODEL_STATUS_REQ           (0x0104)
#define PROTOCOL_CMD_MODEL_STATUS_RSP           (0x8104)
#define PROTOCOL_CMD_MODEL_PID_REQ              (0x0105)
#define PROTOCOL_CMD_MODEL_PID_RSP              (0x8105)

// 模组控制指令
#define PROTOCOL_CMD_SET_MODEL_PID_REQ          (0x0201)
#define PROTOCOL_CMD_SET_MODEL_PID_RSP          (0x8201)
#define PROTOCOL_CMD_RESTART_REQ                (0x0202)
#define PROTOCOL_CMD_RESTART_RSP                (0x8202)
#define PROTOCOL_CMD_FACTORY_RESET_REQ          (0x0203)
#define PROTOCOL_CMD_FACTORY_RESET_RSP          (0x8203)
#define PROTOCOL_CMD_SLEEP_REQ                  (0x0204)
#define PROTOCOL_CMD_SLEEP_RSP                  (0x8204)

// Spec
#define PROTOCOL_CMD_PROP_CHANGE_REPORT         (0x0301)
#define PROTOCOL_CMD_PROP_CHANGE_REPORT_RSP     (0x8301)
#define PROTOCOL_CMD_EVENT_TRIGGER_REPORT       (0x0302)
#define PROTOCOL_CMD_EVENT_TRIGGER_REPORT_RSP   (0x8302)
#define PROTOCOL_CMD_PROP_NOTIFY_REPORT         (0x0303)
#define PROTOCOL_CMD_PROP_NOTIFY_REPORT_RSP     (0x8303)

// 语音项
#define PROTOCOL_CMD_VOLUME_GET_REQ             (0x0401)
#define PROTOCOL_CMD_VOLUME_GET_RSP             (0x8401)
#define PROTOCOL_CMD_VOLUME_SET_REQ             (0x0402)
#define PROTOCOL_CMD_VOLUME_SET_RSP             (0x8402)
#define PROTOCOL_CMD_TONE_GET_REQ               (0x0403)
#define PROTOCOL_CMD_TONE_GET_RSP               (0x8403)
#define PROTOCOL_CMD_TONE_SET_REQ               (0x0404)
#define PROTOCOL_CMD_TONE_SET_RSP               (0x8404)
#define PROTOCOL_CMD_DIALOGUE_STATUS_REQ        (0x0405)
#define PROTOCOL_CMD_DIALOGUE_STATUS_RSP        (0x8405)
#define PROTOCOL_CMD_AUDIO_INTERUPTION_REQ      (0x0406)
#define PROTOCOL_CMD_AUDIO_INTERUPTION_RSP      (0x8406)

#define PROTOCOL_CMD_AUDIO_MIC_ENABLE_REQ       (0x0409)
#define PROTOCOL_CMD_AUDIO_MIC_ENABLE_RSP       (0x8409)

#define PROTOCOL_CMD_AUDIO_STOP_REQ             (0x040a)
#define PROTOCOL_CMD_AUDIO_STOP_RSP             (0x840a)

#define PROTOCOL_CMD_AUDIO_TTS_ENABLE_REQ       (0x040b)
#define PROTOCOL_CMD_AUDIO_TTS_ENABLE_RSP       (0x840b)

/**
 * @brief Downstream instruction
 * 
 */
// 模组状态变化
#define PROTOCOL_CMD_TIME_SYNC                  (0x0106)
#define PROTOCOL_CMD_TIME_SYNC_RSP              (0x8106)
#define PROTOCOL_CMD_MODEL_STATUS_CHANGE        (0x0107)
#define PROTOCOL_CMD_MODEL_STATUS_CHANGE_RSP    (0x8107)
#define PROTOCOL_CMD_KEEPALIVE                  (0x0108)
#define PROTOCOL_CMD_KEEPALIVE_RSP              (0x8108)
#define PROTOCOL_CMD_TIMER_SWITCH               (0x0109)
#define PROTOCOL_CMD_TIMER_SWITCH_RSP           (0x8109)


#define PROTOCOL_CMD_RESET_NOTIFY_REQ           (0x010a)
#define PROTOCOL_CMD_RESET_NOTIFY_RSP           (0x810a)

// Spec
#define PROTOCOL_CMD_PROP_READ                  (0x0304)
#define PROTOCOL_CMD_PROP_READ_RSP              (0x8304)
#define PROTOCOL_CMD_METHOD_WEITE               (0x0305)
#define PROTOCOL_CMD_METHOD_WRITE_RSP           (0x8305)
#define PROTOCOL_CMD_METHOD_INVOKE_ACTION       (0x0306)
#define PROTOCOL_CMD_METHOD_INVOKE_ACTION_RSP   (0x8306)
#define PROTOCOL_CMD_REQ_PROP_NOTIFY_ALL        (0x0307)
#define PROTOCOL_CMD_REQ_PROP_NOTIFY_ALL_RSP    (0x8307)

// 语音项
#define PROTOCOL_CMD_WRITE_DIALOGUE_STATUS      (0x0407)
#define PROTOCOL_CMD_WRITE_DIALOGUE_STATUS_RSP  (0x8407)

#define PROTOCOL_CMD_TTS_SENTENCE               (0x0408)
#define PROTOCOL_CMD_TTS_SENTENCE_RSP           (0x8408)

#define PROTOCOL_CMD_AUDIO_ENABLE_NOTIFY_REQ    (0x040c)
#define PROTOCOL_CMD_AUDIO_ENABLE_NOTIFY_RES    (0x840c)

#define PROTOCOL_CMD_VOL_CHANGE_NOTIFY_REQ      (0x040D)
#define PROTOCOL_CMD_VOL_CHANGE_NOTIFY_RSP      (0x840D)

#define PROTOCOL_CMD_TEXT2SPEECH_REQ            (0x040E)
#define PROTOCOL_CMD_TEXT2SPEECH_RSP            (0x840E)

#define PROTOCOL_CMD_ASR_TEXT_REQ               (0x040F)
#define PROTOCOL_CMD_ASR_TEXT_RSP               (0x840F)

/**
 * @brief OTA
 * 
 */
#define PROTOCOL_CMD_WRITE_OTA_START            (0x0801)
#define PROTOCOL_CMD_WRITE_OTA_START_RSP        (0x8801)
#define PROTOCOL_CMD_READ_OTA_START             (0x0802)
#define PROTOCOL_CMD_READ_OTA_START_RSP         (0x8802)


/**
 * @brief 产测指令
 * 
 */
#define PROTOCOL_CMD_FACTORY_TEST_START_REQ         (0x0F01)
#define PROTOCOL_CMD_FACTORY_TEST_START_RSP         (0x8F01)

#define PROTOCOL_CMD_FACTORY_WRITE_WIFI_INFO        (0x0F02)
#define PROTOCOL_CMD_FACTORY_WRITE_WIFI_INFO_RSP    (0x8F02)
#define PROTOCOL_CMD_FACTORY_READ_VERSION           (0x0F03)
#define PROTOCOL_CMD_FACTORY_READ_VERSION_RSP       (0x8F03)
#define PROTOCOL_CMD_FACTORY_READ_WIFI_STATUS       (0x0F04)
#define PROTOCOL_CMD_FACTORY_READ_WIFI_STATUS_RSP   (0x8F04)
#define PROTOCOL_CMD_FACTORY_RAPID_TEST_CMD         (0x0F05)
#define PROTOCOL_CMD_FACTORY_RAPID_TEST_CMD_RSP     (0x8F05)

// 产测放音: payload[0] = 0停止(切回MP3) / 1播1kHz信号 / 2播静音(测底噪) / 3=MIC->SPK回环
#define PROTOCOL_CMD_FACTORY_AUDIO_TEST             (0x0F06)
#define PROTOCOL_CMD_FACTORY_AUDIO_TEST_RSP         (0x8F06)

// 产测按idx播放提示音: payload[0]=idx (0~14, 映射见 uart_factory_play_prompt)
#define PROTOCOL_CMD_FACTORY_PLAY_PROMPT            (0x0F07)
#define PROTOCOL_CMD_FACTORY_PLAY_PROMPT_RSP        (0x8F07)

// US673 本地串口烧录(上位机->ESP32原生USB->写us673_ota分区->CIAS串口升级US673)
// BEGIN payload = mcu_size(4B小端) + md5(16B原始); DATA payload = seq(4B小端) + data(<=480B,4字节对齐)
// END payload = 空; 回程/进度经日志行([LOTA]... / US673 OTA: N% (x/y)), 上位机正则匹配
#define PROTOCOL_CMD_US673_LOTA_BEGIN               (0x0F08)
#define PROTOCOL_CMD_US673_LOTA_BEGIN_RSP           (0x8F08)
#define PROTOCOL_CMD_US673_LOTA_DATA                (0x0F09)
#define PROTOCOL_CMD_US673_LOTA_DATA_RSP            (0x8F09)
#define PROTOCOL_CMD_US673_LOTA_END                 (0x0F0A)
#define PROTOCOL_CMD_US673_LOTA_END_RSP             (0x8F0A)


void protocol_async_process(uint16_t action_id, uint8_t *payload, uint16_t payload_len, void *user_data);

// US673 本地烧录传输进行中返回true, 供UART层在烧录期抑制高频组帧/hexdump调试日志
bool us673_lota_transfer_active(void);
// 复位本地烧录接收态, 供UART层检测到中止残留(半截帧卡死)时冲刷重同步
void us673_lota_reset(void);

void protocol_request(uint16_t action_id, uint8_t *payload, uint16_t payload_len, void *user_data);

void protocol_write_time(uint8_t *data, uint16_t len, void *user_data);

void protocol_write_model_status(uint8_t *data, uint16_t len, void *user_data);

void protocol_read_ota_start(uint8_t *data, uint16_t len, void *user_data);

typedef enum {
    UART_CHAT_OVER,
    UART_CHAT_START,
    UART_CHAT_INPUT,
    UART_CHAT_OUTPUT,
}uart_chat_status_t;

void protocol_write_talk_status(uart_chat_status_t state);

void protocol_write_tts_sentence(uint8_t *data, uint16_t len, void *user_data);

void protocol_write_audio_enable_notify(bool mute);

void protocol_write_vol_change_notify();

#endif