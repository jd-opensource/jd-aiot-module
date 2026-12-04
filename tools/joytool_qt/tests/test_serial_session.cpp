#include "transport/serial_session.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QSignalSpy>
#include <QTest>
#include <QVector>

#include "protocol/at.h"
#include "protocol/cias.h"

// 假串口：记录控制线动作与写入字节，可主动制造打开失败与掉线，让会话逻辑跑真实状态机。
class FakeBytePort : public transport::BytePort
{
public:
    // 一次控制线动作：谁被拉、拉到什么电平、相对开测时刻过了多少毫秒。
    struct LineMove
    {
        bool isDtr = true;      // true=DTR，false=RTS
        bool high = false;      // true=置高
        qint64 atMs = 0;        // 相对计时起点的毫秒数
    };

    explicit FakeBytePort(QObject *parent = nullptr)
        : transport::BytePort(parent)
    {
        m_clock.start();
    }

    bool openPort(const QString &portName, int baudRate) override
    {
        ++openAttempts;
        lastPortName = portName;
        lastBaudRate = baudRate;
        if (failOpenCount > 0)
        {
            --failOpenCount;
            return false;
        }
        m_open = true;
        return true;
    }

    void closePort() override
    {
        ++closeCount;
        m_open = false;
    }

    bool isOpen() const override
    {
        return m_open;
    }

    qint64 writeBytes(const QByteArray &bytes) override
    {
        written += bytes;
        return bytes.size();
    }

    void setDtr(bool high) override
    {
        m_moves.append(LineMove{true, high, m_clock.elapsed()});
    }

    void setRts(bool high) override
    {
        m_moves.append(LineMove{false, high, m_clock.elapsed()});
    }

    int bytesAvailable() const override
    {
        return m_pending.size();
    }

    QByteArray readBytes(int maxBytes) override
    {
        const QByteArray out = m_pending.left(maxBytes);
        m_pending.remove(0, out.size());
        return out;
    }

    quint16 vendorId() const override
    {
        return m_vendorId;
    }

    int readTimeoutMs() const override
    {
        return transport::kSerialReadTimeoutMs;
    }

    // 打开失败时给出的原因；用例按需设置，默认空串等同于端口说不出原因。
    QString lastError() const override
    {
        return lastErrorText;
    }

    // 制造一次掉线，让会话走真实的读失败处理。
    void failRead()
    {
        emit readFailed(QStringLiteral("device gone"));
    }

    // 喂一段字节并通知会话可读。
    void feed(const QByteArray &bytes)
    {
        m_pending += bytes;
        emit readyRead();
    }

    QVector<LineMove> m_moves;     // 控制线动作流水
    QByteArray written;            // 会话写出的全部字节
    int openAttempts = 0;          // 调用过多少次打开
    int failOpenCount = 0;         // 接下来几次打开要失败
    int closeCount = 0;            // 调用过多少次关闭
    QString lastPortName;          // 最后一次打开的端口名
    int lastBaudRate = 0;          // 最后一次打开的波特率
    quint16 m_vendorId = 0x303A;   // 端口 VID，默认原生口
    QString lastErrorText;         // 打不开端口时给出的原因文本

private:
    QByteArray m_pending;      // 还没被会话读走的字节
    bool m_open = false;       // 端口是否打开
    QElapsedTimer m_clock;     // 量控制线动作间隔用
};

class TestSerialSession : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void refusesStartWithoutPort();
    void fallsBackToDefaultBaud();
    void keepsCustomBaud();
    void opensWithLinesLowAndReadTimeout();
    void splitsStickyTextAndFrame();
    void splitsCiasFrameInPassthrough();
    void stopClosesPortAndAnnounces();
    void resetsNativePortByPulsingEnOnly();
    void resetsClassicBridgeForOneTenth();
    void reconnectsAfterOneSecondAndAnnouncesOnce();
    void announcesWaitingOnlyOnce();
    void waitingMessageCarriesOpenFailureReason();
    void stopCancelsPendingReconnect();
};

void TestSerialSession::initTestCase()
{
    qRegisterMetaType<transport::SerialState>("transport::SerialState");
    qRegisterMetaType<protocol::AtFrame>("protocol::AtFrame");
    qRegisterMetaType<protocol::CiasFrame>("protocol::CiasFrame");
}

