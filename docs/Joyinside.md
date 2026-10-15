# JoyInside 云连接模块使用指南

> 本文档基于 `main/joyinside/` 目录下的源码编写，介绍各文件的作用、接口含义，以及基于 `joyinside.c` 的完整使用流程。

---

## 一、目录总览

`main/joyinside/` 是设备与 JoyInside AI 云端进行语音交互的核心模块，负责建立并维护 WebSocket（WSS）连接，完成鉴权、协议消息收发、音频上下行、有声书播放等功能。

目录下共有 18 个文件，按职责可分为以下几类：

| 分类 | 文件 | 作用 |
|------|------|------|
| **核心模块** | `joyinside.c` / `joyinside.h` | 云连接主流程：WSS 建连、消息分发表、事件广播、定时器、TTS 播放任务 |
| **音频消息** | `audio_message.c` / `audio_message.h` | 音频消息封装（mid/uid/index/send_buffer），构造并发送各类协议 JSON |
| **有声书** | `joyinside_book.c` / `joyinside_book.h` | 有声书播放控制：HTTP 下载、环形缓冲、播放任务、ping 保活 |
| **鉴权签名** | `hmac_signature.c` / `hmac_signature.h` | HMAC-MD5 签名计算（accessKeyId/Secret/Nonce/Timestamp/botId） |
| **鉴权签名** | `joyinside_hmac.c` / `joyinside_hmac.h` | HMAC-SHA256 / HMAC-MD5 / MD5 / 字节转十六进制工具 |
| **JWT 计算** | `jwt.c` / `jwt.h` | 生成 JWT（HS256，Base64Url 编码） |
| **WSS 参数** | `ws_params.c` / `ws_params.h` | 生成 WSS 连接 URI 的鉴权参数字符串 |
| **设备注册** | `get_params.c` | 获取 botId 与 accessToken（HTTP 请求设备注册接口） |
| **Base64** | `base64.c` / `base64.h` | Base64 编解码工具 |
| **配置常量** | `params.h` | 默认鉴权常量（ACCESSKEY_ID/SECRET/APPID/VENDORID 等） |

---

## 二、核心模块：joyinside.h / joyinside.c

### 2.1 文件作用

`joyinside.c` 是整个模块的「大脑」，承担以下职责：

- **连接管理**：建立 / 断开 / 查询 WSS 连接状态
- **鉴权**：加载 accesskey_id / accesskey_secret / botid / device_token，生成带 HMAC 签名的连接 URI
- **消息分发**：采用「分发表」模式，按 `contentType` 和 `eventType` 两级分发云端下发的 JSON 消息
- **音频收发**：上行音频（OPUS/PCM）发送、下行 TTS 音频写入环形缓冲供播放任务消费
- **有声书控制**：解析 AUDIO_BOOK 消息，触发有声书播放 / 停止
- **事件广播**：通过 `joyinside_event` 事件总线向应用层广播连接状态与业务事件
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
    char accesskey_secert[64];           // 访问密钥 Secret
    char device_token[64];               // 设备令牌（JWT）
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

| 函数 | 说明 |
|------|------|
| `joyinside_botid_get()` | 获取当前机器人 ID（botid） |
| `joyinside_devtoken_get()` | 获取当前设备令牌（JWT） |
| `joyinside_uid_get()` | 获取用户 ID |
| `joyinside_cloud_init()` | 初始化模块（单例，无参数） |
| `joyinside_cloud_deinit()` | 释放模块资源 |
| `joyinside_cloud_connect()` | 建立 WSS 连接 |
| `joyinside_cloud_disconnect()` | 断开 WSS 连接 |
| `joyinside_cloud_is_connected()` | 查询是否已连接（返回 1/0） |
| `joyinside_cloud_timer_reset()` | 重置保活定时器 |
| `joyinside_cloud_chat_update()` | 发送对话初始化事件 |
| `joyinside_cloud_chat_reset()` | 重置音频消息状态 |
| `joyinside_cloud_chat_interrupt()` | 发送对话中断事件 |
| `joyinside_cloud_chat_audio_finish()` | 发送音频结束事件 |
| `joyinside_cloud_text_input(char *text)` | 发送文本输入 |
| `joyinside_cloud_text_to_speech(char *text)` | 请求 TTS 合成 |

