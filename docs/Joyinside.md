# JoyInside 云连接模块使用指南
> [English](en/Joyinside.md) | 简体中文

本文档基于 `main/joyinside/` 目录下的源码编写，介绍各文件的作用、接口签名、鉴权流程，以及基于 `joyinside.c` 的完整使用流程。

---

## 一、目录总览

`main/joyinside/` 是设备与 JoyInside AI 云端进行语音交互的核心模块，负责建立并维护 WebSocket（WSS）连接，完成鉴权、协议消息收发、音频上下行、有声书播放等功能。

目录下共有 18 个文件（`get_params.c` 无对应头文件），按职责可分为以下几类：

| 分类 | 文件 | 作用 |
|------|------|------|
| **核心模块** | `joyinside.c` / `joyinside.h` | 云连接主流程：WSS 建连、消息分发表、事件广播、定时器、TTS 播放任务 |
| **音频消息** | `audio_message.c` / `audio_message.h` | 音频消息封装（mid/uid/index/send_buffer），构造并发送各类协议 JSON |
| **有声书** | `joyinside_book.c` / `joyinside_book.h` | 有声书播放控制：HTTP 下载、环形缓冲、播放任务、ping 保活 |
| **鉴权签名** | `hmac_signature.c` / `hmac_signature.h` | HMAC-MD5 签名计算（accessKeyId/Secret/Nonce/Timestamp/botId） |
| **鉴权签名** | `joyinside_hmac.c` / `joyinside_hmac.h` | HMAC-SHA256 / HMAC-MD5 / MD5 / 字节转十六进制工具 |
| **JWT 计算** | `jwt.c` / `jwt.h` | 生成 JWT（HS256，Base64Url 编码） |
| **WSS 参数** | `ws_params.c` / `ws_params.h` | 生成 WSS 连接 URI 的鉴权查询串 |
| **设备注册** | `get_params.c` | 用 AccessKey 换取 accessToken，再注册设备获取 botId |
| **Base64** | `base64.c` / `base64.h` | Base64 编解码工具 |
| **配置占位** | `params.h` | 历史默认鉴权常量已移除；凭据统一通过 NVS / UART / `setpid` 下发 |

---

## 二、核心模块：joyinside.h / joyinside.c

### 2.1 文件作用

`joyinside.c` 是整个模块的「大脑」，承担以下职责：

- **连接管理**：建立 / 断开 / 查询 WSS 连接状态
- **鉴权**：加载 accesskey_id / accesskey_secret / botid / device_token，生成带 HMAC 签名的连接 URI；JWT 在对话初始化事件中作为 `deviceToken` 上送
- **消息分发**：采用「分发表」模式，按 `contentType` 和 `eventType` 两级分发云端下发的 JSON 消息
- **音频收发**：上行音频（OPUS/PCM）发送、下行 TTS 音频写入环形缓冲供播放任务消费
- **有声书控制**：解析 AUDIO_BOOK 消息，触发有声书播放 / 停止
- **事件广播**：通过 `joyinside_set_event()` 向应用层广播连接状态与业务事件
- **保活定时器**：空闲超时自动断连，节省资源

### 2.2 核心数据结构

```c
struct joyinside {
    int status;                          // 当前连接状态（预留）
    audio_message_t *msg;                // 音频消息封装（携带 mid/uid 等协议字段）
    esp_websocket_client_handle_t client;// WebSocket 客户端句柄
    char *text_data;                     // 文本帧接收缓冲区（PSRAM）
    int text_data_len;                   // 文本缓冲区当前有效字节数
    char botid[64];                      // 机器人/智能体 ID
    char accesskey_id[64];               // 访问密钥 ID
    char accesskey_secert[64];           // 访问密钥 Secret（源码拼写为 secert）
    char device_token[64];               // 设备令牌（JWT 签名密钥）
    joyinside_timer_t *timer;            // 连接保活/断连超时定时器
    uint64_t bin_recv_count;             // 已接收二进制音频字节数
    uint64_t bin_send_count;             // 已发送二进制音频字节数
    ringbuf_handle_t rb;                 // 下行 TTS 音频环形缓冲
    tts_status_t tts_status;             // 当前 TTS 状态
    bool running;                        // 模块运行标志
};
```

