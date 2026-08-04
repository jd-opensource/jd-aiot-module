/*
 * at_cmd_ids.h — AT control-plane command id contract (single source of truth).
 *
 * Every action_id that travels the drv_at_uart wire is defined here, grouped by
 * command page. REQ ids are sent by the originator; RSP ids set the high bit
 * (0x8000). These values are the on-wire contract fixed by the module / MCU
 * firmware — only the names are re-styled.
 *
 * Non-factory inbound commands are listed in at_commands.c:s_cmd_table; factory
 * commands are listed in at_factory.c:s_factory_table.
 */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── 0x01xx — identity / status read + outbound notify ───────────────────── */
#define AT_CMD_READ_MAC_REQ                  0x0101
#define AT_CMD_READ_MAC_RSP                  0x8101
#define AT_CMD_READ_TIME_REQ                 0x0102
#define AT_CMD_READ_TIME_RSP                 0x8102
#define AT_CMD_READ_VERSION_REQ              0x0103
#define AT_CMD_READ_VERSION_RSP              0x8103
#define AT_CMD_READ_STATUS_REQ               0x0104
#define AT_CMD_READ_STATUS_RSP               0x8104
#define AT_CMD_READ_PID_REQ                  0x0105
#define AT_CMD_READ_PID_RSP                  0x8105
#define AT_CMD_TIME_SYNC                     0x0106  /* outbound notify: device -> module */
#define AT_CMD_MODEL_STATUS_CHANGE           0x0107  /* outbound notify: device -> module */
#define AT_CMD_RESET_NOTIFY_REQ              0x010a  /* outbound notify: device -> module */

/* ── 0x02xx — write / system control ─────────────────────────────────────── */
#define AT_CMD_WRITE_PID_REQ                 0x0201
#define AT_CMD_WRITE_PID_RSP                 0x8201
#define AT_CMD_RESTART_REQ                   0x0202
#define AT_CMD_RESTART_RSP                   0x8202
#define AT_CMD_FACTORY_RESET_REQ             0x0203
#define AT_CMD_FACTORY_RESET_RSP             0x8203
#define AT_CMD_SLEEP_REQ                     0x0204
#define AT_CMD_SLEEP_RSP                     0x8204

/* ── 0x03xx — object model ───────────────────────────────────────────────── */
#define SPEC_CMD_PROP_CHANGE_REPORT          0x0301
#define SPEC_CMD_PROP_CHANGE_REPORT_RSP      0x8301
#define SPEC_CMD_EVENT_TRIGGER_REPORT        0x0302
#define SPEC_CMD_EVENT_TRIGGER_REPORT_RSP    0x8302
#define SPEC_CMD_PROP_NOTIFY_REPORT          0x0303
#define SPEC_CMD_PROP_NOTIFY_REPORT_RSP      0x8303
#define SPEC_CMD_PROP_READ                   0x0304
#define SPEC_CMD_PROP_READ_RSP               0x8304
#define SPEC_CMD_METHOD_WRITE                0x0305
#define SPEC_CMD_METHOD_WRITE_RSP            0x8305
#define SPEC_CMD_METHOD_INVOKE_ACTION        0x0306
#define SPEC_CMD_METHOD_INVOKE_ACTION_RSP    0x8306
#define SPEC_CMD_REQ_PROP_NOTIFY_ALL         0x0307

/* ── 0x04xx — audio / dialogue control + outbound notify ────────────────── */
#define AT_CMD_VOLUME_GET_REQ                0x0401
#define AT_CMD_VOLUME_GET_RSP                0x8401
#define AT_CMD_VOLUME_SET_REQ                0x0402
#define AT_CMD_VOLUME_SET_RSP                0x8402
#define AT_CMD_TONE_GET_REQ                  0x0403
#define AT_CMD_TONE_GET_RSP                  0x8403
#define AT_CMD_TONE_SET_REQ                  0x0404
#define AT_CMD_TONE_SET_RSP                  0x8404
#define AT_CMD_DIALOGUE_STATUS_REQ           0x0405
#define AT_CMD_DIALOGUE_STATUS_RSP           0x8405
#define AT_CMD_AUDIO_INTERUPTION_REQ         0x0406
#define AT_CMD_AUDIO_INTERUPTION_RSP         0x8406
#define AT_CMD_WRITE_DIALOGUE_STATUS         0x0407  /* outbound notify: device -> module */
#define AT_CMD_TTS_SENTENCE                  0x0408  /* outbound notify: device -> module */
#define AT_CMD_MIC_ENABLE_REQ                0x0409
#define AT_CMD_MIC_ENABLE_RSP                0x8409
#define AT_CMD_AUDIO_STOP_REQ                0x040a
#define AT_CMD_AUDIO_STOP_RSP                0x840a
#define AT_CMD_TTS_ENABLE_REQ                0x040b
#define AT_CMD_TTS_ENABLE_RSP                0x840b
#define AT_CMD_AUDIO_ENABLE_NOTIFY           0x040c  /* outbound notify: device -> module */
#define AT_CMD_VOL_CHANGE_NOTIFY             0x040D  /* outbound notify: device -> module */
#define AT_CMD_TEXT2SPEECH_REQ               0x040E
#define AT_CMD_TEXT2SPEECH_RSP               0x840E
#define AT_CMD_ASR_TEXT                      0x040F  /* outbound notify: device -> module */
#define AT_CMD_SET_GAIN_REQ                  0x0410
#define AT_CMD_SET_GAIN_RSP                  0x8410

/* ── 0x08xx — MCU host OTA ───────────────────────────────────────────────── */
#define AT_CMD_WRITE_OTA_START               0x0801  /* us -> host: update ready */
#define AT_CMD_WRITE_OTA_START_RSP           0x8801
#define AT_CMD_READ_OTA_START                0x0802  /* host -> us: request the image */
#define AT_CMD_READ_OTA_START_RSP            0x8802

/* ── 0x0Fxx — factory / production-line ─────────────────────────────────── */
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
#define AT_CMD_US673_PASSTHROUGH             0x0F0B  /* no response: raw bridge */

#ifdef __cplusplus
}
#endif
