# core/transport 模块说明

传输层：串口会话、XMODE 固件接收状态机、云端 JOYINSIDE 客户端。只依赖 QtCore/QtNetwork/QtSerialPort，
不碰界面、不读配置文件、不写日志文件；外部世界（串口设备、HTTP、WebSocket）全部走可替换的接口，
单测用假实现驱动真实状态机，不起真实网络。

## 一、文件与职责

| 文件 | 职责 | 对应 Python |
|---|---|---|
| `byte_port.h/.cpp` | 串口设备的窄接口（打开、读写、DTR/RTS、VID、读超时） | `_open_serial` `serial_page.py:2596-2610` |
| `qserial_port_port.h/.cpp` | 上面接口的真实实现，全仓唯一 include `QSerialPort` 的地方 | 同上 |
| `serial_session.h/.cpp` | 串口会话：打开参数、复位时序、掉线 1.0 秒重连、有界读取与切帧 | `_start` `serial_page.py:2520-2537`、`_stop` `2539-2557`、`_reset_chip` `2613-2641`、`_reader` `2652-2711`、`_on_event` `2892-2905` |
| `xmodem.h/.cpp` | XMODEM-CRC 接收：AT 握手、数据帧校验、EOT 收尾、六类故障注入 | `_xmodem_worker` `serial_page.py:4371-4735`、六个故障按钮 `4102-4211` |
| `joy_crypto.h/.cpp` | HMAC-MD5 四键/五键签名、MD5 hex、HS256 JWT | `joyinside/crypto.py` 全文 |
| `joy_json.h/.cpp` | 云端帧的紧凑/缩进 JSON、标量转文本、下行帧摘要 | `joyinside_client.py:426-447` |
| `http_transport.h/.cpp` | HTTP POST 的窄接口（请求/响应结构体 + 两个信号） | `requests.post` `joyinside_client.py:111`、`142` |
| `qnetwork_http_transport.h/.cpp` | 上面接口的真实实现（QNetworkAccessManager） | 同上 |
| `ws_transport.h/.cpp` | WebSocket 的窄接口（建链、发文本、ping、四类事件） | `websocket.WebSocketApp` `joyinside_client.py:216-232` |
| `qwebsocket_transport.h/.cpp` | 上面接口的真实实现：Qt 官方 QWebSocket 的适配器，只做事件改名 | 同上 |
| `ws_client.h/.cpp` | 云端客户端：getToken → register → 建 WSS、心跳 15/10、命令回包等待 | `joyinside_client.py:87-232`、基线 FB-391～FB-403 |

## 二、框架卡（数据怎么走）

```
串口方向
start ──► tryOpenPort ──[失败]──► enterWaitingState ──► m_retryTimer 1.0 秒循环重试
              └─[成功]──► 置低 DTR/RTS ──[勾复位]──► 按 VID 走复位时序(0.1/0.1 s 或 0.1/0.05 s)
                                                   └─► enterOpenState ──► connected 信号
已打开 ──► readyRead / 0.2 秒轮询 ──► drainPort(≤4096 字节) ──► AtStreamSplitter / CiasStreamSplitter
                                                                 └─► textLine / atFrame / ciasFrame
读失败 ──► onReadFailed ──► disconnected ──► 立刻再试一次 ──[失败]──► 等待提示只发一次

XMODE 方向
poll ──► runTimers(C/0x0802/PID/CAN/超时) ──► takeBytes ──► 握手解帧 / XMODEM 解帧
                                                              └─► milestone / logLine / packetStored / finished

云端方向
fetchToken ──► HttpTransport::post(getToken) ──► responded ──► post(register) ──► tokenReady
connectWss ──► buildSignedUrl ──► WsTransport::openUrl ──► opened ──► sessionBegin ──► 心跳 15/10
                                                          └─► closed/error ──► commandFinished(失败)
```

## 三、公开接口

### BytePort（端口接口，`byte_port.h`）

| 签名 | 说明 |
|---|---|
| `virtual bool openPort(const QString &portName, int baudRate)` | 打开端口，成功 true |
| `virtual void closePort()` / `bool isOpen() const` | 关闭 / 查询 |
| `virtual qint64 writeBytes(const QByteArray &bytes)` | 写字节，失败 -1 |
| `virtual void setDtr(bool high)` / `setRts(bool high)` | 拉控制线 |
| `virtual int bytesAvailable() const` / `QByteArray readBytes(int maxBytes)` | 有界读取 |
| `virtual quint16 vendorId() const` | 端口 VID，复位时序按它分支 |
| `virtual int readTimeoutMs() const` | 读超时毫秒，会话拿它当无数据轮询间隔 |
| 信号 `readyRead()` / `readFailed(QString)` | 有字节 / 读失败或掉线 |