### 2.4 消息分发表机制

`joyinside.c` 的核心是「分发表」模式，通过三级表实现消息路由：

**第一级：contentType → 处理函数**（`content_process_table`）

| contentType | 处理函数 | 说明 |
|-------------|----------|------|
| `EVENT` | `d_event_func` | 事件类消息，按 eventType 二次分发 |
| `TTS` | `d_tts_func` | TTS 音频（Base64 解码） |
| `ASR` | `d_asr_func` | 语音识别结果 |
| `AGENT` | `d_agent_func` | 智能体消息（未使用） |
| `ACTIVITY` | `d_activity_func` | 活动消息（未使用） |
| `PONG` | `d_pong_func` | PONG 消息（未使用） |
| `AUDIO_BOOK` | `d_book_func` | 有声书消息，按 eventType 二次分发 |

**第二级：eventType → 处理函数**（`event_process_table`，针对 EVENT）

| eventType | 处理函数 | 说明 |
|-----------|----------|------|
| `CFG_BOT_EVENT` | `e_cfg_func` | 机器人配置（未使用） |
| `SERVER_VOICE_CHAT_UPDATED` | `e_chat_update_func` | 对话状态更新（未使用） |
| `CALL_AGENT_START_EVENT` | `e_agent_start_func` | 智能体开始应答 |
| `EMPTY_CONTENT` | `e_empty_content_func` | 空内容（未使用） |
| `TTS_SENTENCE_START` | `e_tts_sentence_start_func` | TTS 单句开始，下发文本给 MCU |
| `TTS_COMPLETE` | `e_tts_complete_func` | TTS 播报完成 |
| `COMPLETE` | `e_complete_func` | 整轮对话完成（未使用） |
| `CALL_AGENT_INTERRUPTED` | `e_interrupted_func` | 智能体被中断 |
| `VOICE_CHAT_EXIT_EVENT` | `e_chat_exit_func` | 语音对话退出 |
| `CALL_INTENT_END_EVENT` | `e_call_end_func` | 意图结束（未使用） |
| `CALL_SKILL_EVENT` | `e_call_skill` | 技能调用事件 |

**第三级：技能 eventType → 处理函数**（`skill_event_process_table`）

| 技能 | 处理函数 | 说明 |
|------|----------|------|
| `EXIT_CHAT` | `e_call_skill_exit_chat` | 退出对话 |
| `CHECK_BATTERY` | `e_call_skill_check_battery` | 查询电量（未实现） |
| `VOLUME_UP` / `VOLUME_DOWN` / `VOLUME_SET` / `VOLUME_MAX` / `VOLUME_MIN` | 对应处理函数 | 音量控制（未实现） |

> 情绪表达通过 `e_call_skill_emotion` 处理，支持 23 种情绪词（happy/inquisitive/coquetry/shy/exciting/expect/peace/anxious/sorrowful/wronged/disappoint/shock/sad/confused/hesitate/angry/fear/hate/blamed/sick/disdainful/disagree/nod），匹配成功后通过 UART 下发 MCU 驱动表情动作。

---

## 三、音频消息模块：audio_message.h / audio_message.c

### 3.1 文件作用

负责将音频数据封装成标准协议消息并发送到云端。核心结构 `audio_message_t` 携带协议字段：

```c
typedef struct {
    char mid[UUID_STRING_LEN+1];   // 消息唯一标识符
    char *uid;                     // 用户 ID
    char *send_buffer;             // 发送缓冲区
    int send_buffer_len;           // 发送缓冲区长度
    int index;                     // 音频分片索引
} audio_message_t;
```

### 3.2 主要接口

| 函数 | 说明 |
|------|------|
| `audio_message_create(uid)` | 创建音频消息（PSRAM 分配，生成 mid） |
| `audio_message_send(ctx, msg, data, len)` | 发送音频数据（Base64 编码后构造 JSON） |
| `audio_init_event_send(ctx, msg)` | 发送对话初始化事件（含 JWT 鉴权） |
| `audio_finish_event_send(ctx, msg)` | 发送音频结束事件 |
| `audio_interrupt_send(ctx, msg)` | 发送中断事件 |
| `audio_ping_send(ctx, msg)` | 发送 PING 保活 |
| `audio_text_input_send(ctx, msg, text)` | 发送文本输入 |
| `audio_text_to_speech(ctx, msg, text)` | 发送 TTS 请求 |
| `audio_message_book_play(msg, bookid, chapterid)` | 发送有声书播放消息 |
| `audio_message_book_stop(msg, bookid, chapterid, progress, finish)` | 发送有声书停止消息 |
| `audio_message_book_ping(msg)` | 发送有声书 ping 消息 |
| `audio_message_reset(msg)` | 重置消息状态（清空 mid） |
| `audio_message_free(msg)` | 释放消息资源 |