全局单例 `_g_joyinside` 保存唯一上下文，所有接口围绕它展开。

### 2.3 对外 API 说明

以下签名与 `main/joyinside/joyinside.h` 一致：

| 函数 | 说明 |
|------|------|
| `char *joyinside_botid_get()` | 获取当前机器人 ID（botid），未初始化返回 `NULL` |
| `char *joyinside_devtoken_get()` | 获取当前设备令牌（device_token），未初始化返回 `NULL` |
| `char *joyinside_uid_get()` | **仅在头文件中声明，当前无实现**，勿调用 |
| `int joyinside_cloud_init()` | 初始化模块（单例，无参数） |
| `void joyinside_cloud_deinit()` | 释放模块资源 |
| `int joyinside_cloud_connect()` | 建立 WSS 连接，返回 `JOYINSIDE_ERR_*` |
| `int joyinside_cloud_disconnect()` | 断开 WSS 连接 |
| `int joyinside_cloud_is_connected()` | 查询是否已连接（返回 1/0） |
| `int joyinside_cloud_timer_reset()` | 重置保活定时器（30 分钟） |
| `int joyinside_cloud_chat_update()` | 发送对话初始化事件（`CLIENT_VOICE_CHAT_UPDATE`） |
| `int joyinside_cloud_chat_reset()` | 重置音频消息状态 |
| `void joyinside_cloud_chat_interrupt()` | 发送对话中断事件 |
| `void joyinside_cloud_chat_audio_finish()` | 发送音频结束事件 |
| `int joyinside_cloud_text_input(char *text)` | 发送文本输入，返回 0 / -1 |
| `int joyinside_cloud_text_to_speech(char *text)` | 先打断当前应答，再请求 TTS，返回 0 / -1 |

### 2.4 消息分发表机制

`joyinside.c` 的核心是「分发表」模式，共有四张表：

**第一级：contentType → 处理函数**（`content_process_table`）

| contentType | 处理函数 | 说明 |
|-------------|----------|------|
| `EVENT` | `d_event_func` | 事件类消息，按 eventType 二次分发 |
| `TTS` | `d_tts_func` | TTS 音频（Base64 解码后写入环形缓冲） |
| `ASR` | `d_asr_func` | 语音识别结果 |
| `AGENT` | `d_agent_func` | 智能体消息（当前空实现） |
| `ACTIVITY` | `d_activity_func` | 活动消息（当前空实现） |
| `PONG` | `d_pong_func` | PONG 消息（当前空实现） |
| `AUDIO_BOOK` | `d_book_func` | 有声书消息，按 eventType 二次分发 |

**第二级：eventType → 处理函数**（`event_process_table`，针对 EVENT）

| eventType | 处理函数 | 说明 |
|-----------|----------|------|
| `CFG_BOT_EVENT` | `e_cfg_func` | 机器人配置（空实现） |
| `SERVER_VOICE_CHAT_UPDATED` | `e_chat_update_func` | 对话状态更新（空实现） |
| `CALL_AGENT_START_EVENT` | `e_agent_start_func` | 智能体开始应答（空实现） |
| `EMPTY_CONTENT` | `e_empty_content_func` | 空内容（空实现） |
| `TTS_SENTENCE_START` | `e_tts_sentence_start_func` | TTS 单句开始，下发文本给 MCU |
| `TTS_COMPLETE` | `e_tts_complete_func` | TTS 播报完成 |
| `COMPLETE` | `e_complete_func` | 整轮对话完成（空实现） |
| `CALL_AGENT_INTERRUPTED` | `e_interrupted_func` | 智能体被中断，广播中断事件 |
| `VOICE_CHAT_EXIT_EVENT` | `e_chat_exit_func` | 语音对话退出 |
| `CALL_INTENT_END_EVENT` | `e_call_end_func` | 意图结束（空实现） |
| `CALL_SKILL_EVENT` | `e_call_skill` | 技能调用事件 |

**第三级：技能 eventType → 处理函数**（`skill_event_process_table`）

