#include "pages/serial/SerialBus.h"

/*
 * 串口总线的当前实现：Gate 3 M0 只落接口与日志缓冲，串口会话与工作线程由 serial-core 补。
 * 冻结的对外行为见 SerialBus.h。
 */
namespace pages
{
/* 私有实现：目前只有日志缓冲，串口会话由 serial-core 加。 */
class SerialBus::Impl
{
public:
    joytool::LogBuffer buffer;   /* 日志行存储，日志视图直接读它 */
};

/*
 * 构造总线。参数：parent 是父对象。返回：无。
 */
SerialBus::SerialBus(QObject *parent)
    : QObject(parent)
    , m_impl(new Impl)
{
}

/*
 * 析构总线。参数：无。返回：无。
 */
SerialBus::~SerialBus()
{
    delete m_impl;
}

/* 开始监视。参数：portName 端口名，baudText 波特率文本，resetOnConnect 是否复位。返回：false=未启动。 */
bool SerialBus::startMonitor(const QString &portName, const QString &baudText, bool resetOnConnect)
{
    Q_UNUSED(portName);
    Q_UNUSED(baudText);
    Q_UNUSED(resetOnConnect);
    return false;
}

/* 停止监视。参数：无。返回：无。 */
void SerialBus::stopMonitor()
{
}

/* 是否在监视。参数：无。返回：永远 false（会话未接）。 */
bool SerialBus::isMonitoring() const
{
    return false;
}

/* 端口是否打开。参数：无。返回：永远 false（会话未接）。 */
bool SerialBus::isOpen() const
{
    return false;
}

/* 当前端口名。参数：无。返回：空串（会话未接）。 */
QString SerialBus::portName() const
{
    return QString();
}

/* 当前波特率。参数：无。返回：0（会话未接）。 */
int SerialBus::baudRate() const
{
    return 0;
}

/* 切切帧方式。参数：mode 方式。返回：无。 */
void SerialBus::setFrameMode(transport::SerialFrameMode mode)
{
    Q_UNUSED(mode);
}

/* 换假端口（单测用）。参数：port 假端口，空表示恢复真实串口。返回：无。 */
void SerialBus::setPortOverride(transport::BytePort *port)
{
    Q_UNUSED(port);
}

/* 原样写字节。参数：bytes 字节串。返回：false=没写出去。 */
bool SerialBus::writeRaw(const QByteArray &bytes)
{
    Q_UNUSED(bytes);
    return false;
}

/* 写一帧 AT。参数：commandId 命令字，payload 负载。返回：false=没写出去。 */
bool SerialBus::writeAt(quint16 commandId, const QByteArray &payload)
{
    Q_UNUSED(commandId);
    Q_UNUSED(payload);
    return false;
}

/* 写一帧 CIAS。参数：commandId 命令字，payload 负载。返回：false=没写出去。 */
bool SerialBus::writeCias(quint16 commandId, const QByteArray &payload)
{
    Q_UNUSED(commandId);
    Q_UNUSED(payload);
    return false;
}

/* 异步 AT 请求。参数：requestCommandId 请求命令字，payload 负载，timeoutMs 超时，context 防悬空对象，
   handler 回调。返回：请求号，0=没发出去。 */
quint64 SerialBus::sendAtRequest(quint16 requestCommandId, const QByteArray &payload, int timeoutMs,
                                 QObject *context, const AtReplyHandler &handler)
{
    Q_UNUSED(requestCommandId);
    Q_UNUSED(payload);
    Q_UNUSED(timeoutMs);
    Q_UNUSED(context);
    Q_UNUSED(handler);
    return 0;
}

/* 同步 AT 请求。参数：requestCommandId 请求命令字，payload 负载，timeoutMs 超时，frameOut 回包输出。
   返回：true=收到回包。 */
bool SerialBus::sendAtAndWait(quint16 requestCommandId, const QByteArray &payload, int timeoutMs,
                              protocol::AtFrame *frameOut)
{
    Q_UNUSED(requestCommandId);
    Q_UNUSED(payload);
    Q_UNUSED(timeoutMs);
    Q_UNUSED(frameOut);
    return false;
}

/* 取消请求。参数：requestId 请求号。返回：无。 */
void SerialBus::cancelRequest(quint64 requestId)
{
    Q_UNUSED(requestId);
}

/* 记一行日志。参数：level 等级，text 原文。返回：无。 */
void SerialBus::log(joytool::LogLevel level, const QString &text)
{
    m_impl->buffer.append(level, text);
}

/* 日志缓冲。参数：无。返回：缓冲指针，活得比总线短。 */
joytool::LogBuffer *SerialBus::logBuffer() const
{
    return &m_impl->buffer;
}

/* 打开日志文件。参数：path 文件路径。返回：false=打不开（当前未实现）。 */
bool SerialBus::openLogFile(const QString &path)
{
    Q_UNUSED(path);
    return false;
}

/* 关闭日志文件。参数：无。返回：无。 */
void SerialBus::closeLogFile()
{
}

/* 日志文件路径。参数：无。返回：空串（未实现）。 */
QString SerialBus::logFilePath() const
{
    return QString();
}

/* 工程根。参数：无。返回：空串（未实现）。 */
QString SerialBus::projectRoot() const
{
    return QString();
}

/* 设工程根。参数：root 绝对路径。返回：无。 */
void SerialBus::setProjectRoot(const QString &root)
{
    Q_UNUSED(root);
}
}
