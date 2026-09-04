#ifndef _CIAS_UART_CODEC_H_
#define _CIAS_UART_CODEC_H_

#include <stdint.h>
#include <stdbool.h>

// US673唤醒事件ID: cias收到WAKE_UP帧时 joyinside_set_event() 触发, main中注册wake_up_process。
// 定义在此(唤醒源头), main.c与本模块共用, 避免两处各写0x10000。
#define JOYINSIDE_WAKEUP_EVENT  0x10000

// CIAS协议帧定义
#define CIAS_STANDARD_MAGIC     0x5A5AA5A5  // 小端序线上: A5 A5 5A 5A
#define CIAS_MAX_DATA_LEN       1024        // 单帧最大数据长度
#define CIAS_FRAME_BUF_LEN      (CIAS_MAX_DATA_LEN + 16 + 16) // 帧头16 + 数据 + 预留(OTA seq等)
#define ENCODE_DATA_MAX_LEN     256         // 上行opus编码包最大长度
#define PLAY_DATA_MAX_LEN       1024        // 下行mp3播放包最大长度

// 下行播放环形缓冲(PSRAM)容量。★这是"缓冲深度"的唯一数据源: 改这里, 反压高水位与 EOF 排空等待
//   都会自动跟着适配(见 joyinside_book.c 的 BOOK_RING_HIGH_WATER / BOOK_DRAIN_WAIT_MS 从此派生)。
//   想挤内存就把它调小(如 1*1024*1024), 无需再改别处。
#define PLAY_RING_BUF_SIZE      (2 * 1024 * 1024)

// 帧结构(16字节帧头 + N字节数据), 小端序
#pragma pack(1)
typedef struct {
    uint32_t magic;       // 帧标识头, 固定0x5A5AA5A5
    uint16_t checksum;    // 校验和(只校验数据部分)
    uint16_t type;        // 指令类型
    uint16_t len;         // 数据长度
    uint16_t version;     // 版本信息
    uint32_t fill_data;   // 填充数据(标识数据类型)
} cias_standard_head_t;
#pragma pack()

// 填充数据类型
typedef enum {
    DEF_FILL            = 0x12345678,
    SPEAK_FILL          = 0x12345677,
    INVAILD_SPEAK_FILL  = 0x12345666,
    MUSIC_START_FILL    = 0x12345699,
    MP3_FILL            = 0x12345688,
    M4A_FILL            = 0x123456aa,
    WAV_FILL            = 0x123456bb,
    REPEAT_FILL         = 0x123456ab,
} cias_fill_type_t;