### SerialSession（串口会话）

| 签名 | 说明 |
|---|---|
| `void setPort(BytePort *port)` | 注入端口，不接管所有权 |
| `void setResetOnConnect(bool)` / `bool resetOnConnect() const` | 「连接时复位」开关 |
| `void setFrameMode(SerialFrameMode)` | `AtAndText`（文本行 + AT 帧）或 `CiasPassthrough`（CIAS 帧） |
| `bool start(const QString &portName, const QString &baudText)` | 端口为空返回 false；波特率非整数按 115200 |
| `void stop()` | 停监视、关端口 |
| `SerialState state() const` | `Closed` / `WaitingPort` / `Open` |
| 信号 `connected` / `disconnected` / `waitingForPort` / `textLine` / `atFrame` / `ciasFrame` / `message` / `stateChanged` | 语义事件与提示文案 |

### XmodemReceiver（接收状态机）

| 签名 | 说明 |
|---|---|
| 构造 `XmodemReceiver(SendBytes, TakeBytes, NowMs)` | 注入发字节、取回包、取当前时间 |
| `void start()` / `void poll()` / `void cancel()` | 开一轮 / 推一轮 / 取消 |
| `void setFaults(const XmodemFaults &)` | 六类故障开关 |
| `XmodemStats stats() const` / `qint64 firmwareSize() const` / `int totalPackets() const` | 计数与固件大小 |
| 信号 `milestone` / `logLine` / `faultButtonsEnabled` / `packetStored` / `finished` | 里程碑、日志、点亮故障按钮、收下的包、收尾 |

`packetStored` 交出的数据已按固件实际大小截断，写盘由调用方负责。

### JoyCloudClient（云端客户端）

| 签名 | 说明 |
|---|---|
| `void setHttpTransport(HttpTransport *)` / `setWsTransport(WsTransport *)` | 注入两种通道 |
| `void setCredentials(const JoyCredentials &)` / `JoyCredentials credentials() const` | 凭据读写 |
| `void fetchToken()` | getToken → register，结果走 `tokenReady` / `tokenFailed` |
| `void connectWss()` / `void disconnectWss()` / `bool isConnected() const` | 建链 / 断开 / 状态 |
| `bool sessionBegin()` | 发会话开始帧（EVENT/CLIENT_VOICE_CHAT_UPDATE） |
| `quint64 sendCommand(const QString &name, const QJsonObject &params = {})` | 发要等回包的命令，返回请求号，0 表示没发出去 |
| `int pingIntervalMs() const` / `int pingTimeoutMs() const` | 15000 / 10000 |
| `void setHeartbeatTiming(int, int)` | 仅供单测缩短等待，默认值即源码常量 |
| 信号 `logLine` / `connectionChanged` / `tokenReady` / `tokenFailed` / `txFrame` / `rxFrame` / `commandFinished` | 日志、状态、结果与上下行帧 |

### 纯函数

| 签名 | 说明 |
|---|---|
| `QString joyinsideSign(akId, akSecret, timestampMs, nonce, botId)` | botId 非空签五键，否则四键；返回 32 位小写 hex |
| `QString md5Hex(const QByteArray &)` | 32 位小写 MD5 |
| `QString jwtHs256(did, deviceToken, timestampSec)` | 三段 base64url，无 `=` 填充 |
| `QString jsonCompactText(const QJsonObject &)` / `jsonIndentedText` / `jsonScalarText` / `bool isZeroCode` / `QString summarizeRx` | 云端 JSON 文本与摘要 |

## 四、线程与注入

- 三个 QObject（会话、接收状态机、云端客户端）都能被 `moveToThread`；内部只有 QTimer，不自建线程，
  所有对外结果都是信号。
- `SerialSession` 的读回调只做「取可读字节数 → 最多 4096 字节 → 喂切帧器」，不做界面、不做重计算。
- HTTP 与 WS 都通过 `HttpTransport` / `WsTransport` 注入：真实实现是 `QNetworkHttpTransport` 与
  `QWebSocketTransport`，单测用假实现，全程不起网络。