| 技能 | 处理函数 | 说明 |
|------|----------|------|
| `EXIT_CHAT` | `e_call_skill_exit_chat` | 退出对话 |
| `CHECK_BATTERY` | `e_call_skill_check_battery` | 查询电量（空实现） |
| `VOLUME_UP` | `e_call_skill_volume_up` | 音量增大（空实现） |
| `VOLUME_DOWN` | `e_call_skill_volume_down` | 音量减小（空实现） |
| `VOLUME_SET` | `e_call_skill_volume_set` | 设置音量（空实现） |
| `VOLUME_MAX` | `e_call_skill_volume_max` | 音量最大（空实现） |
| `VOLUME_MIN` | `e_call_skill_volume_min` | 音量最小（空实现） |

**第四级：有声书 eventType → 处理函数**（`book_process_table`）

| eventType | 处理函数 | 说明 |
|-----------|----------|------|
| `AUDIO_BOOK_PLAY` | `b_play_func` | 开始播放有声书 |
| `AUDIO_BOOK_STOP` | `b_stop_func` | 停止播放有声书 |
| `AUDIO_BOOK_PANG` | `b_pang_func` | ping 回应（仅记录日志） |

> 情绪表达通过 `e_call_skill_emotion` 处理，支持 23 种情绪词（happy/inquisitive/coquetry/shy/exciting/expect/peace/anxious/sorrowful/wronged/disappoint/shock/sad/confused/hesitate/angry/fear/hate/blamed/sick/disdainful/disagree/nod），匹配成功后通过 `protocol_write_emotion_text()` 经 UART 下发 MCU。

---

## 三、音频消息模块：audio_message.h / audio_message.c

### 3.1 文件作用

负责将音频数据封装成标准协议消息并发送到云端。核心结构 `audio_message_t` 携带协议字段：

```c
typedef struct {
    char mid[UUID_STRING_LEN+1];   // 消息唯一标识符（36 字符 UUID）
    char *uid;                     // 用户 ID
    char *send_buffer;             // 发送缓冲区
    int send_buffer_len;           // 发送缓冲区长度
    int index;                     // 音频分片索引
} audio_message_t;
```

### 3.2 主要接口

| 函数 | 说明 |
|------|------|
| `audio_message_t *audio_message_create(const char *uid)` | 创建音频消息（PSRAM 分配，生成 mid） |
| `int audio_message_send(void *ctx, audio_message_t *msg, const uint8_t *audio_data, size_t data_len)` | 发送音频数据（Base64 编码后构造 JSON） |
| `int audio_init_event_send(void *ctx, audio_message_t *msg)` | 发送对话初始化事件（内含 JWT `deviceToken`） |
| `int audio_finish_event_send(void *ctx, audio_message_t *msg)` | 发送音频结束事件 |
| `int audio_interrupt_send(void *ctx, audio_message_t *msg)` | 发送中断事件 |
| `int audio_ping_send(void *ctx, audio_message_t *msg)` | 发送 PING 保活 |
| `int audio_text_input_send(void *ctx, audio_message_t *msg, char *text)` | 发送文本输入 |
| `int audio_text_to_speech(void *ctx, audio_message_t *msg, char *text)` | 发送 TTS 请求（注意函数名不是 `audio_text_to_speech_send`） |
| `int audio_message_book_play(audio_message_t *msg, char *bookid, char *chapterid)` | 发送有声书播放消息 |
| `int audio_message_book_stop(audio_message_t *msg, char *bookid, char *chapterid, int progress, bool finish)` | 发送有声书停止消息 |
| `int audio_message_book_ping(audio_message_t *msg)` | 发送有声书 ping 消息 |
| `void audio_message_reset(audio_message_t *msg)` | 重置消息状态（清空 mid） |
| `void audio_message_free(audio_message_t *msg)` | 释放消息资源 |

---

## 四、有声书模块：joyinside_book.h / joyinside_book.c

### 4.1 文件作用

实现有声书播放的完整链路：接收云端下发的书籍信息 → HTTP 下载音频 → 写入环形缓冲 → 播放任务消费 → ping 保活。

### 4.2 主要接口

