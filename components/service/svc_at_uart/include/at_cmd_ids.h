/*
 * at_cmd_ids.h — AT 控制命令字定义。
 * 请求命令由发起方发送，响应命令设置最高位 0x8000。
 * 命令值属于通信协议，只调整命名和注释。
 */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* ── 0x01xx：身份、状态读取及主动通知 ──────────────────────────────────── */
#define AT_CMD_READ_MAC_REQ                  0x0101  /* 读取 MAC 请求 */
#define AT_CMD_READ_MAC_RSP                  0x8101  /* 读取 MAC 响应 */
#define AT_CMD_READ_TIME_REQ                 0x0102  /* 读取时间请求 */
#define AT_CMD_READ_TIME_RSP                 0x8102  /* 读取时间响应 */
#define AT_CMD_READ_VERSION_REQ              0x0103  /* 读取版本请求 */
#define AT_CMD_READ_VERSION_RSP              0x8103  /* 读取版本响应 */
#define AT_CMD_READ_STATUS_REQ               0x0104  /* 读取状态请求 */
#define AT_CMD_READ_STATUS_RSP               0x8104  /* 读取状态响应 */
#define AT_CMD_READ_PID_REQ                  0x0105  /* 读取 PID 请求 */
#define AT_CMD_READ_PID_RSP                  0x8105  /* 读取 PID 响应 */
#define AT_CMD_TIME_SYNC                     0x0106  /* 设备主动通知模块同步时间 */
#define AT_CMD_MODEL_STATUS_CHANGE           0x0107  /* 设备主动通知模块系统状态变化 */
#define AT_CMD_RESET_NOTIFY_REQ              0x010a  /* 设备主动通知模块即将复位 */
#define AT_CMD_NET_STATUS_REQ                0x010D  /* 获取模组网络连接信息请求 */
#define AT_CMD_NET_STATUS_RSP                0x810D  /* 获取模组网络连接信息响应 */

/* ── 0x02xx：写入及系统控制 ───────────────────────────────────────────── */
#define AT_CMD_WRITE_PID_REQ                 0x0201  /* 写入 PID 请求 */
#define AT_CMD_WRITE_PID_RSP                 0x8201  /* 写入 PID 响应 */
#define AT_CMD_RESTART_REQ                   0x0202  /* 重启请求 */
#define AT_CMD_RESTART_RSP                   0x8202  /* 重启响应 */
#define AT_CMD_FACTORY_RESET_REQ             0x0203  /* 恢复出厂请求 */
#define AT_CMD_FACTORY_RESET_RSP             0x8203  /* 恢复出厂响应 */
#define AT_CMD_VOICE_PARAM_SET_REQ           0x0204  /* 设置模组语音参数请求 */
#define AT_CMD_VOICE_PARAM_SET_RSP           0x8204  /* 设置模组语音参数响应 */
#define AT_CMD_MODULE_RUN_MODE_REQ           0x0205  /* 设置模组工作模式请求 */
#define AT_CMD_MODULE_RUN_MODE_RSP           0x8205  /* 设置模组工作模式响应 */
#define AT_CMD_SLEEP_REQ                     0x02FF  /* 休眠请求 */
#define AT_CMD_SLEEP_RSP                     0x82FF  /* 休眠响应 */