// 语音数据相关命令
#define BYLE_CODEC_LOCAL_ASR_RESULT_NOTIFY         0x0101
#define BYLE_CODEC_WAKE_UP                         0x0102
#define BYLE_CODEC_VAD_END                         0x0103
#define BYLE_CODEC_SKIP_INVAILD_SPEAK              0x0104
#define BYLE_CODEC_PCM_MIDDLE                      0x0105  // opus编码数据包(US673->ESP32)
#define BYLE_CODEC_PCM_FINISH                      0x0106
#define BYLE_CODEC_PCM_IDLE                        0x0107
#define BYLE_CODEC_VAD_START                       0x0108
#define BYLE_CODEC_EXIT_WAKE_UP                    0x0109
#define BYLE_CODEC_SET_VAD_SENSITIVITY             0x010A
#define BYLE_CODEC_VAD_START_BY_KEY                0x010B
#define BYLE_CODEC_VAD_END_BY_KEY                  0x010C
#define BYLE_CODEC_SET_AUDIO_EXIT_WAKE_UP          0x010D
#define BYLE_CODEC_PCM_DENOISE_ENABLE              0x010E
#define BYLE_CODEC_SET_VAD_FILTER_FRAME            0x010F
#define BYLE_CODEC_SET_VAD_SENSITIVITY_ACITVE_LENTH 0x0110
#define BYLE_CODEC_SET_VAD_START_MAX_TIMEOUT       0x0111
#define BYLE_CODEC_SET_PLAY_VOICE_ID               0x0112
#define BYLE_CODEC_SET_WAKE_UP_CONTINUE_TIME       0x0113
#define BYLE_CODEC_SET_ENTER_WAKE_UP               0x0114
#define BYLE_CODEC_SET_INTERACTION_NULTI_ROUND_ENABLE 0x0115
#define BYLE_CODEC_UPLOAD_PLAY_FULL_DUPLEX_EANBLE  0x0116
#define BYLE_CODEC_SET_AUDIO_VOLUME                0x0117
#define BYLE_CODEC_SET_AUDIO_COMPRESS_TYPE         0x0118
#define BYLE_CODEC_SET_VOLUME_MUTE_STATE           0x0119
#define BYLE_CODEC_SET_AUDIO_START_RECORD          0x011A
#define BYLE_CODEC_SET_AUDIO_STOP_RECORD           0x011B
#define BYLE_CODEC_SET_CLOUD_ANS_TIMEOUT_EXIT      0x011C
#define BYLE_CODEC_SET_ENC_TYPE                    0x011D
#define BYLE_CODEC_SET_DEC_TYPE                    0x011E
#define BYLE_CODEC_GET_DEC_ENC_TYPE                0x011F
#define BYLE_CODEC_SET_WAKE_ENABLE                 0x0121  // 唤醒使能: 0=关麦抑制唤醒(US673不打断当前播放/不录音/不上报) 1=正常唤醒
#define BYLE_CODEC_SET_MIC_AEC_GAIN                0x0122  // data[0]=MIC增益, data[1]=AEC增益

// 网络播放命令
#define BYLE_CODEC_NET_PLAY_START_CODEC            0x0201
#define BYLE_CODEC_NET_PLAY_PAUSE                  0x0202
#define BYLE_CODEC_NET_PLAY_RESUME                 0x0203
#define BYLE_CODEC_NET_PLAY_RESTART                0x0205
#define BYLE_CODEC_NET_PLAY_NEXT                   0x0206
#define BYLE_CODEC_NET_PLAY_LOCAL_TTS              0x0207
#define BYLE_CODEC_NET_PLAY_END                    0x0208
#define BYLE_CODEC_NET_PLAY_RECONECT_URL           0x0209
#define BYLE_CODEC_PLAY_DATA_GET                   0x020a
#define BYLE_CODEC_PLAY_DATA_RECV                  0x020b  // ESP32->US673 下行mp3数据
#define BYLE_CODEC_PLAY_DATA_END                   0x020c  // ESP32->US673 数据结束
#define BYLE_CODEC_PLAY_TTS_END                    0x020d
#define BYLE_CODEC_PLAY_EMPTY                      0x020e
#define BYLE_CODEC_PLAY_NEXT                       0x020f
#define BYLE_CODEC_PLAYING_TTS                     0x0210
#define BYLE_CODEC_PLAY_RESUME_ERRO                0x0211
#define BYLE_CODEC_PLAY_LAST                       0x0212
#define BYLE_CODEC_PLAY_AUDIO_SIZE                 0x0213
#define BYLE_CODEC_PLAY_AUDIO_TYPE                 0x0214
#define BYLE_CODEC_SET_AUDIO_PLAY_MODE             0x0215
#define BYLE_CODEC_VAD_START_STOP_PLAY             0x0216
#define BYLE_CODEC_INTERRUPT_TTS_PLAY              0x0217  /* 中断文本转语音播放 */

// 物联网/音量控制
#define BYLE_CODEC_QCLOUD_IOT_CMD                  0x0301
#define BYLE_CODEC_NET_VOLUME                      0x0302
#define BYLE_CODEC_LOCAL_VOLUME                    0x0303
#define BYLE_CODEC_VOLUME_INC                      0x0304
#define BYLE_CODEC_VOLUME_DEC                      0x0305
#define BYLE_CODEC_VOLUME_MAX                      0x0306
#define BYLE_CODEC_VOLUME_MINI                     0x0307