| 函数 | 说明 |
|------|------|
| `int joyinside_book_init()` | 初始化有声书模块 |
| `int joyinside_book_finish()` | 释放有声书资源 |
| `int audio_book_play(audio_message_t *msg, char *id, char *chapter_id, char *audio_url, int total_length, int progress)` | 解析书籍信息并启动播放 |
| `int audio_book_stop()` | 停止播放（计算进度并发送停止消息） |
| `void joyinside_book_play_start()` / `void joyinside_book_play_stop()` | 播放任务启停 |
| `void joyinside_book_download_start()` / `void joyinside_book_download_stop()` | 下载任务启停 |
| `bool joyinside_book_is_download()` | 是否正在下载 |
| `bool joyinside_book_is_playing()` | 是否正在播放 |
| `bool joyinside_book_is_process()` | 是否有声书处理中 |
| `int joyinside_book_ping()` | 发送有声书 ping 保活 |
| `int audio_wakeup_book_continue()` / `int audio_wakeup_book_stop()` | 唤醒后继续 / 停止播放 |

> 有声书下载采用 HTTP Range 续传，音频数据写入环形缓冲，由播放任务消费；播放期间通过 `BOOK_PING_TIMEOUT`（`2*1000` 毫秒）周期发送 ping 保活。

---

## 五、鉴权与连接参数

### 5.1 hmac_signature.h / hmac_signature.c：HMAC-MD5 签名

函数签名（参数顺序即调用顺序）：

```c
int joyinside_cloud_signature(char *accessKeyID,
        char *accessKeySecret,
        char *accessNonce,
        char *accessTimestamp,
        char *botId,
        char hexdigest[33]);
```

计算规则：

1. 取 5 个参数：`accessVersion`（固定 `"V2"`）、`accessTimestamp`、`accessNonce`、`accessKeyId`、`botId`。
2. 将 key 全部转小写后按字典序排序，得到固定顺序：
   `accesskeyid` → `accessnonce` → `accesstimestamp` → `accessversion` → `botid`。
3. 拼接为 `key=value&...`：
   `accesskeyid=<ID>&accessnonce=<nonce>&accesstimestamp=<ms>&accessversion=V2&botid=<botid>`（key 全部小写）。
4. 以 `accessKeySecret` 为密钥做 HMAC-MD5。
5. 输出 32 位小写十六进制到 `hexdigest[33]`。

> `botId` 为 `NULL` 时只参与 4 个参数（用于 `get_params.c` 换取 accessToken 的场景）。

### 5.2 joyinside_hmac.h / joyinside_hmac.c：底层摘要工具

```c
joyinside_err_t hmac_sha256_sign(const unsigned char *key, size_t key_len,
        const unsigned char *data, size_t data_len, uint8_t *output);
joyinside_err_t hmac_md5_sign(const unsigned char *key, size_t key_len,
        const unsigned char *data, size_t data_len, uint8_t *output);
char *bytes_to_hex(const uint8_t *bytes, int length);
int md5_sum(char *data, int len, char hash[33]);
```

### 5.3 jwt.h / jwt.c：设备令牌 JWT

```c
int xiot_jwt_calculation(const char *did, const char *device_token, char *jwt_data);
```

- Header 固定：`{"typ":"JWT","alg":"HS256"}`。
- Payload：`{"did":"...","timestamp": <秒级时间戳>}`（冒号后有一个空格）。
- Header 与 Payload 分别做 Base64Url 编码（`-`/`_`，省略 `=` 填充）。
- 以 `device_token` 为密钥，对 `header.payload` 做 HMAC-SHA256。
- 签名结果再做 Base64Url 编码，拼成 `header.payload.signature` 写入调用者提供的 `jwt_data`（调用方缓冲区至少 256 字节）。

### 5.4 ws_params.h / ws_params.c：WSS 查询参数

```c
char *ws_generate_auth_params(const char *accessKeyID,
                              const char *accessKeySecret,
                              const char *botid,
                              const char *version,
                              char access_sign[33]);
```

