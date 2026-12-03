#include "transport/xmodem.h"

#include <QVector>
#include <QtEndian>

#include "protocol/at.h"
#include "protocol/crc16.h"

namespace transport
{
namespace
{
// XMODEM 控制字符 (serial_page.py:4389)。
constexpr char kSoh = 0x01;   // 128 字节块帧头
constexpr char kStx = 0x02;   // 1024 字节块帧头
constexpr char kEot = 0x04;   // 传输结束
constexpr char kAck = 0x06;   // 确认
constexpr char kNack = 0x15;  // 否定确认
constexpr char kCan = 0x18;   // 中止
constexpr char kC = 0x43;     // 启动字符，接收方发
// 帧长：SOH+id+~id+128+CRC=133，STX+id+~id+1024+CRC=1029 (serial_page.py:4392)。
constexpr int kFrameSohLength = 133;
constexpr int kFrameStxLength = 1029;
constexpr int kPayloadSoh = 128;
constexpr int kPayloadStx = 1024;
// 握手阶段先按 128 字节估算总包数，首包到达后按实际块大小修正 (serial_page.py:4390)。
constexpr int kEstimatedPacketBytes = 128;
// 握手与首包等待上限 60 秒 (serial_page.py:4421)。
constexpr int kHandshakeTimeoutMs = 60 * 1000;
// 传输中 120 秒无数据判中断 (serial_page.py:53 XMODEM_IDLE_TIMEOUT_S)。
constexpr int kIdleTimeoutMs = 120 * 1000;
// 等首包时每 1.0 秒发一次 C (serial_page.py:4478)。
constexpr int kCRepeatMs = 1000;
// 已回 0x8801 后每 0.5 秒补发 0x0802 (serial_page.py:4486)。
constexpr int kRequestStartRepeatMs = 500;
// PID 干扰帧每 0.5 秒一帧 (serial_page.py:4472)。
constexpr int kPidRepeatMs = 500;
// 「已丢弃数据 ACK」1 秒最多记一条 (serial_page.py:4448)。
constexpr int kDropAckLogMs = 1000;
// RX 预览节流：传输开始后 1 秒最多一条 (serial_page.py:4514)。
constexpr int kPreviewThrottleMs = 1000;
// RX 预览只看前 16 字节 (serial_page.py:4511)。
constexpr int kPreviewBytes = 16;
// 找不到可信帧头时源码只保留末尾 4 字节 (serial_page.py:4552-4553)。
constexpr int kHandshakeTailKeep = 4;
// 源码判定「已发过 0x0802」用的门槛；hs 实际只取 0/1/3，这个分支永远进不去。
constexpr int kHandshakeStageRequested = 2;
// 序号回绕基准：0xFF 的下一个是 0x01 (serial_page.py:4684)。
constexpr quint8 kIdWrapBase = 0xFF;
// 握手与数据阶段用到的命令字 (serial_page.py:4376-4380、4474)。
constexpr quint16 kAidWriteOtaStart = 0x0801;
constexpr quint16 kAidWriteOtaStartRsp = 0x8801;
constexpr quint16 kAidReadOtaStart = 0x0802;
constexpr quint16 kAidReadOtaStartRsp = 0x8802;
constexpr quint16 kAidReadPid = 0x0105;
constexpr char kPidPayload = 0x06;
// 4 字节大端固件长度占的字节数。
constexpr int kFirmwareSizeBytes = 4;
// AT 帧头 41 54，用来判 SOH/STX 是不是握手帧负载里的字节。
const QByteArray &atHeaderHint()
{
    static const QByteArray hint = QByteArray::fromHex("4154");
    return hint;
}

// 拼一段大写十六进制文本，宽度 width 不足补 0，用于 aid 和 CRC 的日志。
QString hexText(quint32 value, int width)
{
    return QStringLiteral("%1").arg(value, width, 16, QLatin1Char('0')).toUpper();
}

// 从 data 的 offset 处按大端读 2 字节，帧尾 CRC 就是这样存的。
quint16 readBigEndian16(const QByteArray &data, int offset)
{
    return static_cast<quint16>((static_cast<quint8>(data.at(offset)) << 8)
                                | static_cast<quint8>(data.at(offset + 1)));
}

// 在缓冲区里找第一个能当 XMODEM 数据帧头的 SOH/STX；它前面有 AT 帧头就说明是帧内容。
int xmodemStartIndex(const QByteArray &buffer)
{
    const int sohIndex = buffer.indexOf(kSoh);
    const int stxIndex = buffer.indexOf(kStx);
    if (sohIndex < 0 && stxIndex < 0)
    {
        return -1;
    }
    const int index = (sohIndex >= 0 && (stxIndex < 0 || sohIndex < stxIndex)) ? sohIndex : stxIndex;
    if (buffer.left(index).contains(atHeaderHint()))
    {
        return -1;
    }
    return index;
}
}

// 功能：记住三个注入回调，初始不进任何一轮接收。
// 参数说明：sendBytes 发字节，takeBytes 取回包，nowMs 取当前毫秒。
// 返回：无。
XmodemReceiver::XmodemReceiver(SendBytes sendBytes, TakeBytes takeBytes, NowMs nowMs,
                               QObject *parent)
    : QObject(parent)
    , m_sendBytes(std::move(sendBytes))
    , m_takeBytes(std::move(takeBytes))
    , m_nowMs(std::move(nowMs))
{
}

// 功能：开新一轮接收，清掉上一轮计数并把等待计时起点摆好。
// 参数说明：无。
// 返回：无。
void XmodemReceiver::start()
{
    resetRoundState();
    m_running = true;
    const qint64 nowMs = m_nowMs();
    m_cTimer = nowMs;
    m_idleDeadline = nowMs + kHandshakeTimeoutMs;
    m_lastRxMs = nowMs;
}

// 功能：推进一轮接收，等同 Python 接收循环的一次迭代。
// 参数说明：无。
// 返回：无。
void XmodemReceiver::poll()
{
    if (!m_running)
    {
        return;
    }
    if (!runTimers(m_nowMs()))
    {
        return;
    }
    drainReplies();
}

// 功能：用户取消，按失败收尾。
// 参数说明：无。
// 返回：无。
void XmodemReceiver::cancel()
{
    finishRound(false);
}

void XmodemReceiver::setFaults(const XmodemFaults &faults)
{
    m_faults = faults;
}

XmodemFaults XmodemReceiver::faults() const
{
    return m_faults;
}

XmodemStats XmodemReceiver::stats() const
{
    return m_stats;
}

qint64 XmodemReceiver::firmwareSize() const
{
    return m_firmwareSize;
}

int XmodemReceiver::totalPackets() const
{
    return m_totalPackets;
}

bool XmodemReceiver::isRunning() const
{
    return m_running;
}

// 功能：一轮里的定时动作，顺序与源码启动节拍一致 (serial_page.py:4456-4491)。
// 参数说明：nowMs 是当前毫秒。
// 返回：true 表示可以继续读字节；false 表示本轮已收尾。
bool XmodemReceiver::runTimers(qint64 nowMs)
{
    if (applyCanAbort())
    {
        return false;
    }
    applyPidInterference(nowMs);
    if (!m_started && m_inXmodem && !keepAliveForFirstPacket(nowMs))
    {
        return false;
    }
    if (!m_inXmodem && m_handshakeStage == 1)
    {
        keepAliveForOtaRequest(nowMs);
    }
    if (!m_started && nowMs > m_idleDeadline)
    {
        emit logLine(XmodemLogLevel::Err, QStringLiteral("!! 等待 ESP32 超时 (无 OTA 请求)"));
        finishRound(false);
        return false;
    }
    return true;
}

// 功能：CAN 中止故障：发两个 0x18 后按失败收尾 (serial_page.py:4458-4465)。
// 参数说明：无。
// 返回：true 表示本轮已收尾。
bool XmodemReceiver::applyCanAbort()
{
    if (!m_faults.canAbort)
    {
        return false;
    }
    m_faults.canAbort = false;
    sendByte(kCan);
    sendByte(kCan);
    emit logLine(XmodemLogLevel::Warn, QStringLiteral("故障注入：已发送双 CAN"));
    finishRound(false);
    return true;
}

// 功能：PID 干扰故障：置干扰模式后丢弃收到的字节，并每 0.5 秒发一帧 READ_PID。
// 参数说明：nowMs 是当前毫秒。
// 返回：无。
void XmodemReceiver::applyPidInterference(qint64 nowMs)
{
    if (m_faults.pidReboot)
    {
        m_faults.pidReboot = false;
        m_rebootMode = true;
        m_buffer.clear();
        m_pidTimerMs = nowMs - kPidRepeatMs;
        emit logLine(XmodemLogLevel::Warn, QStringLiteral("故障注入：MCU 重启，开始发送 PID 干扰帧"));
    }
    if (!m_rebootMode || nowMs - m_pidTimerMs < kPidRepeatMs)
    {
        return;
    }
    m_sendBytes(protocol::buildAtFrame(kAidReadPid, QByteArray(1, kPidPayload)));
    m_pidTimerMs = nowMs;
}

// 功能：等首包保活：每 1.0 秒发 C，等满 60 秒仍无首包按失败收尾。
// 参数说明：nowMs 是当前毫秒。
// 返回：true 表示还能继续等。
bool XmodemReceiver::keepAliveForFirstPacket(qint64 nowMs)
{
    if (nowMs - m_cTimer >= kCRepeatMs)
    {
        sendByte(kC);
        m_cTimer = nowMs;
    }
    if (nowMs <= m_idleDeadline)
    {
        return true;
    }
    emit logLine(XmodemLogLevel::Err, QStringLiteral("!! 等待 ESP32 超时 (未收到 XMODEM 首包)"));
    finishRound(false);
    return false;
}

// 功能：已回 0x8801 后主动补发 READ_OTA_START，催对端开始发固件。
// 参数说明：nowMs 是当前毫秒。
// 返回：无。
void XmodemReceiver::keepAliveForOtaRequest(qint64 nowMs)
{
    if (nowMs - m_cTimer < kRequestStartRepeatMs)
    {
        return;
    }
    m_sendBytes(protocol::buildAtFrame(kAidReadOtaStart));
    m_cTimer = nowMs;
}

// 功能：取一轮回包；没数据时做传输中断判定，有数据时先打预览再解帧。
// 参数说明：无。
// 返回：无。
void XmodemReceiver::drainReplies()
{
    const QByteArray data = m_takeBytes();
    if (data.isEmpty())
    {
        handleEmptyReply();
        return;
    }
    m_lastRxMs = m_nowMs();
    reportRawPreview(data);
    // 干扰模式下收到的字节直接丢弃，不写盘也不解帧 (serial_page.py:4517-4518)。
    if (m_rebootMode)
    {
        return;
    }
    m_buffer.append(data);
    if (m_inXmodem)
    {
        consumeXmodemFrames();
        return;
    }
    consumeAtHandshake();
}

// 功能：没有新字节时的处理：传输已开始且 120 秒无数据就判中断。
// 参数说明：无。
// 返回：无。
void XmodemReceiver::handleEmptyReply()
{
    if (!m_started || m_nowMs() - m_lastRxMs <= kIdleTimeoutMs)
    {
        return;
    }
    emit logLine(XmodemLogLevel::Err, QStringLiteral("!! 传输中断 (120s 无数据)"));
    finishRound(false);
}

// 功能：打一行收到的原始字节，握手阶段每条都打，传输开始后每 1.0 秒最多一条。
// 参数说明：data 是本次读到的字节。
// 返回：无。
void XmodemReceiver::reportRawPreview(const QByteArray &data)
{
    const qint64 nowMs = m_nowMs();
    if (m_started && nowMs - m_lastPreviewMs < kPreviewThrottleMs)
    {
        return;
    }
    m_lastPreviewMs = nowMs;
    const int shown = qMin(data.size(), kPreviewBytes);
    QString preview;
    for (int index = 0; index < shown; ++index)
    {
        preview += hexText(static_cast<quint8>(data.at(index)), 2) + QLatin1Char(' ');
    }
    if (data.size() > kPreviewBytes)
    {
        preview += QStringLiteral("…");
    }
    emit logLine(XmodemLogLevel::Monitor,
                 QStringLiteral("RX<%1B> %2").arg(data.size()).arg(preview.trimmed()));
}

// 功能：握手阶段循环解帧，凑不齐就等下一轮。
// 参数说明：无。
// 返回：无。
void XmodemReceiver::consumeAtHandshake()
{
    while (m_running)
    {
        const protocol::AtFrameSearch search = protocol::findAtFrame(m_buffer);
        if (search.index < 0)
        {
            handleUntrustedTail();
            return;
        }
        if (!search.complete)
        {
            return;
        }
        const QByteArray raw = m_buffer.mid(search.index, search.totalLength);
        m_buffer.remove(0, search.index + search.totalLength);
        const protocol::AtFrame frame = protocol::parseAtFrame(raw);
        consumeHandshakeFrame(frame.commandId, frame.payload);
        if (m_inXmodem)
        {
            return;
        }
    }
}

// 功能：没有可信 AT 帧头时的处理。
// 参数说明：无。
// 返回：无。
void XmodemReceiver::handleUntrustedTail()
{
    const int startIndex = xmodemStartIndex(m_buffer);
    // 源码用 hs>=2 判断「已发过 0x0802」，但 hs 只会是 0/1/3，这个分支永远进不去，
    // 属于死代码（疑似缺陷，证据 serial_page.py:4532、4572、4578）。
    if (m_handshakeStage >= kHandshakeStageRequested && startIndex >= 0)
    {
        m_buffer.remove(0, startIndex);
        enterXmodemPhase();
        emit logLine(XmodemLogLevel::Monitor, QStringLiteral("ESP32 进入 XMODEM 发送, 启动接收"));
        return;
    }
    // 疑似缺陷：源码在找不到可信帧头时只保留末尾 4 字节 (serial_page.py:4552-4553)。
    // 帧头正好 4 字节，若某一轮只到了 5~7 字节（41 54 00 01 再加 1~3 字节），
    // 末尾 4 字节会把开头的 0x41 裁掉，之后再也拼不回帧头，表现为握手超时。
    // 这里按源码原样复刻，不修。
    if (m_buffer.size() > kHandshakeTailKeep)
    {
        m_buffer = m_buffer.right(kHandshakeTailKeep);
    }
}

// 功能：按命令字处理握手帧：0x0801 回接受，0x8802 切 XMODEM，其余记一条告警。
// 参数说明：aid 是命令字，payload 是负载。
// 返回：无。
void XmodemReceiver::consumeHandshakeFrame(quint16 aid, const QByteArray &payload)
{
    if (aid == kAidWriteOtaStart && m_handshakeStage == 0)
    {
        handleWriteOtaStart(payload);
        return;
    }
    if (aid == kAidReadOtaStartRsp && m_handshakeStage >= 1)
    {
        emit logLine(XmodemLogLevel::Monitor, QStringLiteral("收到 READ_OTA_START_RSP, 握手完成"));
        m_handshakeStage = 3;
        enterXmodemPhase();
        emit logLine(XmodemLogLevel::Monitor, QStringLiteral("等待 XMODEM 首包… (每 1s 发 C)"));
        return;
    }
    emit logLine(XmodemLogLevel::Warn,
                 QStringLiteral("!! 握手阶段收到未预期 aid=0x%1").arg(hexText(aid, 4)));
}

// 功能：收到 WRITE_OTA_START，解固件字节数、回 0x8801 接受，并进入等 0x8802。
// 参数说明：payload 是整帧负载，前 4 字节按大端是固件字节数。
// 返回：无。
void XmodemReceiver::handleWriteOtaStart(const QByteArray &payload)
{
    m_firmwareSize = 0;
    if (payload.size() >= kFirmwareSizeBytes)
    {
        m_firmwareSize = static_cast<qint64>(qFromBigEndian<quint32>(payload.constData()));
    }
    recomputeEstimatedPackets();
    emit milestone(QStringLiteral("收到 WRITE_OTA_START, 固件 %1 字节 (%2 包), 回复接受")
                       .arg(m_firmwareSize)
                       .arg(m_totalPackets));
    m_sendBytes(protocol::buildAtFrame(kAidWriteOtaStartRsp, QByteArray(1, 0x00)));
    m_handshakeStage = 1;
    m_cTimer = m_nowMs();
    m_idleDeadline = m_nowMs() + kHandshakeTimeoutMs;
}

// 功能：切到 XMODEM 阶段：重置等待计时并点亮故障按钮。
// 参数说明：无。
// 返回：无。
void XmodemReceiver::enterXmodemPhase()
{
    m_inXmodem = true;
    m_cTimer = m_nowMs();
    m_idleDeadline = m_nowMs() + kHandshakeTimeoutMs;
    emit faultButtonsEnabled();
}

// 功能：XMODEM 阶段循环解帧，直到缓冲空或本轮收尾。
// 参数说明：无。
// 返回：无。
void XmodemReceiver::consumeXmodemFrames()
{
    while (m_running && !m_buffer.isEmpty())
    {
        if (consumeHeadByte())
        {
            continue;
        }
        if (!tryConsumeDataFrame())
        {
            return;
        }
    }
}

// 功能：看缓冲区头字节，控制字节就地处理。
// 参数说明：无。
// 返回：true 表示这个字节已处理掉；false 表示头字节是数据帧头。
bool XmodemReceiver::consumeHeadByte()
{
    const char head = m_buffer.at(0);
    if (head == kEot)
    {
        m_buffer.remove(0, 1);
        handleEot();
        return true;
    }
    if (head == kCan)
    {
        m_buffer.remove(0, 1);
        emit logLine(XmodemLogLevel::Err, QStringLiteral("!! 对端 CAN 中止"));
        finishRound(false);
        return true;
    }
    if (head == kSoh || head == kStx)
    {
        return false;
    }
    // 帧头错位：丢掉这个字节重新对齐 (serial_page.py:4618-4621)。
    m_buffer.remove(0, 1);
    return true;
}

// 功能：EOT 处理，按故障开关决定回 NACK、不回，还是正常回 ACK 收尾。
// 参数说明：无。
// 返回：无。
void XmodemReceiver::handleEot()
{
    if (m_faults.eotNackOnce)
    {
        m_faults.eotNackOnce = false;
        sendByte(kNack);
        emit logLine(XmodemLogLevel::Warn, QStringLiteral("故障注入：首次 EOT 已回复 NACK"));
        return;
    }
    if (m_faults.eotNoAck)
    {
        emit logLine(XmodemLogLevel::Warn, QStringLiteral("故障注入：已丢弃 EOT ACK"));
        return;
    }
    sendByte(kAck);
    emit milestone(QStringLiteral("完成 %1 包 / %2 字节").arg(m_stats.packets).arg(m_stats.bytes));
    finishRound(true);
}

// 功能：收满一帧就取走并按实际块大小处理。
// 参数说明：无。
// 返回：false 表示帧还没收全，等下一轮。
bool XmodemReceiver::tryConsumeDataFrame()
{
    const bool isSoh = (m_buffer.at(0) == kSoh);
    const int frameLength = isSoh ? kFrameSohLength : kFrameStxLength;
    if (m_buffer.size() < frameLength)
    {
        return false;
    }
    const int payloadBytes = isSoh ? kPayloadSoh : kPayloadStx;
    const QByteArray frame = m_buffer.left(frameLength);
    m_buffer.remove(0, frameLength);
    // 首包到达说明传输真的开始了，把 60 秒等待窗重新起算 (serial_page.py:4628-4630)。
    if (!m_started)
    {
        m_started = true;
        m_idleDeadline = m_nowMs() + kHandshakeTimeoutMs;
    }
    applyBlockSize(payloadBytes);
    consumeDataFrame(frame, payloadBytes);
    return true;
}

// 功能：块大小变化时按实际块重算总包数，并打一条模式日志。
// 参数说明：payloadBytes 是本帧的负载字节数。
// 返回：无。
void XmodemReceiver::applyBlockSize(int payloadBytes)
{
    if (payloadBytes == m_stats.blockSize)
    {
        return;
    }
    m_stats.blockSize = payloadBytes;
    if (m_firmwareSize > 0)
    {
        m_totalPackets = static_cast<int>((m_firmwareSize + payloadBytes - 1) / payloadBytes);
    }
    const QString modeName = (payloadBytes == kPayloadStx) ? QStringLiteral("1K")
                                                           : QStringLiteral("128");
    emit logLine(XmodemLogLevel::Monitor,
                 QStringLiteral("XMODEM-%1 模式 (块 %2B, 共 %3 包)")
                     .arg(modeName)
                     .arg(payloadBytes)
                     .arg(m_totalPackets));
}

// 功能：校验 id 互补、CRC16 和一次性 NACK 故障，全通过才进入序号判断。
// 参数说明：frame 是整帧字节，payloadBytes 是负载长度。
// 返回：无。
void XmodemReceiver::consumeDataFrame(const QByteArray &frame, int payloadBytes)
{
    const quint8 packetId = static_cast<quint8>(frame.at(1));
    const quint8 invertedId = static_cast<quint8>(frame.at(2));
    const QByteArray payload = frame.mid(3, payloadBytes);
    const quint16 crcReceived = readBigEndian16(frame, 3 + payloadBytes);
    if (invertedId != static_cast<quint8>(0xFF - packetId))
    {
        ++m_stats.badPackets;
        emit logLine(XmodemLogLevel::Err,
                     QStringLiteral("!! 包 %1: id 互补校验错, NACK").arg(packetId));
        sendByte(kNack);
        return;
    }
    const quint16 crcCalculated = protocol::crc16Xmodem(payload);
    if (crcReceived != crcCalculated)
    {
        ++m_stats.badPackets;
        emit logLine(XmodemLogLevel::Err,
                     QStringLiteral("!! 包 %1: CRC 错 (收 %2 算 %3), NACK")
                         .arg(packetId)
                         .arg(hexText(crcReceived, 4))
                         .arg(hexText(crcCalculated, 4)));
        sendByte(kNack);
        return;
    }
    if (m_faults.nackNext)
    {
        m_faults.nackNext = false;
        ++m_stats.badPackets;
        emit logLine(XmodemLogLevel::Warn, QStringLiteral("故障注入：包 %1 已回复 NACK").arg(packetId));
        sendByte(kNack);
        return;
    }
    acceptPacket(packetId, payload);
}

// 功能：序号判断：首包定基准，重复包只回 ACK，跳号包回 NACK。
// 参数说明：packetId 是本帧序号，payload 是校验通过的负载。
// 返回：无。
void XmodemReceiver::acceptPacket(quint8 packetId, const QByteArray &payload)
{
    if (m_stats.packets == 0 && packetId != 1)
    {
        emit logLine(XmodemLogLevel::Warn,
                     QStringLiteral("!! 首包 id=%1 (期望 1), 仍以其为基准").arg(packetId));
    }
    const bool duplicated = (m_stats.packets > 0 && packetId == m_lastPacketId);
    const bool expected = (m_stats.packets == 0 || packetId == expectedNextId());
    if (!duplicated && !expected)
    {
        ++m_stats.badPackets;
        emit logLine(XmodemLogLevel::Err,
                     QStringLiteral("!! 包 %1: 序号跳变 (期望 %2), NACK")
                         .arg(packetId)
                         .arg(expectedNextId()));
        sendByte(kNack);
        return;
    }
    m_lastPacketId = packetId;
    if (!duplicated)
    {
        storeChunk(packetId, payload);
    }
    sendDataAck();
}

// 功能：按固件实际大小截断后交出一包数据，并累加包数与字节数。
// 参数说明：packetId 是本帧序号，payload 是整块负载。
// 返回：无。
void XmodemReceiver::storeChunk(quint8 packetId, const QByteArray &payload)
{
    QByteArray chunk = payload;
    if (m_firmwareSize > 0)
    {
        const qint64 remain = m_firmwareSize - m_stats.bytes;
        if (remain <= 0)
        {
            return;
        }
        chunk = chunk.left(static_cast<int>(remain));
    }
    m_stats.bytes += chunk.size();
    ++m_stats.packets;
    emit packetStored(packetId, chunk);
    reportProgress();
}

// 功能：按 1% 粒度发进度里程碑；总包数未知时只报包数与字节数。
// 参数说明：无。
// 返回：无。
void XmodemReceiver::reportProgress()
{
    if (m_totalPackets <= 0)
    {
        emit milestone(QStringLiteral("接收中 %1 包 / %2 字节").arg(m_stats.packets).arg(m_stats.bytes));
        return;
    }
    const int percent = qMin(100, m_stats.packets * 100 / m_totalPackets);
    if (percent == m_lastPercent)
    {
        return;
    }
    m_lastPercent = percent;
    emit milestone(QStringLiteral("接收中 %1/%2 包 (%3%) / %4 字节")
                       .arg(m_stats.packets)
                       .arg(m_totalPackets)
                       .arg(percent)
                       .arg(m_stats.bytes));
}

// 功能：回数据 ACK，丢 ACK 故障开着时不回并按 1.0 秒节流记一条日志。
// 参数说明：无。
// 返回：无。
void XmodemReceiver::sendDataAck()
{
    if (!m_faults.dropAck)
    {
        sendByte(kAck);
        return;
    }
    const qint64 nowMs = m_nowMs();
    if (nowMs - m_lastDropAckMs < kDropAckLogMs)
    {
        return;
    }
    m_lastDropAckMs = nowMs;
    emit logLine(XmodemLogLevel::Warn, QStringLiteral("故障注入：已丢弃数据 ACK"));
}

// 功能：发一个控制字节。
// 参数说明：value 是要发的字节。
// 返回：无。
void XmodemReceiver::sendByte(char value)
{
    m_sendBytes(QByteArray(1, value));
}

// 功能：收尾，保证一轮只发一次 finished。
// 参数说明：ok 为 true 表示正常收完。
// 返回：无。
void XmodemReceiver::finishRound(bool ok)
{
    if (!m_running)
    {
        return;
    }
    m_running = false;
    emit finished(ok);
}

// 功能：按 128 字节估算总包数，固件大小未知记 0 (serial_page.py:4567)。
// 参数说明：无。
// 返回：无。
void XmodemReceiver::recomputeEstimatedPackets()
{
    if (m_firmwareSize <= 0)
    {
        m_totalPackets = 0;
        return;
    }
    m_totalPackets = static_cast<int>((m_firmwareSize + kEstimatedPacketBytes - 1)
                                      / kEstimatedPacketBytes);
}

// 功能：算下一个期望序号，0xFF 之后回到 0x01 (serial_page.py:4684)。
// 参数说明：无。
// 返回：期望的下一个包序号。
quint8 XmodemReceiver::expectedNextId() const
{
    if (m_lastPacketId == kIdWrapBase)
    {
        return 0x01;
    }
    return static_cast<quint8>(m_lastPacketId + 1);
}

// 功能：把一轮的状态、计数、时间戳全部复位。
// 参数说明：无。
// 返回：无。
void XmodemReceiver::resetRoundState()
{
    m_buffer.clear();
    m_stats = XmodemStats();
    m_firmwareSize = 0;
    m_totalPackets = 0;
    m_lastPacketId = 0;
    m_handshakeStage = 0;
    m_inXmodem = false;
    m_started = false;
    m_rebootMode = false;
    m_lastPercent = -1;
    // 源码里的时间基准是 monotonic，恒大于 1 秒的节流窗；这里留成负数，假时钟从 0 起算也能记第一条。
    m_lastDropAckMs = -kDropAckLogMs;
    m_pidTimerMs = 0;
    m_lastPreviewMs = 0;
}
}
