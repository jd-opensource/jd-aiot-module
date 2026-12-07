#include "transport/serial_session.h"

namespace transport
{
namespace
{
// 波特率填错时回落的默认值 (serial_page.py:46 DEFAULT_BAUD)。
constexpr int kDefaultBaud = 115200;
// 掉线后重连尝试间隔 (serial_page.py:61 RECONNECT_SEC)。
constexpr int kReconnectDelayMs = 1000;
// Espressif 官方 VID，精确锁定原生 USB-Serial/JTAG 口 (serial_page.py:45 ESP32_VID)。
constexpr quint16 kEsp32VendorId = 0x303A;
// 复位时序每段 0.1 秒 (serial_page.py:2627、2631、2638)。
constexpr int kResetSegmentMs = 100;
// 普通桥释放 EN 后再等 0.05 秒 (serial_page.py:2641)。
constexpr int kResetReleaseWaitMs = 50;
// 原生口复位第二段之后释放 EN 的那一格是第 3 格。
constexpr int kNativeResetReleaseStep = 2;
// 普通桥复位释放 EN 的那一格是第 2 格。
constexpr int kClassicResetReleaseStep = 2;

// 未选择端口提示 (serial_page.py:2523)。
QString noPortText()
{
    return QStringLiteral("!! 未选择端口");
}

// 停止监视提示 (serial_page.py:2555)。
QString stopText()
{
    return QStringLiteral("=== 已停止监视 ===");
}

// 掉线提示 (serial_page.py:2902)。
QString disconnectedText()
{
    return QStringLiteral("=== 工具已断开连接 (设备掉线/拔出), 正在等待重连… ===");
}

// 已连接提示 (serial_page.py:2897)。
QString connectedText(const QString &portName, int baudRate)
{
    return QStringLiteral("=== 已连接 %1 @ %2 ===")
        .arg(portName)
        .arg(baudRate);
}

// 等待设备提示 (serial_page.py:2905)，只在掉线后第一次打不开时发一次。
// 端口给出失败原因时补在末尾，方便判断是「没插」还是「被别的程序占用」。
QString waitingText(const QString &portName, const QString &reason)
{
    if (reason.isEmpty())
    {
        return QStringLiteral("… 等待设备 %1 上线 (插入/上电即自动连接)").arg(portName);
    }
    return QStringLiteral("… 等待设备 %1 上线 (插入/上电即自动连接): %2").arg(portName, reason);
}

// 解析波特率文本；不是整数就按默认波特率 (serial_page.py:2526-2529)。
int parseBaudRate(const QString &baudText)
{
    bool parsed = false;
    const int baudRate = baudText.trimmed().toInt(&parsed);
    if (!parsed)
    {
        return kDefaultBaud;
    }
    return baudRate;
}
}

// 功能：建会话对象并把三个定时器接好。
// 参数说明：parent 是 Qt 父对象，负责释放。
// 返回：无。
SerialSession::SerialSession(QObject *parent)
    : QObject(parent)
{
    m_baudRate = kDefaultBaud;
    m_retryTimer.setSingleShot(true);
    connect(&m_retryTimer, &QTimer::timeout, this, &SerialSession::tryOpenPort);
    connect(&m_pollTimer, &QTimer::timeout, this, &SerialSession::drainPort);
    connect(&m_resetTimer, &QTimer::timeout, this, &SerialSession::advanceResetSequence);
}

// 功能：析构前停掉定时器并关端口，不留悬空回调。
// 参数说明：无。
// 返回：无。
SerialSession::~SerialSession()
{
    m_retryTimer.stop();
    m_pollTimer.stop();
    m_resetTimer.stop();
    if (m_port != nullptr && m_port->isOpen())
    {
        m_port->closePort();
    }
}

// 功能：换一个串口端口实现，并把它的两个通知接到会话上。
// 参数说明：port 是端口对象，可以为空表示没有端口。
// 返回：无。
void SerialSession::setPort(BytePort *port)
{
    if (m_port != nullptr)
    {
        disconnect(m_port, nullptr, this, nullptr);
    }
    m_port = port;
    if (m_port == nullptr)
    {
        return;
    }
    connect(m_port, &BytePort::readyRead, this, &SerialSession::drainPort);
    connect(m_port, &BytePort::readFailed, this, &SerialSession::onReadFailed);
}

void SerialSession::setResetOnConnect(bool on)
{
    m_resetOnConnect = on;
}

bool SerialSession::resetOnConnect() const
{
    return m_resetOnConnect;
}

void SerialSession::setFrameMode(SerialFrameMode mode)
{
    m_frameMode = mode;
}

// 功能：开始监视。空端口直接拒绝，重复启动也拒绝，波特率非法按默认值打开。
// 参数说明：portName 端口名，baudText 波特率输入框文本。
// 返回：true 表示已进入监视（端口可能还在重试）；false 表示没启动。
bool SerialSession::start(const QString &portName, const QString &baudText)
{
    const QString wantedPort = portName.trimmed();
    if (wantedPort.isEmpty())
    {
        emit message(noPortText());
        return false;
    }
    if (m_state != SerialState::Closed || m_port == nullptr)
    {
        return false;
    }
    m_portName = wantedPort;
    m_baudRate = parseBaudRate(baudText);
    m_waitingAnnounced = false;
    m_state = SerialState::WaitingPort;
    emit stateChanged(m_state);
    tryOpenPort();
    return true;
}

// 功能：停止监视，关端口并复位所有临时状态。
// 参数说明：无。
// 返回：无。
void SerialSession::stop()
{
    m_retryTimer.stop();
    m_pollTimer.stop();
    m_resetTimer.stop();
    m_resetStep = 0;
    m_waitingAnnounced = false;
    m_atSplitter.clear();
    m_ciasSplitter.clear();
    if (m_port != nullptr && m_port->isOpen())
    {
        m_port->closePort();
    }
    if (m_state == SerialState::Closed)
    {
        return;
    }
    m_state = SerialState::Closed;
    emit stateChanged(m_state);
    emit message(stopText());
}

SerialState SerialSession::state() const
{
    return m_state;
}

int SerialSession::baudRate() const
{
    return m_baudRate;
}

QString SerialSession::portName() const
{
    return m_portName;
}

// 功能：试着打开一次端口，成功就往下走，失败就排下一次重试。
// 参数说明：无。
// 返回：无。
void SerialSession::tryOpenPort()
{
    if (m_state == SerialState::Closed)
    {
        return;
    }
    if (m_port == nullptr || !m_port->openPort(m_portName, m_baudRate))
    {
        enterWaitingState();
        return;
    }
    openPortSucceeded();
}

// 功能：端口打开后先把 RTS 放掉、再放 DTR，然后按需走复位时序。
// 参数说明：无。
// 返回：无。
void SerialSession::openPortSucceeded()
{
    // 顺序不能反：ESP32-S3 原生 USB-Serial/JTAG 把「DTR 低 + RTS 高」当作复位信号
    // (esp32-s3 技术参考手册 33.4.2 CDC-ACM 复位说明)，先放 DTR 会正好凑成这个组合，
    // 手里这一下就把芯片复位、USB 重新枚举，工具随后判掉线再重连，于是无限重启。
    m_port->setRts(false);
    m_port->setDtr(false);
    if (m_resetOnConnect)
    {
        beginResetSequence();
        return;
    }
    enterOpenState();
}

// 功能：按端口 VID 选复位时序，并摆好第一段的控制线。
// 参数说明：无。
// 返回：无。
void SerialSession::beginResetSequence()
{
    m_resetNative = (m_port->vendorId() == kEsp32VendorId);
    m_resetStep = 0;
    m_port->setDtr(false);
    // 原生口靠 RTS 拉 EN，起始两线都低；普通桥一开始就把 EN 拉低进入复位。
    m_port->setRts(!m_resetNative);
    m_resetTimer.start(kResetSegmentMs);
}

// 功能：复位时序推进一格，按原生口/普通桥分派。
// 参数说明：无。
// 返回：无。
void SerialSession::advanceResetSequence()
{
    if (m_resetNative)
    {
        advanceNativeReset();
        return;
    }
    advanceClassicReset();
}

// 功能：原生 USB-Serial/JTAG 的复位时序：IO0 全程保持高，只脉冲 EN。
// 参数说明：无。
// 返回：无。
void SerialSession::advanceNativeReset()
{
    ++m_resetStep;
    // 第一段结束：RTS 置高请求复位，DTR 保持低让 IO0 为高，芯片正常启动。
    if (m_resetStep < kNativeResetReleaseStep)
    {
        m_port->setRts(true);
        m_port->setDtr(false);
        // Windows 只在设 RTS 时才传播 DTR，再设一次确保生效 (serial_page.py:2630)。
        m_port->setRts(true);
        return;
    }
    // 第二段结束：释放 EN 回到运行模式。
    m_port->setRts(false);
    m_port->setDtr(false);
    finishResetSequence();
}

// 功能：普通 USB-UART 桥的复位时序：EN 拉低 0.1 秒后释放，再等 0.05 秒。
// 参数说明：无。
// 返回：无。
void SerialSession::advanceClassicReset()
{
    ++m_resetStep;
    m_port->setDtr(false);
    // 第一段结束：EN 拉高释放复位，再多等一段 0.05 秒。
    if (m_resetStep < kClassicResetReleaseStep)
    {
        m_port->setRts(false);
        m_resetTimer.start(kResetReleaseWaitMs);
        return;
    }
    finishResetSequence();
}

// 功能：复位时序收尾，进入已打开状态。
// 参数说明：无。
// 返回：无。
void SerialSession::finishResetSequence()
{
    m_resetTimer.stop();
    m_resetStep = 0;
    enterOpenState();
}

// 功能：进入已打开状态，发一条「已连接」，并开始按读超时轮询。
// 参数说明：无。
// 返回：无。
void SerialSession::enterOpenState()
{
    m_state = SerialState::Open;
    m_waitingAnnounced = false;
    m_atSplitter.clear();
    m_ciasSplitter.clear();
    emit stateChanged(m_state);
    emit message(connectedText(m_portName, m_baudRate));
    emit connected(m_portName, m_baudRate);
    m_pollTimer.start(m_port->readTimeoutMs());
}

// 功能：进入等待重连：等待提示只发一次，之后每 1.0 秒重试。
// 参数说明：无。
// 返回：无。
void SerialSession::enterWaitingState()
{
    m_state = SerialState::WaitingPort;
    m_pollTimer.stop();
    m_atSplitter.clear();
    m_ciasSplitter.clear();
    emit stateChanged(m_state);
    if (!m_waitingAnnounced)
    {
        m_waitingAnnounced = true;
        emit waitingForPort(m_portName);
        /* 业务条件：端口对象在（打过一次但没开成）才取得到失败原因，没有对象就按无原因打。 */
        const QString reason = (m_port != nullptr) ? m_port->lastError() : QString();
        emit message(waitingText(m_portName, reason));
    }
    m_retryTimer.start(kReconnectDelayMs);
}

// 功能：读一次端口；没有可读字节就直接返回，绝不阻塞等待。
// 参数说明：无。
// 返回：无，可能发出文本行、AT 帧或 CIAS 帧。
void SerialSession::drainPort()
{
    if (m_state != SerialState::Open || m_port == nullptr)
    {
        return;
    }
    const int available = m_port->bytesAvailable();
    if (available <= 0)
    {
        return;
    }
    const int wanted = qMin(available, kSerialMaxReadBytes);
    const QByteArray chunk = m_port->readBytes(wanted);
    if (chunk.isEmpty())
    {
        return;
    }
    feedBytes(chunk);
}

// 功能：把读到的字节喂给当前切帧器，把切出来的事件原样发出去。
// 参数说明：bytes 是本次读到的字节。
// 返回：无。
void SerialSession::feedBytes(const QByteArray &bytes)
{
    if (m_frameMode == SerialFrameMode::CiasPassthrough)
    {
        m_ciasSplitter.append(bytes);
        const QVector<protocol::CiasFrame> frames = m_ciasSplitter.takeFrames();
        for (const protocol::CiasFrame &frame : frames)
        {
            emit ciasFrame(frame);
        }
        return;
    }
    m_atSplitter.append(bytes);
    const QVector<protocol::AtEvent> events = m_atSplitter.takeEvents();
    for (const protocol::AtEvent &event : events)
    {
        if (event.kind == protocol::AtEventKind::Frame)
        {
            emit atFrame(event.frame);
            continue;
        }
        emit textLine(event.text);
    }
}

// 功能：掉线处理：关端口清缓冲、发「已断开」与提示，然后立刻再试一次。
// 参数说明：reason 是端口给的原因，只用于将来排查，当前不进日志。
// 返回：无。
void SerialSession::onReadFailed(const QString &reason)
{
    Q_UNUSED(reason);
    if (m_state != SerialState::Open || m_port == nullptr)
    {
        return;
    }
    m_pollTimer.stop();
    m_resetTimer.stop();
    m_port->closePort();
    m_atSplitter.clear();
    m_ciasSplitter.clear();
    m_state = SerialState::WaitingPort;
    emit stateChanged(m_state);
    emit disconnected();
    emit message(disconnectedText());
    tryOpenPort();
}
}