- `version` 仅支持 `"V2"`（`strcasecmp` 比较，其他值返回 `NULL`）。
- 返回值为 `malloc` 分配的查询串，调用方负责 `free`；`access_sign` 输出 32 位十六进制签名。
- 生成 `nonce`（16 字符随机串）、`timestamp`（毫秒字符串）、`requestId`（UUID）、`sessionId`（`<requestId>-<timestamp>`）。

拼接到 WSS 地址后的完整参数顺序为：

```text
?interruptCleanAsrBuf=true
 &feature=AUDIO_BOOK_V2
 &botId=<botid>
 &sessionId=<requestId>-<timestamp>
 &requestId=<requestId>
 &accessKeyId=<accessKeyID>
 &accessTimestamp=<ms>
 &accessNonce=<nonce>
 &accessVersion=V2
 &accessSign=<HMAC-MD5 签名>
```

完整 URL 由 `joyinside.c` 的 `generate_cloud_uri()` 拼接：

```text
wss://joyinside.jd.com/soulmate/voiceCall/v4 + 上述查询串
```

> `interruptCleanAsrBuf=true` 与 `feature=AUDIO_BOOK_V2` 是固定参数，不在函数入参中。

### 5.5 get_params.c：设备注册（换取 accessToken / botId）

无头文件，`request_botid()` 由 `main/main.c` 通过 `extern` 声明调用：

```c
int request_botid(char *acccesskey_id, char *accesskey_secert,
                  char *did, char *vendorid);
```

内部流程（静态回调 `get_token_cb` / `request_botid_cb`）：

1. 生成毫秒时间戳与随机 nonce，调用 `joyinside_cloud_signature(..., botId=NULL, sign)`。
2. `POST https://joyinside.jd.com/auth/getToken`，`Content-Type: application/json`，请求体字段：
   `accessVersion` / `accessTimestamp` / `accessNonce` / `accessKeyId` / `accessSign` / `vendorId`。
3. 从响应中取 `accessToken`，组装 `Authorization: Bearer <accessToken>`。
4. `POST https://joyinside.jd.com/device/register`，请求体字段：
   `appId`、`deviceId`（`<did>#<md5(did)>`）、`type`（`"PHYSICAL_ROBOT"`）、`vendorId`、`name`（`"JD_AIoT"`）、`resourceAuthedList`（`["WANG_YI_CLOUD"]`）。
5. 响应 `state == "SUCCESS"` 时，把 `data` 写入 KV 键 `JOYINSIDE_KV_JOYINSIDE_BOTID`。

---

## 六、工具与常量

### 6.1 base64.h / base64.c

```c
size_t joyinside_base64_encode_len(size_t input_length);
int joyinside_base64_encode(unsigned char *dst, size_t dlen,
                            const unsigned char *src, size_t slen);
size_t joyinside_base64_decode_len(size_t input_length);
int joyinside_base64_decode(unsigned char *dst, size_t dlen,
                            const unsigned char *src, size_t slen);
```

编码成功返回 0；解码成功返回实际解码长度；失败返回 -1。

### 6.2 params.h（已移除默认凭据）

该文件原先内置了示例产品的 `ACCESSKEY_ID`、`ACCESSKEY_SECRET`、`APPID` 与
`VENDORID`，开源版本已全部移除。现在凭据只能通过以下途径下发：

1. 产线：UART 命令 `0x0201`；
2. 调试：控制台命令 `setpid <pid> <appid> <accesskey_id> <accesskey_secret> <vendorid>`；
3. 运行期：写入 NVS 的 KV（key 定义见 `main/dev_info/dev_info.h`）。

> 禁止在源码中硬编码任何真实凭据；`CLOUD_VERSION` 由 `joyinside.c` 内部定义。

---

## 七、完整使用流程

以下基于 `joyinside.c` 的接口，说明外部应用如何接入 JoyInside 云服务。

### 7.1 初始化

```c
// 1. 初始化云连接模块（单例，内部创建定时器、环形缓冲、TTS 播放任务、WebSocket 客户端）
int ret = joyinside_cloud_init();
if (ret != JOYINSIDE_ERR_OK) {
    // 初始化失败处理
}
```

`joyinside_cloud_init()` 内部完成：

