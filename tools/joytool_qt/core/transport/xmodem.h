#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QtGlobal>

#include <functional>

// XMODEM-CRC 接收状态机：按 Python 接收线程复刻「AT 握手 → 收数据帧 → EOT 收尾」，
// 发字节、取回包、取当前时间都从外面注入，单测就能喂 ACK/NAK/超时/坏 CRC 而不接串口。
// 线程约束：只允许在调 poll 的那个线程里用；不开线程、不碰界面、不写文件，
// 收到的数据用 packetStored 交出去（已按固件大小截断），落盘由调用方负责。
//
// poll ──► 定时动作(C/0x0802/PID/CAN) ──► 取回包 ──► 握手解帧 / XMODEM 解帧 ──► 信号

namespace transport
{
// 日志级别，对应界面 ok/warn/err/mon 四种颜色。
enum class XmodemLogLevel
{
    Ok,
    Warn,
    Err,
    Monitor
};

// 六类接收故障注入开关，由界面按钮置位、状态机在对应环节读取 (serial_page.py:560-566)。
struct XmodemFaults
{
    bool canAbort = false;      // 发双 CAN 并退出
    bool dropAck = false;       // 持续丢弃数据 ACK
    bool pidReboot = false;     // 模拟 MCU 重启并发送 PID 干扰帧
    bool eotNackOnce = false;   // 下一个 EOT 回 NACK
    bool eotNoAck = false;      // 持续丢弃 EOT ACK
    bool nackNext = false;      // 下一包回 NACK
};

// 接收计数，界面进度与结束语按它显示。
struct XmodemStats
{
    int packets = 0;        // 已收下的包数
    qint64 bytes = 0;       // 已写出的字节数（按固件实际大小截断后）
    int badPackets = 0;     // 坏包数（id 互补错、CRC 错、序号跳变）
    int blockSize = 0;      // 当前块大小，0 表示还没定
};

class XmodemReceiver : public QObject
{
    Q_OBJECT

public:
    // 发字节回调：把一段字节写到对端。
    using SendBytes = std::function<void(const QByteArray &bytes)>;
    // 取回包回调：返回当前已到的字节，没有就返回空。
    using TakeBytes = std::function<QByteArray()>;
    // 取当前时间回调：毫秒，单测用假时钟。
    using NowMs = std::function<qint64()>;

    XmodemReceiver(SendBytes sendBytes, TakeBytes takeBytes, NowMs nowMs,
                   QObject *parent = nullptr);