- **WS 用 Qt 官方模块**：MSYS2 ucrt64 已装 Qt 6.12.1 的 WebSockets（`Qt6WebSockets.dll`），
  顶层 CMakeLists 已 `find_package(... WebSockets)` 并给 `joytool_core` 链了 `Qt6::WebSockets`。
  `QWebSocketTransport` 只做事件改名：`connected`→`opened`、`textMessageReceived`→`textReceived`、
  `binaryMessageReceived`→`binaryReceived`、`errorOccurred`→`errorOccurred(errorString())`、
  `disconnected`→`closed(closeCode(), closeReason())`、`pong`→`pongReceived`。握手、TLS、掩码、
  分片、关闭握手都交给 Qt，`core/` 里只有这一个文件 include `<QWebSocket>`。
- **关闭码语义与旧实现不同**：Qt 的 `closeCode()` 默认就是 1000，只有收到对端关闭帧或本地
  `close()` 时才改写；没收到关闭帧就被断 TCP 时，适配器上报 1000、reason 为空，旧实现上报 1006。
  `closeSocket()` 也不再同步发 `closed`，要等 `disconnected`（对端回关闭帧，或 Qt 3 秒兜底超时）。

## 五、按源码保留的行为与常量

| 行为 | 常量（出处） |
|---|---|
| 默认波特率 | `kDefaultBaud = 115200`（`serial_page.py:46`） |
| 掉线重连间隔 | `kReconnectDelayMs = 1000`（`serial_page.py:61`） |
| 原生口 VID | `kEsp32VendorId = 0x303A`（`serial_page.py:45`） |
| 复位每段时长 | `kResetSegmentMs = 100`、`kResetReleaseWaitMs = 50`（`serial_page.py:2627/2631/2638/2641`） |
| 串口读超时 | `kSerialReadTimeoutMs = 200`（`serial_page.py:2605`）；Qt 无阻塞读，改为 0.2 秒轮询间隔 |
| 单次读取上限 | `kSerialMaxReadBytes = 4096`（防大流量拖住界面线程，源码用 `in_waiting` 取当前可用字节） |
| 握手/首包等待 | `kHandshakeTimeoutMs = 60000`（`serial_page.py:4421`） |
| 传输中断 | `kIdleTimeoutMs = 120000`（`serial_page.py:53`） |
| 发 C 与补发 0x0802 | `kCRepeatMs = 1000`、`kRequestStartRepeatMs = 500`（`serial_page.py:4478/4486`） |
| PID 干扰帧间隔 | `kPidRepeatMs = 500`（`serial_page.py:4472`） |
| 块长度 | 133 / 1029，负载 128 / 1024（`serial_page.py:4392`） |
| 序号回绕 | `0xFF` → `0x01`（`serial_page.py:4684`） |
| HTTP 超时 | `kHttpTimeoutMs = 10000`（`joyinside_client.py:113`） |
| 心跳 | `kPingIntervalMs = 15000`、`kPingTimeoutMs = 10000`（`joyinside_client.py:31-32`）；上一条 pong 没回来时不再发下一条 ping |
| 命令回包超时 | `kCommandTimeoutMs = 5000`（基线 FB-033，`audio_record_controller.py:855-904`） |

复位时序两条分支：

- 原生口（VID 0x303A）：DTR 全程为低（IO0 高，正常启动），RTS 置高两次后 0.1 秒释放
  （`serial_page.py:2622-2633`）。
- 普通桥：DTR 保持低，RTS 先置高 0.1 秒再释放，再等 0.05 秒（`serial_page.py:2634-2641`）。

## 六、疑似缺陷（按源码复刻，未修）

1. **握手阶段裁剪缓冲只留末尾 4 字节**（`serial_page.py:4552-4553`）。AT 帧头正好 4 字节，
   当某一轮只到达 5～7 字节时（`41 54 00 01` 加 1～3 字节），裁剪会把开头的 `0x41` 丢掉，
   之后补齐也拼不回整帧，表现为「收到数据但握手超时」。`XmodemReceiver::handleUntrustedTail`
   按源码保留末尾 4 字节，单测 `losesFrameWhenHeaderArrivesInSixBytes` 锁定该行为。
   `docs/core/protocol.md` 第六节建议改成保留 7 字节，但本任务要求原样复刻，故不采纳。
2. **握手阶段 SOH/STX 切换分支是死代码**（`serial_page.py:4532`）：判据 `hs >= 2` 要求 `hs` 为 2，
   而 `hs` 只会被赋成 0/1/3（`4562-4584`），该分支永不进入。`handleUntrustedTail` 照抄判据，
   注释写明是死代码。
3. **PID 干扰模式在本轮内无法恢复**（`serial_page.py:4180-4182`、`4466-4475`）：置位后 `reboot_mode`
   在本轮接收里不会被清掉，只能关闭再打开串口；`applyPidInterference` 同样只置不清。

## 七、未确认项