/* ── 0x03xx：物模型 ──────────────────────────────────────────────────── */
#define SPEC_CMD_PROP_CHANGE_REPORT          0x0301  /* 属性变化上报 */
#define SPEC_CMD_PROP_CHANGE_REPORT_RSP      0x8301  /* 属性变化上报响应 */
#define SPEC_CMD_EVENT_TRIGGER_REPORT        0x0302  /* 事件触发上报 */
#define SPEC_CMD_EVENT_TRIGGER_REPORT_RSP    0x8302  /* 事件触发上报响应 */
#define SPEC_CMD_PROP_NOTIFY_REPORT          0x0303  /* 属性通知上报 */
#define SPEC_CMD_PROP_NOTIFY_REPORT_RSP      0x8303  /* 属性通知上报响应 */
#define SPEC_CMD_PROP_READ                   0x0304  /* 属性读取请求 */
#define SPEC_CMD_PROP_READ_RSP               0x8304  /* 属性读取响应 */
#define SPEC_CMD_METHOD_WRITE                0x0305  /* 属性写入请求 */
#define SPEC_CMD_METHOD_WRITE_RSP            0x8305  /* 属性写入响应 */
#define SPEC_CMD_METHOD_INVOKE_ACTION        0x0306  /* 动作调用请求 */
#define SPEC_CMD_METHOD_INVOKE_ACTION_RSP    0x8306  /* 动作调用响应 */
#define SPEC_CMD_REQ_PROP_NOTIFY_ALL         0x0307  /* 请求上报全部属性 */

/* ── 0x04xx：音频、对话控制及主动通知 ─────────────────────────────────── */
#define AT_CMD_VOLUME_GET_REQ                0x0401  /* 读取音量请求 */
#define AT_CMD_VOLUME_GET_RSP                0x8401  /* 读取音量响应 */
#define AT_CMD_VOLUME_SET_REQ                0x0402  /* 设置音量请求 */
#define AT_CMD_VOLUME_SET_RSP                0x8402  /* 设置音量响应 */
#define AT_CMD_TONE_GET_REQ                  0x0403  /* 读取音色请求 */
#define AT_CMD_TONE_GET_RSP                  0x8403  /* 读取音色响应 */
#define AT_CMD_TONE_SET_REQ                  0x0404  /* 设置音色请求 */
#define AT_CMD_TONE_SET_RSP                  0x8404  /* 设置音色响应 */
#define AT_CMD_DIALOGUE_STATUS_REQ           0x0405  /* 读取对话状态请求 */
#define AT_CMD_DIALOGUE_STATUS_RSP           0x8405  /* 读取对话状态响应 */
#define AT_CMD_AUDIO_INTERUPTION_REQ         0x0406  /* 打断音频请求 */
#define AT_CMD_AUDIO_INTERUPTION_RSP         0x8406  /* 打断音频响应 */
#define AT_CMD_WRITE_DIALOGUE_STATUS         0x0407  /* 设备主动通知模块对话状态 */
#define AT_CMD_TTS_SENTENCE                  0x0408  /* 设备主动通知模块 TTS 文本 */
#define AT_CMD_MIC_ENABLE_REQ                0x0409  /* 设置麦克风使能请求 */
#define AT_CMD_MIC_ENABLE_RSP                0x8409  /* 设置麦克风使能响应 */
#define AT_CMD_AUDIO_STOP_REQ                0x040a  /* 停止音频请求 */
#define AT_CMD_AUDIO_STOP_RSP                0x840a  /* 停止音频响应 */
#define AT_CMD_TTS_ENABLE_REQ                0x040b  /* 设置 TTS 使能请求 */
#define AT_CMD_TTS_ENABLE_RSP                0x840b  /* 设置 TTS 使能响应 */
#define AT_CMD_AUDIO_ENABLE_NOTIFY           0x040c  /* 设备主动通知模块音频使能状态 */
#define AT_CMD_VOL_CHANGE_NOTIFY             0x040D  /* 设备主动通知模块音量变化 */
#define AT_CMD_TEXT2SPEECH_REQ               0x040E  /* 文本转语音请求 */
#define AT_CMD_TEXT2SPEECH_RSP               0x840E  /* 文本转语音响应 */
#define AT_CMD_ASR_TEXT                      0x040F  /* 设备主动通知模块 ASR 文本 */
#define AT_CMD_OFFLINE_KEYWORD_REQ           0x0410  /* 转发 UTF-8 离线命令词请求 */
#define AT_CMD_OFFLINE_KEYWORD_RSP           0x8410  /* 转发 UTF-8 离线命令词响应 */
#define AT_CMD_WAKEUP_NOTIFY                 0x0413  /* 模组被唤醒时下发的唤醒状态，载荷为空 */
#define AT_CMD_SPEAKER_PA_ENABLE_REQ         0x0414  /* 设置喇叭 PA 使能请求，1 字节：0 音频关，1 音频开 */
#define AT_CMD_SPEAKER_PA_ENABLE_RSP         0x8414  /* 设置喇叭 PA 使能响应，1 字节当前 PA 状态 */
#define AT_CMD_KWS_SENSITIVITY_SET_REQ       0x041E  /* 设置唤醒词与命令词灵敏度偏移请求 */
/* 载荷 [0]=唤醒词偏移(s8)，[1]=命令词偏移(s8)，单位 0.1，取值 -100~100 */
#define AT_CMD_KWS_SENSITIVITY_SET_RSP       0x841E  /* 设置唤醒词与命令词灵敏度偏移响应，1 字节状态：0 成功，1 参数错误 */