---

## 四、有声书模块：joyinside_book.h / joyinside_book.c

### 4.1 文件作用

实现有声书播放的完整链路：接收云端下发的书籍信息 → HTTP 下载音频 → 写入环形缓冲 → 播放任务消费 → ping 保活。

### 4.2 主要接口

| 函数 | 说明 |
|------|------|
| `joyinside_book_init()` | 初始化有声书模块 |
| `joyinside_book_finish()` | 释放有声书资源 |
| `audio_book_play(msg, id, chapter_id, audio_url, total_length, progress)` | 解析书籍信息并启动播放 |
| `audio_book_stop()` | 停止播放（计算进度并发送停止消息） |
| `joyinside_book_play_start()` / `joyinside_book_play_stop()` | 播放任务启停 |
| `joyinside_book_download_start()` / `joyinside_book_download_stop()` | 下载任务启停 |
| `joyinside_book_is_download()` | 是否正在下载 |
| `joyinside_book_is_playing()` | 是否正在播放 |
| `joyinside_book_is_process()` | 是否有声书处理中 |
| `joyinside_book_ping()` | 发送有声书 ping 保活 |
| `audio_wakeup_book_continue()` / `audio_wakeup_book_stop()` | 唤醒后继续 / 停止播放 |

> 有声书下载采用 HTTP Range 续传，音频数据写入环形缓冲，由播放任务消费；播放期间通过 `BOOK_PING_TIMEOUT`（2 秒）周期发送 ping 保活。

---

## 五、鉴权签名模块

### 5.1 hmac_signature.h / hmac_signature.c

`joyinside_cloud_signature()`：计算 HMAC-MD5 签名。将 `accessVersion` / `accessTimestamp` / `accessNonce` / `accessKeyId` / `botId` 五个参数按 key 字典序排序后拼接成 `key=value&...` 字符串，以 `accessKeySecret` 为密钥做 HMAC-MD5，输出 32 位十六进制签名。

### 5.2 joyinside_hmac.h / joyinside_hmac.c

提供底层加密工具：
- `hmac_sha256_sign()`：HMAC-SHA256 签名
- `hmac_md5_sign()`：HMAC-MD5 签名
- `bytes_to_hex()`：字节数组转十六进制字符串
- `md5_sum()`：MD5 摘要（输出 32 位十六进制）

### 5.3 jwt.h / jwt.c

`xiot_jwt_calculation(did, device_token, jwt_data)`：生成 JWT。Header 固定为 `{"typ":"JWT","alg":"HS256"}`，Payload 为 `{"did":"...","timestamp":...}`，使用 Base64Url 编码，以 `device_token` 为密钥做 HMAC-SHA256 签名，拼接成 `header.payload.signature` 格式。

### 5.4 ws_params.h / ws_params.c

`ws_generate_auth_params()`：生成 WSS 连接 URI 的鉴权参数字符串。生成 nonce、timestamp、HMAC 签名、requestId、sessionId，拼接成完整的 URL 查询参数（含 `botId` / `sessionId` / `requestId` / `accessKeyId` / `accessTimestamp` / `accessNonce` / `accessVersion` / `accessSign`）。

### 5.5 get_params.c

设备注册相关：
- `request_botid()`：通过 HTTP POST 请求获取 botId 与 accessToken，并保存到 KV 存储
- 内部回调 `get_token_cb` / `request_botid_cb` 解析响应并持久化

---

## 六、工具与常量

### 6.1 base64.h / base64.c

标准 Base64 编解码工具：
- `joyinside_base64_encode_len()` / `joyinside_base64_decode_len()`：计算编解码后长度
- `joyinside_base64_encode()` / `joyinside_base64_decode()`：执行编解码

### 6.2 params.h