- 心跳超时日志 `"WebSocket error: ping timeout"` 中的 `ping timeout` 由 websocket-client 内部抛出，
  Python 源码里没有这串字面量，**文案未确认**。
- `getToken` / `register` 网络异常时的文案：Python 直接把 `requests` 抛出的异常字符串透传，
  本实现的 `"getToken 请求失败: <error>"` 是自拟前缀，**未确认**。
- 下行 JSON 解析失败时 Python 打的是 `json.JSONDecodeError` 的英文消息，本实现用
  `QJsonParseError::errorString()`，两者文本不同，**只保证 `JSON 解析失败:` 前缀一致**。
- 上行帧的键顺序：Python `json.dumps` 保留插入顺序，Qt 的 `QJsonObject` 按键名排序；
  字段名与取值一致，键序不同（服务端按 JSON 解析，不影响语义）。
- `joyinsideSign` 以「botId 为空 = 四键」区分两种签名：Python 用 `bot_id is None` 判断，
  空字符串在 Python 里也是五键。两个真实调用点（getToken 不传 botId、WSS 传非空 botId）行为一致，
  空字符串这种边界**未确认**。

## 八、未做项

- 不做日志文件落盘、不做界面提示去重、不做 `logs/` 目录与文件名生成（属于界面/文件 owner）。
- 不做 XMODE 的输出文件创建与关闭，也不做「创建文件失败 / 串口读失败」这两条 UI 文案：
  接收状态机只收包并交给调用方写盘。
- 不做录音设备 WS（`audio_record_controller`）那一套 `ws://<设备IP>:<端口>/ws` 通道；
  本模块的 WS 只服务云端 JOYINSIDE。命令回包等待（`sendCommand`）按 FB-033 的语义实现，
  供上层复刻设备命令通道时复用。
- 不做产测页、CIAS 透传升级流程的编排（`_lota_*`）；`SerialSession::CiasPassthrough` 只负责切帧。
- 不做真实网络与真实串口的联调验证（没有设备、没有外网）；`QWebSocketTransport`、`QNetworkHttpTransport`
  只有编译验证与离线单测，**未实测**。

## 九、单测

| 文件 | 用例数 | 覆盖 |
|---|---|---|
| `tests/test_serial_session.cpp` | 12 | 未选端口、非法波特率、自定义波特率、DTR/RTS 默认低、粘包切帧、CIAS 透传切帧、停止、原生口复位时序、普通桥复位时序、1.0 秒重连且事件只发一次、等待提示只一次、停止取消重连 |
| `tests/test_xmodem_engine.cpp` | 18 | 0x0801 握手、未预期 aid、正常传输 + EOT、重复包只 ACK、连续坏 CRC + CAN、首包超时、120 秒中断、取消、六类故障注入、1K 块、序号回绕、按固件大小截断、末尾 4 字节裁剪缺陷复刻 |
| `tests/test_joy_crypto.cpp` | 6 | 四键签名、五键签名、缺凭据、MD5、JWT 已知向量、无 deviceToken |
| `tests/test_ws_client.cpp` | 21 | getToken 请求字段、凭据缺失、code 非 0、缺 accessToken、register 请求字段、state 非 SUCCESS、缺 botId、WSS 十个参数与可复算签名、缺 botId 拒绝建链、open 日志 + 会话帧、MCP features、心跳参数、pong 超时断链、断线唤醒命令、命令回包成功、未连接发命令、断线后丢弃上行、二进制帧摘要、JSON 解析失败、EVENT 摘要、建链阶段异常文案 |
| `tests/test_ws_transport_adapter.cpp` | 6 | 带父对象构造/析构、未连接 `isSocketOpen` 为 false、未连接 `sendText` 返回 false（含空文本）、连续 `closeSocket` 不崩且不发 `closed`、未连接 `sendPing` 不崩、非 ws/wss 地址当场报 `errorOccurred` |

共 63 个测试函数（另各 1 个 `initTestCase`/`cleanupTestCase`，QtTest 记 73 项）。构建与验证：

```powershell
$env:PATH="C:\msys64\ucrt64\bin;$env:PATH"
$src="D:\Work\joyinside-esp32s3-tk\tools\joytool_qt"
$b="$src\build\core-transport"
cmake -S $src -B $b -G Ninja -DCMAKE_BUILD_TYPE=Release `
  -DCMAKE_MAKE_PROGRAM=C:\msys64\ucrt64\bin\ninja.exe `
  -DCMAKE_CXX_COMPILER_LAUNCHER=C:\msys64\ucrt64\bin\ccache.exe
cmake --build $b
ctest --test-dir $b --output-on-failure
```