// 端口为空就拒绝，且不碰端口 (serial_page.py:2521-2525)。
void TestSerialSession::refusesStartWithoutPort()
{
    FakeBytePort port;
    transport::SerialSession session;
    session.setPort(&port);
    QSignalSpy messageSpy(&session, &transport::SerialSession::message);

    QVERIFY(!session.start(QStringLiteral("   "), QStringLiteral("115200")));
    QCOMPARE(port.openAttempts, 0);
    QCOMPARE(session.state(), transport::SerialState::Closed);
    QCOMPARE(messageSpy.count(), 1);
    QCOMPARE(messageSpy.at(0).at(0).toString(), QStringLiteral("!! 未选择端口"));
}

// 波特率填 abc 时按 115200 打开 (serial_page.py:2526-2529)。
void TestSerialSession::fallsBackToDefaultBaud()
{
    FakeBytePort port;
    transport::SerialSession session;
    session.setPort(&port);

    QVERIFY(session.start(QStringLiteral("COM7"), QStringLiteral("abc")));
    QCOMPARE(session.baudRate(), 115200);
    QCOMPARE(port.lastBaudRate, 115200);
}

// 手输的合法波特率原样用，不被兜底覆盖。
void TestSerialSession::keepsCustomBaud()
{
    FakeBytePort port;
    transport::SerialSession session;
    session.setPort(&port);

    QVERIFY(session.start(QStringLiteral("COM7"), QStringLiteral(" 921600 ")));
    QCOMPARE(session.baudRate(), 921600);
    QCOMPARE(port.lastBaudRate, 921600);
}

// 不勾复位时打开串口：DTR/RTS 都是低，读超时 0.2 秒 (serial_page.py:2596-2610)。
void TestSerialSession::opensWithLinesLowAndReadTimeout()
{
    FakeBytePort port;
    transport::SerialSession session;
    session.setPort(&port);
    QSignalSpy connectedSpy(&session, &transport::SerialSession::connected);

    QVERIFY(session.start(QStringLiteral("COM7"), QStringLiteral("115200")));
    QCOMPARE(session.state(), transport::SerialState::Open);
    QCOMPARE(connectedSpy.count(), 1);
    QCOMPARE(connectedSpy.at(0).at(0).toString(), QStringLiteral("COM7"));
    QCOMPARE(connectedSpy.at(0).at(1).toInt(), 115200);
    QVERIFY(!port.m_moves.isEmpty());
    for (const FakeBytePort::LineMove &move : port.m_moves)
    {
        QVERIFY2(!move.high, "不勾复位时不允许把任何控制线拉高");
    }
    QCOMPARE(port.readTimeoutMs(), 200);
}

// 文本行与 AT 帧混在一条流里、且帧被拆成两段到达，仍要各出各的事件。
void TestSerialSession::splitsStickyTextAndFrame()
{
    FakeBytePort port;
    transport::SerialSession session;
    session.setPort(&port);
    QSignalSpy textSpy(&session, &transport::SerialSession::textLine);
    QSignalSpy frameSpy(&session, &transport::SerialSession::atFrame);
    QVERIFY(session.start(QStringLiteral("COM7"), QStringLiteral("115200")));

    const QByteArray frame = protocol::buildAtFrame(0x0802, QByteArray("\x01\x02", 2));
    port.feed(QByteArray("I (123) boot ok\r\n") + frame.left(3));
    QCOMPARE(textSpy.count(), 1);
    QCOMPARE(textSpy.at(0).at(0).toString(), QStringLiteral("I (123) boot ok"));
    QCOMPARE(frameSpy.count(), 0);

    port.feed(frame.mid(3));
    QCOMPARE(frameSpy.count(), 1);
    const protocol::AtFrame received = frameSpy.at(0).at(0).value<protocol::AtFrame>();
    QCOMPARE(received.commandId, static_cast<quint16>(0x0802));
    QCOMPARE(received.payload, QByteArray("\x01\x02", 2));
}

