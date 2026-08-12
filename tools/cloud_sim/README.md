# JOYINSIDE 模拟器

PC 上用 Python + tkinter 复刻 ESP32 连接 JOYINSIDE AI 对话云的全流程, 用于无真机时验证云端协议 / 排查掉线 / 调试对话链路。

**只连 JOYINSIDE, 不连 XIOT** —— deviceId 直接用设备 SN (空片场景填 MAC), 不需要配网、不需要证书、不需要 JOS 网关。

## 依赖

```bash
pip install requests websocket-client pygame
```

(tkinter 随 Python 标准库自带; pygame 用于 AI 语音播报, 缺失时仅无声音, 其余功能正常)

## 运行

```bash
python cloud_sim.py
```

## 凭据

首次运行同目录生成 `credentials.json`, GUI 顶部填:

| 字段 | 说明 |
|---|---|
| accessKeyID / accessKeySecret | 产品 AK/SK (默认已填, 来自 `svc_dev_info.c`) |
| appId / vendorId | 产品身份 (默认已填) |
| sn | 设备 SN (空片场景填 MAC), register 时作 deviceId |
| botId | 由「获取 Token」自动填 |
| deviceToken | 纯 JOYINSIDE 场景无来源 (XIOT 派生值), 留空走 audio-only init |

填完点「保存凭据」。

## 使用流程

1. 填 `sn` (在「显示凭据」里填设备 SN/MAC) → 点「保存凭据」
2. 点「连接」**一次即可**:
   - 本地已有 `botId` → 直接 WSS 建连 + 自动发 `CLIENT_VOICE_CHAT_UPDATE` 开始会话
   - 没有 `botId` → 自动 getToken + device/register 拿 botId 回填保存, 再连 + 开始会话
3. 连接成功: 状态栏变绿底「🟢 已连接 JOYINSIDE」→「🟢 会话就绪, 可以发文字了」, 「连接」按钮变为禁用的「已连接」
4. 文字框输入文字 **回车即发** (`TEXT` 对话), Shift+回车换行
5. AI 回复: 对话 Tab 显示 `[RX] AI: xxx` 文本, 同时 **TTS mp3 自动经 pygame 从电脑喇叭播放** (BINARY 帧收集 → 边收边播)
6. 「打断」按钮发 `CLIENT_INTERRUPT` (先 `CLIENT_AUDIO_FINISH`) 并停止播放
7. 有声书由云端识别意图后**自动下发** `AUDIO_BOOK_PLAY` 事件: 自动下载 audioURL 播放 + 1s keepalive + 暂停/切集/barge-in 恢复
8. **TTS 合成区** (`CLIENT_INPUT_TEXT_TO_SPEECH`): 文本 → 参数(音色ID/音量/语速/采样率) → 合成 → mp3 保存到 `mp3/` 目录; 「批量合成」每行一条逐条合成; 「试听」播放最近一条

## 日志

- **对话** Tab: 提取关键字段, 蓝色=我发的, 绿色=AI 回复, 灰色=系统事件。一眼看出对话内容
- **原始帧** Tab: 完整 JSON 上下行帧, 调试协议用

## 协议要点 (已从固件源码核实)

- **getToken**: POST `https://joyinside.jd.com/auth/getToken`, body = `{accessVersion:"V2", accessTimestamp, accessNonce, accessKeyId, accessSign, vendorId}`。`accessSign` = HMAC-MD5(accessKeySecret, 四键小写排序拼 `k=v&k=v`)。回包 `{code:0, accessToken, expireIn, refreshToken, ...}`。
- **device/register**: POST `https://joyinside.jd.com/device/register`, header `Authorization: Bearer <accessToken>`, body = `{appId, deviceId:"<sn>#<md5(sn)>", type:"PHYSICAL_ROBOT", vendorId, name:"JD_AIoT", resourceAuthedList:["WANG_YI_CLOUD"]}`。回包 `{state:"SUCCESS", code:"0000", data:"<botId>"}`。
- **WSS**: `wss://joyinside.jd.com/soulmate/voiceCall/v4?<params>`, params 五键签名 (带 botId)。
- **会话 init**: `CLIENT_VOICE_CHAT_UPDATE`, mid=16随机字节hex, audio 块 `{binary:true, output:{codec:mp3,...}, input:{codec:opus,...}}`。
- **上行**: `CLIENT_INTERRUPT`、`CLIENT_INPUT_TEXT_TO_SPEECH`(音频合成/播报, 不触发智能体)、`TEXT`(发送对话内容, content.input —— 文字对话走这条, AI 流式回复文本+音频)、`AUDIO_BOOK_PLAY/STOP/PING`(带 t 时间戳)、`PING`(应用层心跳)。
- **下行**: `code==200` + `contentType` ∈ {EVENT/TTS/ASR/AGENT/ACTIVITY/PONG/AUDIO_BOOK}。BINARY 帧 = 流式 TTS mp3。

## 模块划分

| 文件 | 职责 | 对照固件源码 |
|---|---|---|
| `crypto.py` | `joyinside_sign` (HMAC-MD5 五键)、`md5_hex`、`jwt_hs256` | `ai_crypto.c` / `joyinside_jwt.c` |
| `config.py` | `credentials.json` 读写; 默认值来自 `svc_dev_info.c` | `svc_dev_info.c` |
| `joyinside_client.py` | getToken→register→WSS→会话 | `ai_auth.c` / `ai_ws_params.c` / `ai_outbound.c` / `ai_session.c` |
| `cloud_sim.py` | GUI: 凭据区 / 控制区 / 会话区 / 文字对话框 / 两栏日志 | — |

## 关键复刻点 (易错)

1. **签名是 HMAC-MD5** (不是 SHA256); 五键**小写排序**拼 `k=v&k=v`。
2. **getToken 用四键** (无 botId), **WSS 鉴权用五键** (带 botId) —— 同一个 `joyinside_sign` 函数, `bot_id` 参数控制。
3. **deviceId** = `"<sn>#<md5(sn)>"` (`#` 分隔)。
4. **getToken 返回 `code:0`**, register 返回 `state:"SUCCESS"` —— 两个接口返回格式不同。
5. **mid** = 16 随机字节 hex (32 字符), 每个会话生成一次。
6. **websocket-client** 要求 `ping_interval > ping_timeout` (固件 ESP-IDF 的 websocket client 语义不同, 移植时注意)。

## 已验证 (2026-08-11)

- ✅ getToken → register → 拿到 botId
- ✅ WSS 建连, 收到服务端首包 `CFG_BOT_EVENT`
- ✅ `CLIENT_VOICE_CHAT_UPDATE` → `SERVER_VOICE_CHAT_UPDATED`
- ✅ 文字对话: `CLIENT_INPUT_TEXT_TO_SPEECH` "你好" → AGENT 文本 + TTS mp3 + `TTS_COMPLETE` + `COMPLETE`
- ✅ 有声书: 云端下发 `AUDIO_BOOK_PLAY` 事件自动解析回填 bookId/chapterId/audioURL
- ✅ botId 获取后自动回填凭据框并保存 credentials.json