- 分配 `_g_joyinside` 上下文并清零
- 创建保活定时器 `Ai_cloud`（回调 `joyinside_cloud_timer_callback`，重置值为 `WSS_DISCONECT_TIMEOUT` = 30 分钟）
- 创建 1 MB TTS 环形缓冲 `rb`（`TTS_RB_SIZE = 1024*1024`）
- 创建 TTS 播放任务 `tts_play_task`（绑定 Core 1，4 KB PSRAM 栈）
- 初始化 WebSocket 客户端（TLS 证书束、禁用自动重连、5 秒建连超时、10 秒 ping 间隔、3 分钟 pingpong 超时）
- 分配 16 KB 文本接收缓冲（`WS_FRAME_MAX = 16*1024`，PSRAM）
- 创建音频消息封装 `audio_message_create(did_get())`
- 注册 WebSocket 事件回调 `joyinside_event_handler`

### 7.2 建立连接

```c
// 2. 建立 WSS 连接（内部完成鉴权参数加载 + HMAC 签名 + 启动客户端）
ret = joyinside_cloud_connect();
if (ret != JOYINSIDE_ERR_OK) {
    // 连接失败处理
}
```

`joyinside_cloud_connect()` 内部流程：

1. 校验初始化状态与系统时间（`joyinside_get_timestamp_sec() < 1747929600` 时拒绝，即 2025-05-23 之前）
2. 检查是否已连接（避免重复连接）
3. 从 KV 存储加载 `accesskey_id` / `accesskey_secret` / `botid` / `device_token`
4. 调用 `generate_cloud_uri()` → `ws_generate_auth_params()` 生成带签名的 WSS URI
5. `esp_websocket_client_set_uri()` 后启动 WebSocket 客户端

连接成功后，通过事件回调广播 `JOYINSIDE_EVENT_AI_CLOUD_CONNECTED`（事件 ID 16）。

> `device_token` 加载后会校验非空，但 WSS URI 只使用 AccessKey HMAC 参数；`device_token` 仅用于 JWT。

### 7.3 发起对话

```c
// 3. 发起一轮新对话（通知云端开始新一轮语音交互）
joyinside_cloud_chat_update();
```

该函数通过 `audio_init_event_send()` 发送 `contentType = "EVENT"`、`eventType = "CLIENT_VOICE_CHAT_UPDATE"` 的消息，并携带 JWT `deviceToken`。

### 7.4 上行音频

音频采集完成后，通过 `audio_message_send()` 发送音频数据（Base64 编码后构造 JSON 发送）。采集结束时调用：

```c
// 4. 音频采集结束，通知云端
joyinside_cloud_chat_audio_finish();
```

### 7.5 接收下行消息

云端下发的消息由 `joyinside_event_handler` → `joyinside_ws_data_process` 接收：

- 文本帧累积到 `text_data`（16 KB），用 `cJSON_ParseWithOpts` 按 JSON 边界逐条解析，交给 `cloud_recv_process()` 分发
- 二进制帧直接写入 TTS 环形缓冲，由 `tts_play_task` 消费播放

各 contentType 的处理结果：

- **TTS 音频**：Base64 解码后写入环形缓冲，由 `tts_play_task` 消费播放
- **ASR 结果**：过滤提示词后下发 MCU（`protocol_write_asr_text()`），`IS_FINAL` 时广播 ASR 事件
- **TTS 文本**：`TTS_SENTENCE_START` 事件将文本通过 UART 下发 MCU
- **技能事件**：`CALL_SKILL_EVENT` 触发情绪表达 / 音量控制等
- **有声书**：`AUDIO_BOOK_PLAY` 触发播放，`AUDIO_BOOK_STOP` 触发停止

### 7.6 打断 / 文本交互

```c
// 5. 打断当前智能体应答
joyinside_cloud_chat_interrupt();

// 6. 文本输入
joyinside_cloud_text_input("今天天气怎么样");

// 7. 文本转语音（TTS）
joyinside_cloud_text_to_speech("你好，我是东东");
```

`joyinside_cloud_text_to_speech()` 内部会先调用 `joyinside_cloud_chat_interrupt()`，再发送 TTS 请求。

### 7.7 断开与释放