    // 开新一轮接收：清计数、回到握手阶段。
    void start();
    // 推进一轮：定时动作、取字节、解帧；调用方按读超时周期调。
    void poll();
    // 用户取消：立刻按失败收尾。
    void cancel();
    // 换一套故障开关。参数说明：faults 是六个开关的当前值。
    void setFaults(const XmodemFaults &faults);
    XmodemFaults faults() const;
    XmodemStats stats() const;
    // 固件字节数，握手时从 0x0801 负载前 4 字节解出；未知为 0。
    qint64 firmwareSize() const;
    // 估算的总包数，首包确定块大小后会重算。
    int totalPackets() const;
    bool isRunning() const;

signals:
    // 里程碑文本（Python 里带 STAT: 前缀的那些），界面按 ok 色写日志。
    void milestone(const QString &text);
    // 普通日志。参数说明：level 是颜色等级，text 是给日志框的原文。
    void logLine(transport::XmodemLogLevel level, const QString &text);
    // 允许点亮六个故障按钮（Python 的 FAULT:on）。
    void faultButtonsEnabled();
    // 收下一包数据。参数说明：packetId 是包序号，chunk 是按固件大小截断后的数据。
    void packetStored(quint8 packetId, const QByteArray &chunk);
    // 本轮结束。参数说明：ok 为 true 表示正常收完。
    void finished(bool ok);

private:
    // 一轮里的定时动作；返回 false 表示本轮已经收尾。
    bool runTimers(qint64 nowMs);
    // 双 CAN 故障：发两个 0x18 并按失败收尾。
    bool applyCanAbort();
    // PID 干扰故障：置干扰模式，并按 0.5 秒发 READ_PID 帧。
    void applyPidInterference(qint64 nowMs);
    // 等首包时的保活：每 1.0 秒发 C，超时按失败收尾。
    bool keepAliveForFirstPacket(qint64 nowMs);
    // 已回 0x8801 后每 0.5 秒发 READ_OTA_START(0x0802)。
    void keepAliveForOtaRequest(qint64 nowMs);
    // 从注入回包回调取字节，做原始字节预览，再交给解帧。
    void drainReplies();
    // 没有新字节时判定传输是否已经中断。
    void handleEmptyReply();
    // 打一行 RX 原始字节预览，传输开始后每 1.0 秒最多一条。
    void reportRawPreview(const QByteArray &data);
    // 握手阶段的解帧循环。
    void consumeAtHandshake();
    // 找不到可信帧头时的处理：可能切 XMODEM，或按源码只留末尾 4 字节。
    void handleUntrustedTail();
    // 握手阶段收到一整帧的处理。
    void consumeHandshakeFrame(quint16 aid, const QByteArray &payload);
    // 收到 WRITE_OTA_START：解固件大小、回接受、进入等 0x8802。
    void handleWriteOtaStart(const QByteArray &payload);
    // 切到 XMODEM 阶段：重置等待计时并点亮故障按钮。
    void enterXmodemPhase();
    // XMODEM 阶段的解帧循环。
    void consumeXmodemFrames();
    // 看缓冲区头字节：控制字节就地处理并返回 true，数据帧头返回 false。
    bool consumeHeadByte();
    // 处理 EOT：按故障开关回 NACK 或丢 ACK，正常则回 ACK 并按成功收尾。
    void handleEot();
    // 收满一帧就取走并校验；帧还不够长返回 false。
    bool tryConsumeDataFrame();
    // 首包确定块大小后按实际块重算总包数，并在块大小变化时打一条模式日志。
    void applyBlockSize(int payloadBytes);
    // 校验 id 互补、CRC16 与一次性 NACK 故障。
    void consumeDataFrame(const QByteArray &frame, int payloadBytes);
    // 序号判断：重复包只回 ACK，跳号包回 NACK。
    void acceptPacket(quint8 packetId, const QByteArray &payload);
    // 写盘前的截断与计数；剩余字节为 0 时不产出数据。
    void storeChunk(quint8 packetId, const QByteArray &payload);
    // 进度里程碑：只在百分比变化时发一条。
    void reportProgress();
    // 发一个字节的 ACK，按丢 ACK 故障决定是否真的发。
    void sendDataAck();
    // 发一个控制字符。
    void sendByte(char value);
    // 收尾：只结束一次，避免重复发 finished。
    void finishRound(bool ok);
    // 按 128 字节估算总包数，固件大小未知时记 0。
    void recomputeEstimatedPackets();
    // 下一个期望的包序号，0xFF 之后回到 0x01（不经过 0x00）。
    quint8 expectedNextId() const;
    // 复位一轮的状态与时间戳。
    void resetRoundState();

    SendBytes m_sendBytes;          // 发字节回调
    TakeBytes m_takeBytes;          // 取回包回调
    NowMs m_nowMs;                  // 取当前时间回调
    QByteArray m_buffer;            // 还没解完的字节
    XmodemFaults m_faults;          // 六个故障开关
    XmodemStats m_stats;            // 接收计数
    qint64 m_firmwareSize = 0;      // 固件字节数，0 表示未知
    int m_totalPackets = 0;         // 估算或重算后的总包数
    quint8 m_lastPacketId = 0;      // 上一个收下的包序号
    int m_handshakeStage = 0;       // 0=等 0x0801，1=已回 0x8801，3=握手完成
    bool m_inXmodem = false;        // 是否已进入 XMODEM 阶段
    bool m_started = false;         // 是否收到过首包
    bool m_running = false;         // 本轮是否还在跑
    bool m_rebootMode = false;      // 是否处于 PID 干扰模式
    int m_lastPercent = -1;         // 上次进度百分比，-1 表示还没发过
    qint64 m_cTimer = 0;            // 上次发 C 或 0x0802 的时刻
    qint64 m_idleDeadline = 0;      // 握手或首包的总等待截止时刻
    qint64 m_lastRxMs = 0;          // 上次收到字节的时刻
    qint64 m_lastPreviewMs = 0;     // 上次打 RX 预览的时刻
    qint64 m_lastDropAckMs = 0;     // 上次打「已丢弃数据 ACK」的时刻
    qint64 m_pidTimerMs = 0;        // 上次发 PID 干扰帧的时刻
};
}

Q_DECLARE_METATYPE(transport::XmodemLogLevel)
