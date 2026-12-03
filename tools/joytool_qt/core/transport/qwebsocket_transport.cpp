#include "transport/qwebsocket_transport.h"

#include <QWebSocket>

namespace transport
{
// 功能：建 Qt 官方 WebSocket，并把它的六类事件接到窄接口信号上。
// 参数说明：parent 是 Qt 父对象，负责释放本对象和内部的 QWebSocket。
// 返回：无。
QWebSocketTransport::QWebSocketTransport(QObject *parent)
    : WsTransport(parent)
    , m_socket(new QWebSocket(QString(), QWebSocketProtocol::VersionLatest, this))
{
    connect(m_socket, &QWebSocket::connected, this, [this]()
    {
        emit opened();
    });
    connect(m_socket, &QWebSocket::textMessageReceived, this, [this](const QString &text)
    {
        emit textReceived(text);
    });
    connect(m_socket, &QWebSocket::binaryMessageReceived, this, [this](const QByteArray &data)
    {
        emit binaryReceived(data);
    });
    connect(m_socket, &QWebSocket::errorOccurred, this, [this](QAbstractSocket::SocketError)
    {
        emit errorOccurred(m_socket->errorString());
    });
    connect(m_socket, &QWebSocket::pong, this, [this](quint64, const QByteArray &)
    {
        emit pongReceived();
    });
    // Qt 的 closeCode 默认就是 1000，只有收到对端关闭帧或本地 close() 时才改写；
    // 所以没收到关闭帧就被断 TCP 时，这里上报 1000、reason 为空，旧实现上报 1006。
    connect(m_socket, &QWebSocket::disconnected, this, [this]()
    {
        emit closed(static_cast<int>(m_socket->closeCode()), m_socket->closeReason());
    });
}

// 功能：析构时停掉底层套接字，避免子对象析构期间还在收数据。
// 参数说明：无。
// 返回：无。
QWebSocketTransport::~QWebSocketTransport()
{
    m_socket->abort();
}

// 功能：交给 QWebSocket 建链，wss 的 TLS 与握手都由它自己处理。
// 参数说明：url 是带好查询参数的完整地址。
// 返回：无，结果经 opened / errorOccurred / closed 回来。
void QWebSocketTransport::openUrl(const QUrl &url)
{
    m_socket->open(url);
}

// 功能：主动关闭：发关闭帧，等对端回关闭帧或 Qt 自己 3 秒后兜底断链。
// 参数说明：无。
// 返回：无；closed 要等 disconnected 才发，这里不会同步发出。
void QWebSocketTransport::closeSocket()
{
    m_socket->close();
}

bool QWebSocketTransport::isSocketOpen() const
{
    return m_socket->state() == QAbstractSocket::ConnectedState;
}

// 功能：发一条文本帧。
// 参数说明：text 是文本内容。
// 返回：true 表示链路开着，并且整条内容都交给了 Qt。
bool QWebSocketTransport::sendText(const QString &text)
{
    if (!isSocketOpen())
    {
        return false;
    }
    const QByteArray payload = text.toUtf8();
    return m_socket->sendTextMessage(text) == static_cast<qint64>(payload.size());
}

// 功能：发一个 ping 帧做心跳。
// 参数说明：无。
// 返回：无；没连上时 Qt 自己丢掉这个帧，不会崩。
void QWebSocketTransport::sendPing()
{
    m_socket->ping();
}
}
