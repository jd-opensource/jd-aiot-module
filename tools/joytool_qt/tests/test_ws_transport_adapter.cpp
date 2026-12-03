#include "transport/qwebsocket_transport.h"

#include <QSignalSpy>
#include <QTest>
#include <QUrl>

// 只测不需要真实网络就能验证的行为：构造/析构、未连接时的查询与发送、重复关闭、
// 以及 Qt 在 openUrl 阶段同步拒绝非法地址时的错误映射。真实建链没有对端，未实测。
class TestWsTransportAdapter : public QObject
{
    Q_OBJECT

private slots:
    void constructsAndDestroysWithParent();
    void reportsNotOpenBeforeConnect();
    void refusesSendBeforeConnect();
    void toleratesRepeatedClose();
    void toleratesPingBeforeConnect();
    void reportsErrorForNonWebSocketScheme();
};

// 带父对象构造，删父对象时子对象能正常析构。
void TestWsTransportAdapter::constructsAndDestroysWithParent()
{
    QObject *owner = new QObject();
    new transport::QWebSocketTransport(owner);
    QCOMPARE(owner->children().size(), 1);
    delete owner;
}

// 没建过链，isSocketOpen 必须是 false。
void TestWsTransportAdapter::reportsNotOpenBeforeConnect()
{
    transport::QWebSocketTransport ws;
    QVERIFY(!ws.isSocketOpen());
}

// 未连接时发文本返回 false，空文本也一样，不崩。
void TestWsTransportAdapter::refusesSendBeforeConnect()
{
    transport::QWebSocketTransport ws;
    QVERIFY(!ws.sendText(QStringLiteral("{\"contentType\":\"EVENT\"}")));
    QVERIFY(!ws.sendText(QString()));
}

// 未建链时连续 closeSocket 不崩，也不该凭空发 closed。
void TestWsTransportAdapter::toleratesRepeatedClose()
{
    transport::QWebSocketTransport ws;
    QSignalSpy closedSpy(&ws, &transport::WsTransport::closed);
    ws.closeSocket();
    ws.closeSocket();
    QCOMPARE(closedSpy.count(), 0);
    QVERIFY(!ws.isSocketOpen());
}

// 未建链时发 ping 不崩，链路状态不变。
void TestWsTransportAdapter::toleratesPingBeforeConnect()
{
    transport::QWebSocketTransport ws;
    ws.sendPing();
    QVERIFY(!ws.isSocketOpen());
}

// openUrl 收到非 ws/wss 地址时 Qt 当场报错，适配器把它改名成 errorOccurred。
void TestWsTransportAdapter::reportsErrorForNonWebSocketScheme()
{
    transport::QWebSocketTransport ws;
    QSignalSpy errorSpy(&ws, &transport::WsTransport::errorOccurred);
    ws.openUrl(QUrl(QStringLiteral("http://127.0.0.1:1/not-websocket")));
    QCOMPARE(errorSpy.count(), 1);
    QVERIFY(!errorSpy.at(0).at(0).toString().isEmpty());
    QVERIFY(!ws.isSocketOpen());
}

QTEST_GUILESS_MAIN(TestWsTransportAdapter)
#include "test_ws_transport_adapter.moc"
