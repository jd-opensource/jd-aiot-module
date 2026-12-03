# core/protocol 模块说明

协议层纯计算模块：只做 AT 帧、CIAS 帧的组帧/切帧/校验与回包解读。不碰串口、不碰界面、不读文件、不打日志，
上层（`core/transport`）负责往里喂字节、往外取结构体。

## 一、文件与职责

| 文件 | 职责 | 对应 Python |
|---|---|---|
| `crc16.h/.cpp` | CRC16-XMODEM 一次算完与分段累加 | `serial_page.py:4737-4745`、查表 `serial_page.py:277-285` |
| `at.h/.cpp` | AT 帧组帧、找帧、拆帧、文本行切分、等级解析、请求命令字解析 | `_at_frame` `serial_page.py:770`、`_find_at_frame` `serial_page.py:2714`、`_flush_text_lines` `serial_page.py:2738`、`parse_level` `serial_page.py:316`、`_req_aid_of` `serial_page.py:332` |
| `fmt.h/.cpp` | 回包负载按 `str/u8/u16/u32/status/audio_test/raw` 转文本 | `fmt_at_payload` `serial_page.py:345` |
| `cias.h/.cpp` | CIAS 帧组帧、按 magic 抽帧、负载校验和 | `_cias_frame` `serial_page.py:3576`、`_pt_feed_cias` `serial_page.py:3582` |
| `resp_spec.h/.cpp` | 命令表 → 回包命令字到「名称 + 解码类型」的对照表 | `_build_rsp_spec` `serial_page.py:3210` |

## 二、框架卡（数据怎么走）

```
文本方向
字节流 ──► append ──► advanceDemux ──[无可信帧头]──► takeTextLines ──► AtEvent{TextLine}
                              │                                  └─ 残行留 m_buffer
AT 方向
字节流 ──► append ──► advanceDemux ──► findAtFrame ──[完整]──► parseAtFrame ──► AtEvent{Frame}
                                              └─[不足 8 字节]──► 返回 -1，字节留 m_buffer
                                              └─[帧头可信但没凑满]──► 留 m_buffer 等下一段
CIAS 方向
字节流 ──► append ──► advanceSplit ──► indexOf(magic) ──[命中]──► 长度校验 ──[够长]──► CiasFrame
                                          └─[没命中]──► 只留末尾 3 字节
```

出口就三个结构体：`AtEvent`（文本行或 AT 帧）、`CiasFrame`、`QString`（解读后的文本）。

## 三、公开接口

### crc16

| 签名 | 说明 |
|---|---|
| `quint16 crc16Xmodem(const QByteArray &data)` | 一次算完整段 |
| `void Crc16Xmodem::reset()` | 回到初值 0 |
| `void Crc16Xmodem::update(const QByteArray &data)` | 追加一段字节接着算 |
| `quint16 Crc16Xmodem::value() const` | 取当前累加值 |

### at

| 签名 | 说明 |
|---|---|
| `AtFrameSearch findAtFrame(const QByteArray &buffer)` | 找第一个可信帧：帧头 `41 54 00 01` + 负载长度 ≤512 + 校验和三个条件全过 |
| `QByteArray buildAtFrame(quint16 commandId, const QByteArray &payload = {})` | 组帧，校验和 = 全帧字节和低 8 位 |
| `AtFrame parseAtFrame(const QByteArray &frame)` | 拆出命令字/负载/原始字节 |
| `std::optional<quint16> requestAidOf(const QString &data, bool isHex)` | 从命令表 `data` 取请求命令字 |
| `QString parseLevel(const QString &line)` | 行首等级字母，认不出返回 `"RAW"` |
| `void AtStreamSplitter::append(const QByteArray &bytes)` | 喂新到的字节 |
| `QVector<AtEvent> AtStreamSplitter::takeEvents()` | 取走已切出的事件 |
| `int AtStreamSplitter::pendingByteCount() const` | 还有多少字节没凑成整行/整帧 |
| `void AtStreamSplitter::clear()` | 丢残留 |

### fmt