// 网络配置
#define BYLE_CODEC_ENTER_NET_CONFIG                0x0401
#define BYLE_CODEC_NET_CONFIGING                   0x0402
#define BYLE_CODEC_EXIT_NET_CONFIG                 0x0403
#define BYLE_CODEC_INIT_SMARTCONFIG                0x0404
#define BYLE_CODEC_WIFI_DISCONNECTED               0x0405
#define BYLE_CODEC_WIFI_CONNECTED                  0x0406
#define BYLE_CODEC_GET_PROFILE                     0x0407
#define BYLE_CODEC_NEED_PROFILE                    0x0408
#define BYLE_CODEC_CLOUD_CONNECTED                 0x0409
#define BYLE_CODEC_CLOUD_DISCONNECTED              0x040a
#define BYLE_CODEC_NET_CONFIG_SUCESS               0x040b
#define BYLE_CODEC_NET_CONFIG_FALI                 0x040c
#define BYLE_CODEC_NET_CONFIG_CLEAN                0x040d

/* US673 启动时由 AT 子系统主动上报的版本帧（"2.0.9"），可用于识别中途重启。 */
#define BYLE_CODEC_CIAS_AT_VERSION                 0x050C
/* 获取版本信息 */
#define BYLE_CODEC_CIAS_GET_VERSION                0x0516

/* 设备软关机(US673 新固件): 发此命令让 US673 软关机, 替代原 IO9 引脚延时关机 */
#define BYLE_CODEC_CIAS_ENTER_SOFFTER_POWEROFF     0x0511

// 系统状态
#define BYLE_CODEC_CIAS_AUDIO_SYS_READY            0x0601
#define BYLE_CODEC_CIAS_AUDIO_SYS_ERR              0x0602
#define BYLE_CODEC_CIAS_AUDIO_RST                  0x0603

// 初始化与收发接口
void cias_uart_codec_init(void);
void cias_uart_codec_deinit(void);

// ── US673 串口透传(本地烧录桥接) ───────────────────────────────────────────
// 进入桥接: 静音日志 + 让 RX 任务把 UART2 收到的字节裸转发到原生USB(PC), usj 任务把 PC 字节裸写
// UART2, 上位机直接跑 CIAS OTA 协议烧 US673。由 protocol 0x0F0B 触发。进入后只能靠"桥接期无字节
// 活动 ~30s 自动 esp_restart"退出(烧完US673自重启后静默、或中途关工具, 都靠此恢复正常运行)。
void cias_bridge_enter(void);
bool cias_bridge_active(void);
// usj 命令任务在桥接期把 PC 下发的原生USB字节裸转发到 US673(UART2), 并刷新活动时间。
void cias_bridge_forward_to_us673(const uint8_t *data, int len);

// 发送CIAS帧
void cias_message_send(uint16_t cmd, cias_fill_type_t type, int len, const uint8_t *buf);

// 发送mp3数据给US673播放(WS下行数据入ring buf)
void cias_send_play_data(const uint8_t *data, int len);
// 有声书专用发送: 唤醒/停播后(is_book清零)自动丢弃残留, 防"流中间"数据喂US673致error_hex_data=52杂音
void cias_send_book_data(const uint8_t *data, int len);
// 通知US673播放结束(STOP+DATA_END)
void cias_send_play_data_end(void);

// 产测放音: mode 0=停止(切回MP3) / 1=播1kHz正弦 / 2=播静音(测底噪)。放音期间屏蔽唤醒。
void cias_factory_audio(int mode);

// 重置下行播放数据缓冲
void cias_play_data_reset(void);

// 唤醒/打断时复位播放归属权(play_owner/prompt_state归零): US673唤醒即停播转聆听, 防止
// 上一段播放未回0x020d致play_owner永久卡死、后续云音频只缓存不下发(没声音直到重启)。
void cias_play_reset_owner(void);