// 透传模式按 CIAS 帧切，不再当文本行处理。
void TestSerialSession::splitsCiasFrameInPassthrough()
{
    FakeBytePort port;
    transport::SerialSession session;
    session.setPort(&port);
    session.setFrameMode(transport::SerialFrameMode::CiasPassthrough);
    QSignalSpy frameSpy(&session, &transport::SerialSession::ciasFrame);
    QSignalSpy textSpy(&session, &transport::SerialSession::textLine);
    QVERIFY(session.start(QStringLiteral("COM7"), QStringLiteral("115200")));

    const QByteArray frame = protocol::buildCiasFrame(0x0503, QByteArray("\x07", 1));
    port.feed(frame.left(6));
    QCOMPARE(frameSpy.count(), 0);
    port.feed(frame.mid(6));
    QCOMPARE(frameSpy.count(), 1);
    const protocol::CiasFrame received = frameSpy.at(0).at(0).value<protocol::CiasFrame>();
    QCOMPARE(received.commandId, static_cast<quint16>(0x0503));
    QCOMPARE(textSpy.count(), 0);
}

// 停止监视：关端口、状态回未打开、发「=== 已停止监视 ===」(serial_page.py:2539-2557)。
void TestSerialSession::stopClosesPortAndAnnounces()
{
    FakeBytePort port;
    transport::SerialSession session;
    session.setPort(&port);
    QSignalSpy messageSpy(&session, &transport::SerialSession::message);
    QVERIFY(session.start(QStringLiteral("COM7"), QStringLiteral("115200")));

    session.stop();
    QCOMPARE(session.state(), transport::SerialState::Closed);
    QVERIFY(!port.isOpen());
    QCOMPARE(port.closeCount, 1);
    QCOMPARE(messageSpy.last().at(0).toString(), QStringLiteral("=== 已停止监视 ==="));
}

// 原生口复位：IO0(DTR) 全程为低，只脉冲 EN(RTS)，两段各 0.1 秒 (serial_page.py:2622-2633)。
void TestSerialSession::resetsNativePortByPulsingEnOnly()
{
    FakeBytePort port;
    port.m_vendorId = 0x303A;
    transport::SerialSession session;
    session.setPort(&port);
    session.setResetOnConnect(true);
    QSignalSpy connectedSpy(&session, &transport::SerialSession::connected);

    QVERIFY(session.start(QStringLiteral("COM7"), QStringLiteral("115200")));
    QCOMPARE(connectedSpy.count(), 0);
    QVERIFY(QTest::qWaitFor([&connectedSpy]() { return connectedSpy.count() == 1; }, 900));

    QVector<qint64> rtsHighAt;
    qint64 rtsReleaseAt = -1;
    for (const FakeBytePort::LineMove &move : port.m_moves)
    {
        QVERIFY2(move.isDtr ? !move.high : true, "原生口复位期间 DTR 必须一直是低");
        if (move.isDtr)
        {
            continue;
        }
        if (move.high)
        {
            rtsHighAt.append(move.atMs);
            continue;
        }
        if (!rtsHighAt.isEmpty())
        {
            rtsReleaseAt = move.atMs;
        }
    }
    QVERIFY2(rtsHighAt.size() >= 2, "复位要拉 RTS 并再设一次确保生效");
    QVERIFY(qAbs(rtsHighAt.first() - 100) <= 60);
    QVERIFY2(qAbs(rtsHighAt.last() - rtsHighAt.first()) <= 10, "两次 RTS 取值要在同一段里");
    QVERIFY(rtsReleaseAt >= 0);
    QVERIFY(qAbs(rtsReleaseAt - 200) <= 80);
}

// 普通桥复位：EN(RTS) 拉低 0.1 秒后释放，再等 0.05 秒才收尾 (serial_page.py:2634-2641)。
void TestSerialSession::resetsClassicBridgeForOneTenth()
{
    FakeBytePort port;
    port.m_vendorId = 0x1234;
    transport::SerialSession session;
    session.setPort(&port);
    session.setResetOnConnect(true);
    QSignalSpy connectedSpy(&session, &transport::SerialSession::connected);

    QVERIFY(session.start(QStringLiteral("COM7"), QStringLiteral("115200")));
    QVERIFY(QTest::qWaitFor([&connectedSpy]() { return connectedSpy.count() == 1; }, 900));

    qint64 rtsHighAt = -1;
    qint64 rtsLowAt = -1;
    for (const FakeBytePort::LineMove &move : port.m_moves)
    {
        QVERIFY2(move.isDtr ? !move.high : true, "普通桥复位期间 DTR 必须一直是低");
        if (move.isDtr)
        {
            continue;
        }
        if (move.high && rtsHighAt < 0)
        {
            rtsHighAt = move.atMs;
        }
        if (!move.high && rtsHighAt >= 0 && rtsLowAt < 0)
        {
            rtsLowAt = move.atMs;
        }
    }
    QVERIFY2(rtsHighAt >= 0 && rtsLowAt >= 0, "普通桥要先拉低 EN 再释放");
    QVERIFY(qAbs((rtsLowAt - rtsHighAt) - 100) <= 60);
}