```c
// 8. 断开连接
joyinside_cloud_disconnect();

// 9. 释放全部资源
joyinside_cloud_deinit();
```

`joyinside_cloud_deinit()` 实际释放：WebSocket 客户端、文本缓冲、定时器、TTS 解码缓冲、`_g_joyinside` 上下文。

> 当前实现未调用 `audio_message_free(_g_joyinside->msg)`，`audio_message_t` 及其 `mid` 之外的动态字段不会在此释放；如需彻底释放应在 `deinit` 中补充（属于源码改进项，本文不修改源码）。

---

## 八、事件广播机制

模块通过 `joyinside_set_event()` 向应用层广播事件。事件枚举定义于 [`main/state.h`](../main/state.h)，该枚举从 1 开始，JoyInside 相关事件的实际 ID 如下：

| 事件 | 枚举值 | 触发时机 |
|------|--------|----------|
| `JOYINSIDE_EVENT_AI_CLOUD_CONNECTED` | 16 | WSS 连接成功（`WEBSOCKET_EVENT_CONNECTED`） |
| `JOYINSIDE_EVENT_AI_CLOUD_DISCONNECT` | 17 | WSS 断开 / 关闭 / 结束 |
| `JOYINSIDE_EVENT_AI_CLOUD_CONNECT_ERR` | 18 | WebSocket 错误事件 |
| `JOYINSIDE_EVENT_AI_CLOUD_CHAT_INTERRUPT` | 19 | 收到 `CALL_AGENT_INTERRUPTED` |
| `JOYINSIDE_EVENT_AI_CLOUD_CHAT_ASR` | 20 | ASR `IS_FINAL` 且处于对话中 |
| `JOYINSIDE_EVENT_AI_CLOUD_CHAT_EXIT` | 21 | 已定义，但当前无 `joyinside_set_event()` 调用点 |
| `JOYINSIDE_EVENT_AI_CLOUD_BOOK_PLAY` | 22 | 收到 `AUDIO_BOOK_PLAY` |
| `JOYINSIDE_EVENT_AI_CLOUD_BOOK_STOP` | 23 | 收到 `AUDIO_BOOK_STOP` |

应用层可注册这些事件回调，实现 UI / 状态机联动；`main/main.c` 中将 `JOYINSIDE_EVENT_AI_CLOUD_BOOK_PLAY/STOP` 映射到 `joyinside_cloud_book_play/stop`。

> 上表数值来自当前 `state.h` 的枚举顺序；若后续在 `JOYINSIDE_EVENT_AI_CLOUD_CONNECTED` 之前插入新事件，数值会整体偏移。代码中应始终使用枚举名，不要硬编码数值。

---

## 九、注意事项

1. **单例设计**：`joyinside_cloud_init()` 只能调用一次，重复调用返回 `JOYINSIDE_ERR_FAIL`。
2. **鉴权参数**：`accesskey_id` / `accesskey_secret` / `botid` / `device_token` 需预先写入 KV 存储，连接时自动加载；任一为空则连接返回 `JOYINSIDE_ERR_INVALID_ARG`。
3. **内存管理**：TTS 解码缓冲、文本接收缓冲、音频消息均使用 PSRAM 分配；`deinit` 时释放文本缓冲、WebSocket 客户端、定时器、TTS 解码缓冲与上下文（`audio_message_t` 当前未释放，见 §7.7）。
4. **连接 URI 敏感**：URI 含鉴权签名，代码只打印长度和「已生成」提示，不打印明文；调试时不得自行打印完整 URI。
5. **WSS 参数顺序**：`interruptCleanAsrBuf` 与 `feature` 固定在最前，后续参数顺序由 `ws_generate_auth_params()` 固定，云端按同名参数解析，不依赖顺序但不要遗漏。

---

## 十、相关文档

- [UART 协议规范](uart-protocol.md) — 模组与 MCU 的 AT 帧协议、命令字表
- [Main 应用层 API](main.md) — `main/joyinside` 在应用层的调用关系
- [Components 模块 API](components.md) — `xcp_client` 等云端组件说明
- [快速开始](quick-start.md) — 配网、烧录与串口调试

---

*文档版本：v1.7.19 · 最后更新：2026-11-23*