// US673是否正在播放(ring buf中有待播放数据, 或正在播提示音)
bool cias_play_is_active(void);

// 下行播放环形缓冲中已缓存未拉取的字节数(有声书HTTP拉流反压节流用)
int cias_play_pending_bytes(void);

// 标记本轮下行播放是否为有声书(区分有声书欠载告警 vs 云TTS正常分段空缓冲)
void cias_play_set_book(bool is_book);

// 有声书 no-drain 自愈: 重启 US673 播放引擎(INTERRUPT_TTS 0x0217 + START 0x0201 握手)。
// 正常只在 PLAY_CLOUD 执行；存在 recover pending 时也可从 IDLE 接手。提示音占道时返回 false 并保留 pending。
// 返回 true=已重启可重播，false=暂时占道或握手失败。
bool cias_book_recover(void);

// 非主动上电期间收到 US673 0x050C，或插播恢复无法找到合法MP3帧边界时置位。
// 书流未被提示音占道时返回 true；标志只由 cias_book_recover 真正接手后消费。
bool cias_book_restart_pending(void);

// 有声书结束/停播(非唤醒打断)时 arm: 云端常紧接着起一轮对话(如"已到最新一集, 要不要换一个"),
// 该对话答复真正播完(0x020d)时自动发 0x0114 让 US673 免唤醒进录音态, 用户可直接回话AI的追问,
// 无需再喊唤醒词。一次性: 触发即清; 唤醒/退出对话/新章开播也清。由 book_send_stop 调用。
void cias_arm_book_followup(void);

// 当前下行播放是否为有声书(掉线重连时据此决定是否保留播放缓冲, 见 joyinside_cloud_disconnected)
bool cias_play_is_book(void);

// 关麦/开麦时下发给 US673: en=false 抑制 KWS 唤醒(US673 收到唤醒词也不打断当前播放/不录音/不上报),
// 使关麦期间有声书等播放继续; en=true 恢复正常唤醒。由 main.c audio_enable() 调用, 并在 US673 (重)配置后补发。
void cias_set_wake_enable(bool en);

// 半双工(单轮)上行抑制 + 云播放收尾
void cias_hd_block_begin(void);     // ASR_FINAL(单轮): 进入上行抑制 + 复位云收尾状态
void cias_cloud_tts_done(void);     // TTS_COMPLETE(单/多轮): 标记答复已下发完(播空后收尾)
void cias_hd_block_clear(void);     // 唤醒/退出对话: 强制解除上行抑制 + 放弃云收尾状态

// 获取opus编码数据(US673录音上传的), 阻塞读取, 返回实际读取长度, 0=超时
int cias_recv_encode_data(uint8_t *buf, int buf_len, int timeout_ms);

// 重置编码数据缓冲
void cias_encode_data_reset(void);

// WAV提示音播放完成回调: uri=播放的文件, success=是否成功
typedef void (*cias_wav_prompt_cb_t)(const char *uri, bool success);

// 音量设置: 0~100映射到US673 0~15, 超过100拒绝设置
void cias_set_volume(uint8_t volume_100);

// WAV提示音播放: 走流式播放链路(NET_PLAY_START 0x0201 + PLAY_DATA_RECV 0x020b + PLAY_DATA_END 0x020c),
// 由US673解码播放; 并非发文件名让US673本地播。
// cb参数保留兼容, 实际不使用(US673本地播放无回调)
bool cias_play_wav_prompt(const char *uri, cias_wav_prompt_cb_t cb);

// US673开关机控制
void cias_us673_power_on(void);   // IO9 低=开机(一直拉低)
void cias_us673_power_off(void);  // IO9 高=关机(拉高并深睡期间锁存保持)

/* 待机低功耗: 挂起(true)/恢复(false) cias_rx 收码轮询任务, 延长 light sleep 睡眠窗口。 */
void cias_uart_rx_suspend(bool suspend);

#endif // _CIAS_UART_CODEC_H_