// 掉线后按 1.0 秒重连，重连成功只再发一次「已连接」(serial_page.py:2652-2667、2903-2905)。
void TestSerialSession::reconnectsAfterOneSecondAndAnnouncesOnce()
{
    FakeBytePort port;
    transport::SerialSession session;
    session.setPort(&port);
    QSignalSpy connectedSpy(&session, &transport::SerialSession::connected);
    QSignalSpy disconnectedSpy(&session, &transport::SerialSession::disconnected);
    QVERIFY(session.start(QStringLiteral("COM7"), QStringLiteral("115200")));
    QCOMPARE(connectedSpy.count(), 1);

    port.failOpenCount = 1;
    QElapsedTimer sinceDrop;
    sinceDrop.start();
    port.failRead();
    QCOMPARE(disconnectedSpy.count(), 1);
    QCOMPARE(session.state(), transport::SerialState::WaitingPort);

    QVERIFY(QTest::qWaitFor([&connectedSpy]() { return connectedSpy.count() == 2; }, 1500));
    QVERIFY(sinceDrop.elapsed() >= 900);
    port.feed(QByteArray("still alive\n"));
    QCOMPARE(connectedSpy.count(), 2);
    QCOMPARE(session.state(), transport::SerialState::Open);
}

// 打不开端口时「等待设备上线」只提示一次，但一直在重试 (serial_page.py:2663-2667)。
void TestSerialSession::announcesWaitingOnlyOnce()
{
    FakeBytePort port;
    port.failOpenCount = 100;
    transport::SerialSession session;
    session.setPort(&port);
    QSignalSpy waitingSpy(&session, &transport::SerialSession::waitingForPort);

    QVERIFY(session.start(QStringLiteral("COM7"), QStringLiteral("115200")));
    QVERIFY(QTest::qWaitFor([&port]() { return port.openAttempts >= 3; }, 3000));
    QCOMPARE(waitingSpy.count(), 1);
    QCOMPARE(waitingSpy.at(0).at(0).toString(), QStringLiteral("COM7"));
    QCOMPARE(session.state(), transport::SerialState::WaitingPort);
}

// 打不开端口时「等待设备上线」的提示要把原因带上，方便判断是没插还是被占用 (serial_page.py:2905)。
void TestSerialSession::waitingMessageCarriesOpenFailureReason()
{
    FakeBytePort port;
    port.failOpenCount = 100;
    port.lastErrorText = QStringLiteral("Access denied");
    transport::SerialSession session;
    session.setPort(&port);
    QSignalSpy messageSpy(&session, &transport::SerialSession::message);

    QVERIFY(session.start(QStringLiteral("COM7"), QStringLiteral("115200")));
    QVERIFY(QTest::qWaitFor([&messageSpy]() { return messageSpy.count() >= 1; }, 1000));
    QCOMPARE(messageSpy.last().at(0).toString(),
             QStringLiteral("… 等待设备 COM7 上线 (插入/上电即自动连接): Access denied"));
}

// 停止后不再继续重试。
void TestSerialSession::stopCancelsPendingReconnect()
{
    FakeBytePort port;
    port.failOpenCount = 100;
    transport::SerialSession session;
    session.setPort(&port);

    QVERIFY(session.start(QStringLiteral("COM7"), QStringLiteral("115200")));
    QTest::qWait(150);
    session.stop();
    const int attemptsAtStop = port.openAttempts;
    QTest::qWait(1400);
    QCOMPARE(port.openAttempts, attemptsAtStop);
    QCOMPARE(session.state(), transport::SerialState::Closed);
}

QTEST_GUILESS_MAIN(TestSerialSession)
#include "test_serial_session.moc"