| 签名 | 说明 |
|---|---|
| `FmtKind fmtKindFromName(const QString &name)` | 命令表 `fmt` 文本 → 枚举，认不出归 `Auto` |
| `QString formatPayload(const QByteArray &payload, FmtKind kind)` | 负载 → 可读文本，长度不够该类型时退回自动规则 |

### cias

| 签名 | 说明 |
|---|---|
| `QByteArray buildCiasFrame(quint16 commandId, const QByteArray &payload = {})` | 组帧，帧头 16 字节小端 |
| `quint16 ciasChecksumOf(const QByteArray &payload)` | 负载字节和取低 16 位 |
| `bool hasValidCiasChecksum(const CiasFrame &frame)` | 帧头带来的校验和与负载重算值是否一致 |
| `void CiasStreamSplitter::append(const QByteArray &bytes)` | 喂新到的字节 |
| `QVector<CiasFrame> CiasStreamSplitter::takeFrames()` | 取走已抽出的帧 |
| `int CiasStreamSplitter::pendingByteCount() const` | 还有多少字节没凑成整帧 |
| `void CiasStreamSplitter::clear()` | 丢残留 |

### resp_spec

| 签名 | 说明 |
|---|---|
| `QHash<quint16, RespSpecEntry> buildResponseSpec(const QVector<RespSpecSource> &sources)` | 建对照表，键是回包命令字 |

## 四、线程与状态

- 所有自由函数是纯计算，无全局可变状态，任意线程可同时调用。
- `AtStreamSplitter`、`CiasStreamSplitter`、`Crc16Xmodem` 各持有自己的缓冲/累加值，不线程安全：
  谁往同一个实例里 `append`，就只许谁调动它。串口读取线程独占一个实例即可。
- 模块不引用 QtWidgets，不依赖 `core/model`、`core/transport`；`resp_spec` 只依赖同目录的 `at.h`、`fmt.h`。

## 五、按源码保留的行为（容易误改）

1. `findAtFrame` 在候选帧头后面不足 8 字节时直接判定「没有可信帧」，连 `index` 都返回 -1
   （`serial_page.py:2725` 的 `i + 8 <= n` 条件）。解复用会把这段字节当残行留在缓冲里，
   所以整条链路上不丢字节，但直接调用 `findAtFrame` 的上层别指望它告诉你「半帧在哪」。
2. 粘包/断包时帧前残行与帧后文本拼回同一行（`serial_page.py:2703-2711`），
   `AtStreamSplitter` 照此实现：帧前没换行的残行会被保留到下一轮，与帧后文本接成一行。
3. 文本行里的连续换行会产生空行事件，与 `_flush_text_lines` 的 `split(b"\n")` 行为一致，
   空行要不要显示由上层日志视图决定。
4. CIAS 找帧只做 magic + 长度上限（2048）判定，**不校验负载校验和**——`_pt_feed_cias`
   (`serial_page.py:3582-3608`) 本来就不校验。需要严格校验的调用方自己调 `hasValidCiasChecksum`。
5. CIAS 抽帧不按命令字过滤。`_pt_feed_cias` 只把六类 OTA 响应帧投给升级流程
   （`serial_page.py:3606-3608`），这属于升级业务策略，由 `core/transport` 按命令字筛，
   协议层不做。

## 六、未做与风险

- **不做**：串口收发、XMODE 块帧（SOH/STX/ACK/NACK/EOT）与块序号校验、日志落盘、界面显示、
  命令表 JSON 读写。XMODE 那部分用 `findAtFrame` + CRC 就够，但块帧状态机不属于协议层。
- **风险**：XMODE 握手阶段 Python 在找不到帧时把缓冲裁到末尾 4 字节（`serial_page.py:4552-4553`）。
  照搬会在「帧头到了 5~7 字节」时把开头那个 `0x41` 裁掉、整帧永远拼不回（`_find_at_frame` 在
  不足 8 字节时返回 -1）。本模块只提供 `findAtFrame`，裁剪策略留给调用方；transport 若要照搬，
  建议保留末尾 7 字节而不是 4 字节，这条差异已报给主会话定夺，本模块不擅自改。