/* ── 0x08xx：外部 MCU OTA ────────────────────────────────────────────── */
#define AT_CMD_WRITE_OTA_START               0x0801  /* 本机通知外部 MCU 准备升级 */
#define AT_CMD_WRITE_OTA_START_RSP           0x8801  /* 外部 MCU 准备升级响应 */
#define AT_CMD_READ_OTA_START                0x0802  /* 外部 MCU 请求升级镜像 */
#define AT_CMD_READ_OTA_START_RSP            0x8802  /* 升级镜像请求响应 */

/* ── 0x0Fxx：工厂及产测 ──────────────────────────────────────────────── */
#define AT_CMD_FACTORY_TEST_START            0x0F01  /* 开始产测请求 */
#define AT_CMD_FACTORY_TEST_START_RSP        0x8F01  /* 开始产测响应 */
#define AT_CMD_FACTORY_WRITE_WIFI            0x0F02  /* 写入产测 Wi-Fi 请求 */
#define AT_CMD_FACTORY_WRITE_WIFI_RSP        0x8F02  /* 写入产测 Wi-Fi 响应 */
#define AT_CMD_FACTORY_READ_VERSION          0x0F03  /* 读取产测版本请求 */
#define AT_CMD_FACTORY_READ_VERSION_RSP      0x8F03  /* 读取产测版本响应 */
#define AT_CMD_FACTORY_READ_WIFI_STATUS      0x0F04  /* 读取产测 Wi-Fi 状态请求 */
#define AT_CMD_FACTORY_READ_WIFI_STATUS_RSP  0x8F04  /* 读取产测 Wi-Fi 状态响应 */
#define AT_CMD_FACTORY_RAPID_TEST            0x0F05  /* 快速产测请求 */
#define AT_CMD_FACTORY_RAPID_TEST_RSP        0x8F05  /* 快速产测响应 */
#define AT_CMD_FACTORY_AUDIO_TEST            0x0F06  /* 音频产测请求 */
#define AT_CMD_FACTORY_AUDIO_TEST_RSP        0x8F06  /* 音频产测响应 */
#define AT_CMD_FACTORY_PLAY_PROMPT           0x0F07  /* 播放产测提示音请求 */
#define AT_CMD_FACTORY_PLAY_PROMPT_RSP       0x8F07  /* 播放产测提示音响应 */
#define AT_CMD_FACTORY_SET_DIALOGUE_MODE     0x0F08  /* 设置产测对话模式请求 */
#define AT_CMD_FACTORY_SET_DIALOGUE_MODE_RSP 0x8F08  /* 设置产测对话模式响应 */
#define AT_CMD_US673_PASSTHROUGH             0x0F0B  /* US673 原始数据透传，无响应 */
#define AT_CMD_AUDIO_TEST_SERVER_REQ         0x0FEE  /* [开关]；开启时固定连接测试热点并启动声学服务 */
#define AT_CMD_AUDIO_TEST_SERVER_RSP         0x8FEE  /* [结果][启用][IPv4 4B][端口 2B大端] */

#ifdef __cplusplus
}
#endif