默认鉴权常量：
- `ACCESSKEY_ID` / `ACCESSKEY_SECRET`：访问密钥
- `APPID`：应用 ID
- `CLOUD_VERSION`：云版本（V2）
- `VENDORID`：厂商 ID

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
- 分配 `_g_joyinside` 上下文
- 创建保活定时器（`joyinside_cloud_timer_callback`）
- 创建 1MB TTS 环形缓冲 `rb`
- 创建 TTS 播放任务 `tts_play_task`（绑定 Core 1，PSRAM 栈）
- 初始化 WebSocket 客户端（SSL，禁用自动重连，5 秒建连超时）
- 分配 16KB 文本接收缓冲（PSRAM）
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
1. 校验初始化状态与系统时间（需晚于 2025.5.23）
2. 检查是否已连接（避免重复连接）
3. 从 KV 存储加载 `accesskey_id` / `accesskey_secret` / `botid` / `device_token`
4. 调用 `generate_cloud_uri()` 生成带签名的 WSS URI
5. 设置 URI 并启动 WebSocket 客户端

连接成功后，通过事件回调广播 `JOYINSIDE_EVENT_AI_CLOUD_CONNECTED`。

### 7.3 发起对话

```c
// 3. 发起一轮新对话（通知云端开始新一轮语音交互）
joyinside_cloud_chat_update();
```

### 7.4 上行音频

音频采集完成后，通过 `audio_message_send()` 发送音频数据（Base64 编码后构造 JSON 发送）。采集结束时调用：

```c
// 4. 音频采集结束，通知云端
joyinside_cloud_chat_audio_finish();
```

### 7.5 接收下行消息

云端下发的消息由 `joyinside_event_handler` → `joyinside_ws_data_process` 接收，文本帧按 JSON 边界逐条解析后交给 `cloud_recv_process` 分发：

- **TTS 音频**：Base64 解码后写入环形缓冲，由 `tts_play_task` 消费播放
- **ASR 结果**：过滤提示词后下发 MCU，`IS_FINAL` 时广播 ASR 事件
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

### 7.7 断开与释放

```c
// 8. 断开连接
joyinside_cloud_disconnect();

// 9. 释放全部资源
joyinside_cloud_deinit();
```

`joyinside_cloud_deinit()` 内部释放：文本缓冲、WebSocket 客户端、定时器、TTS 解码缓冲、音频消息、全局上下文。

---

## 八、事件广播机制

模块通过 `joyinside_set_event()` 向应用层广播以下事件（由 `joyinside_event_handler` 触发）：

| 事件 | 触发时机 |
|------|----------|
| `JOYINSIDE_EVENT_AI_CLOUD_CONNECTED` | WSS 连接成功 |
| `JOYINSIDE_EVENT_AI_CLOUD_CONNECT_ERR` | WSS 连接错误 |
| `JOYINSIDE_EVENT_AI_CLOUD_DISCONNECT` | WSS 断开 / 关闭 / 结束 |
| `JOYINSIDE_EVENT_AI_CLOUD_CHAT_INTERRUPT` | 智能体被中断 |
| `JOYINSIDE_EVENT_AI_CLOUD_CHAT_ASR` | ASR 识别完成（IS_FINAL） |
| `JOYINSIDE_EVENT_AI_CLOUD_BOOK_PLAY` | 有声书开始播放 |
| `JOYINSIDE_EVENT_AI_CLOUD_BOOK_STOP` | 有声书停止播放 |

应用层可注册这些事件回调，实现 UI / 状态机联动。

---

## 九、注意事项

1. **单例设计**：`joyinside_cloud_init()` 只能调用一次，重复调用返回 `JOYINSIDE_ERR_FAIL`。
2. **鉴权参数**：`accesskey_id` / `accesskey_secret` / `botid` / `device_token` 需预先写入 KV 存储，连接时自动加载。
3. **内存管理**：TTS 解码缓冲、文本接收缓冲、音频消息均使用 PSRAM 分配，`deinit` 时必须释放避免泄漏。
4. **连接 URI 敏感**：URI 含鉴权签名，禁止打印明文（代码中已用 debug 日志规避）。
5. **时间校验**：连接前会校验系统时间，早于 2025.5.23 会拒绝连接，需先完成 NTP 时间同步。