#pragma once

#include <QUrl>

#include "transport/ws_transport.h"

class QWebSocket;

// 云端 WSS 的真实适配器：握手、TLS、掩码帧、分片、ping/pong、关闭帧都交给 Qt 官方的 QWebSocket，
// 这里只把 Qt 的信号改名成 WsTransport 的窄接口，不自己拼帧、不自己管 TLS。
// 线程约束：跟调用方同一个线程；全程异步，结果只经 WsTransport 的信号回来。
//
// openUrl ──► QWebSocket::open ──► connected ──► opened ──► sendText/sendPing
//                      ├─ textMessageReceived / binaryMessageReceived ──► textReceived / binaryReceived
//                      └─ errorOccurred / pong / disconnected ──► errorOccurred / pongReceived / closed

namespace transport
{
class QWebSocketTransport : public WsTransport
{
    Q_OBJECT

public:
    explicit QWebSocketTransport(QObject *parent = nullptr);
    ~QWebSocketTransport() override;

    void openUrl(const QUrl &url) override;
    void closeSocket() override;
    bool isSocketOpen() const override;
    bool sendText(const QString &text) override;
    void sendPing() override;

private:
    QWebSocket *m_socket = nullptr;  // Qt 官方 WebSocket，本对象的子对象
};
}
