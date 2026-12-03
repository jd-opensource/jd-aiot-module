#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QUrl>

// 云端 WebSocket 的窄接口：真正的 WSS 适配器与单测的假实现都实现它，客户端只认这个接口。
// 线程约束：调用与回调在同一个线程；不开线程，所有结果走信号。
//
// openUrl ──► opened ──► sendText/sendPing ──► textReceived / binaryReceived
//                └─ closed / errorOccurred ──► 客户端按断线处理

namespace transport
{
class WsTransport : public QObject
{
    Q_OBJECT

public:
    explicit WsTransport(QObject *parent = nullptr);
    ~WsTransport() override;

    // 开始建链。参数说明：url 是带好查询参数的完整地址。
    virtual void openUrl(const QUrl &url) = 0;
    // 主动关闭连接；已关闭也安全。
    virtual void closeSocket() = 0;
    // 连接是否还在。
    virtual bool isSocketOpen() const = 0;
    // 发一条文本帧。返回 true 表示已交给底层。
    virtual bool sendText(const QString &text) = 0;
    // 发一个 ping 帧，用来做心跳。
    virtual void sendPing() = 0;

signals:
    // 链路已建立。
    void opened();
    // 收到一条文本帧。参数说明：text 是原文。
    void textReceived(const QString &text);
    // 收到一条二进制帧。参数说明：data 是帧内容。
    void binaryReceived(const QByteArray &data);
    // 链路出错。参数说明：error 是原因文本。
    void errorOccurred(const QString &error);
    // 链路关闭。参数说明：code 是关闭码，reason 是原因文本。
    void closed(int code, const QString &reason);
    // 收到对端 pong，说明心跳还活着。
    void pongReceived();

private:
    Q_DISABLE_COPY(WsTransport)
};
}
