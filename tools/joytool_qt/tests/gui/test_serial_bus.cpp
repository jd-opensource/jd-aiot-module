#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QMutex>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtTest>

#include <thread>
#include <atomic>

#include "pages/serial/SerialBus.h"
#include "protocol/at.h"
#include "transport/byte_port.h"

/*
 * SerialBus 单测：用假 BytePort 驱动真实会话与真实工作线程，不碰硬件。
 * 用例覆盖：起监视开端口、文本行进日志缓冲、写到端口并记 PC-TX 行、断开回未连接、
 *           AT 请求匹配/超时/取消/接收方销毁、同步请求、日志文件行格式。
 * 依赖 joytool_ui（SerialBus 在 ui/pages/serial）；故本用例放在 tests/gui/ 下随界面库一起链。
 */
namespace
{
/* 假串口：全部读写都加锁，因为会话在工作线程读写、用例在测试线程喂字节。 */
class FakeBytePort : public transport::BytePort
{
public:
    explicit FakeBytePort(QObject *parent = nullptr)
        : transport::BytePort(parent)
    {
    }

    bool openPort(const QString &portName, int baudRate) override
    {
        QMutexLocker locker(&m_lock);
        ++m_openAttempts;
        m_lastPortName = portName;
        m_lastBaudRate = baudRate;
        m_open = true;
        return true;
    }

    void closePort() override
    {
        QMutexLocker locker(&m_lock);
        ++m_closeCount;
        m_open = false;
    }

    bool isOpen() const override
    {
        QMutexLocker locker(&m_lock);
        return m_open;
    }

    qint64 writeBytes(const QByteArray &bytes) override
    {
        QMutexLocker locker(&m_lock);
        m_written += bytes;
        return bytes.size();
    }

    void setDtr(bool high) override
    {
        Q_UNUSED(high);
    }

    void setRts(bool high) override
    {
        Q_UNUSED(high);
    }

    int bytesAvailable() const override
    {
        QMutexLocker locker(&m_lock);
        return m_pending.size();
    }

    QByteArray readBytes(int maxBytes) override
    {
        QMutexLocker locker(&m_lock);
        const QByteArray out = m_pending.left(maxBytes);
        m_pending.remove(0, out.size());
        return out;
    }

    quint16 vendorId() const override
    {
        return 0x303A;
    }

    int readTimeoutMs() const override
    {
        return transport::kSerialReadTimeoutMs;
    }

    /* 喂一段设备字节并通知会话可读。参数：bytes 设备输出。返回：无。 */
    void feed(const QByteArray &bytes)
    {
        {
            QMutexLocker locker(&m_lock);
            m_pending += bytes;
        }
        emit readyRead();
    }

    /* 打开次数。参数：无。返回：调用过多少次 openPort。 */
    int openAttempts() const
    {
        QMutexLocker locker(&m_lock);
        return m_openAttempts;
    }

    /* 端口当前是否开着。参数：无。返回：布尔。 */
    bool portOpen() const
    {
        return isOpen();
    }

    /* 会话写出的全部字节。参数：无。返回：字节串副本。 */
    QByteArray written() const
    {
        QMutexLocker locker(&m_lock);
        return m_written;
    }

    /* 最后一次打开的端口名。参数：无。返回：端口名。 */
    QString lastPortName() const
    {
        QMutexLocker locker(&m_lock);
        return m_lastPortName;
    }

    /* 最后一次打开的波特率。参数：无。返回：波特率。 */
    int lastBaudRate() const
    {
        QMutexLocker locker(&m_lock);
        return m_lastBaudRate;
    }

private:
    mutable QMutex m_lock;      /* 保护下面全部字段：读写跨两个线程 */
    QByteArray m_pending;       /* 还没被会话读走的字节 */
    QByteArray m_written;       /* 会话写出的字节 */
    QString m_lastPortName;     /* 最后一次打开的端口名 */
    int m_lastBaudRate = 0;     /* 最后一次打开的波特率 */
    int m_openAttempts = 0;     /* 打开次数 */
    int m_closeCount = 0;       /* 关闭次数 */
    bool m_open = false;        /* 端口是否打开 */
};

/* 日志缓冲里是否已经有这一行。参数：buffer 缓冲，text 行文本。返回：命中为真。
   缓冲的 append 先进待取队列，要等视图调 takeVisibleBatch 才落进存储，这里替视图搬一次。 */
bool hasLine(joytool::LogBuffer *buffer, const QString &text)
{
    buffer->takeVisibleBatch();
    for (int index = 0; index < buffer->totalCount(); ++index)
    {
        if (buffer->lineAt(index).text == text)
        {
            return true;
        }
    }
    return false;
}
}

class TestSerialBus : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void startMonitorOpensPort();
    void textLineGoesIntoLogBuffer();
    void stopMonitorReturnsToClosed();
    void writeAtSendsFrameAndLogsTxLine();
    void sendAtRequestMatchesReplyAid();
    void sendAtRequestTimesOutOnce();
    void cancelRequestFiresHandlerOnce();
    void destroyedContextDropsCallback();
    void sendAtAndWaitUnblocksOnReply();
    void logFileWritesTimestampedLines();
};

void TestSerialBus::initTestCase()
{
    qRegisterMetaType<transport::SerialState>("transport::SerialState");
    qRegisterMetaType<protocol::AtFrame>("protocol::AtFrame");
    qRegisterMetaType<protocol::CiasFrame>("protocol::CiasFrame");
}

/*
 * 起监视：假端口被打开、总线进入已打开状态 (serial_page.py:2520-2537)。
 * 参数：无。返回：无；断言失败由 QVERIFY 报出。
 */
void TestSerialBus::startMonitorOpensPort()
{
    FakeBytePort port;
    pages::SerialBus bus;
    bus.setPortOverride(&port);

    QVERIFY(bus.startMonitor(QStringLiteral("COM7"), QStringLiteral("115200"), false));
    QVERIFY(QTest::qWaitFor([&bus]() { return bus.isOpen(); }, 2000));
    QVERIFY(bus.isMonitoring());
    QCOMPARE(port.openAttempts(), 1);
    QCOMPARE(port.lastPortName(), QStringLiteral("COM7"));
    QCOMPARE(port.lastBaudRate(), 115200);
    QCOMPARE(bus.portName(), QStringLiteral("COM7"));
    QCOMPARE(bus.baudRate(), 115200);
}

/*
 * 设备文本行按等级进日志缓冲 (serial_page.py:2882-2890)。
 * 参数：无。返回：无。
 */
void TestSerialBus::textLineGoesIntoLogBuffer()
{
    FakeBytePort port;
    pages::SerialBus bus;
    bus.setPortOverride(&port);
    QVERIFY(bus.startMonitor(QStringLiteral("COM7"), QStringLiteral("115200"), false));
    QVERIFY(QTest::qWaitFor([&bus]() { return bus.isOpen(); }, 2000));

    port.feed(QByteArray("I (123) boot ok\r\n"));
    QVERIFY(QTest::qWaitFor([&bus]() { return hasLine(bus.logBuffer(), QStringLiteral("I (123) boot ok")); },
                            2000));
    for (int index = 0; index < bus.logBuffer()->totalCount(); ++index)
    {
        const joytool::LogLine line = bus.logBuffer()->lineAt(index);
        if (line.text == QStringLiteral("I (123) boot ok"))
        {
            QCOMPARE(line.level, joytool::LogLevel::Info);
        }
    }
}

/*
 * 断开：回未连接、关端口、日志出现停止行、日志文件句柄释放 (serial_page.py:2539-2557)。
 * 参数：无。返回：无。
 */
void TestSerialBus::stopMonitorReturnsToClosed()
{
    FakeBytePort port;
    pages::SerialBus bus;
    bus.setPortOverride(&port);
    QVERIFY(bus.startMonitor(QStringLiteral("COM7"), QStringLiteral("115200"), false));
    QVERIFY(QTest::qWaitFor([&bus]() { return bus.isOpen(); }, 2000));
    QVERIFY(!bus.logFilePath().isEmpty());

    bus.stopMonitor();
    QVERIFY(!bus.isMonitoring());
    QVERIFY(!bus.isOpen());
    QVERIFY(!port.portOpen());
    QVERIFY(bus.logFilePath().isEmpty());
    QVERIFY(hasLine(bus.logBuffer(), QStringLiteral("=== 已停止监视 ===")));
}

/*
 * 写一帧 AT：字节真的进了端口，日志出现 PC-TX 行 (serial_page.py:3290)。
 * 参数：无。返回：无。
 */
void TestSerialBus::writeAtSendsFrameAndLogsTxLine()
{
    FakeBytePort port;
    pages::SerialBus bus;
    bus.setPortOverride(&port);
    QVERIFY(bus.startMonitor(QStringLiteral("COM7"), QStringLiteral("115200"), false));
    QVERIFY(QTest::qWaitFor([&bus]() { return bus.isOpen(); }, 2000));

    const QByteArray frame = protocol::buildAtFrame(0x0401);
    QVERIFY(bus.writeAt(0x0401));
    QCOMPARE(port.written(), frame);
    const QString expected = QStringLiteral("PC-TX> ") + QString::fromLatin1(frame.toHex(' ')).toUpper();
    QVERIFY2(hasLine(bus.logBuffer(), expected), qPrintable(expected));
}

/*
 * 回包命令字等于请求命令字或 0x8000 时回调成功 (FB-022 的应答匹配语义)。
 * 参数：无。返回：无。
 */
void TestSerialBus::sendAtRequestMatchesReplyAid()
{
    FakeBytePort port;
    pages::SerialBus bus;
    bus.setPortOverride(&port);
    QVERIFY(bus.startMonitor(QStringLiteral("COM7"), QStringLiteral("115200"), false));
    QVERIFY(QTest::qWaitFor([&bus]() { return bus.isOpen(); }, 2000));

    int calls = 0;
    bool okFlag = false;
    QByteArray payload;
    const quint64 requestId = bus.sendAtRequest(
        0x0401, QByteArray(), 1000, this,
        [&calls, &okFlag, &payload](bool ok, const protocol::AtFrame &frame)
        {
            ++calls;
            okFlag = ok;
            payload = frame.payload;
        });
    QVERIFY(requestId != 0);
    port.feed(protocol::buildAtFrame(0x8401, QByteArray("\x32", 1)));
    QVERIFY(QTest::qWaitFor([&calls]() { return calls > 0; }, 2000));
    QCOMPARE(calls, 1);
    QVERIFY(okFlag);
    QCOMPARE(payload, QByteArray("\x32", 1));
}

/*
 * 没有回包时超时回调 ok=false，且只回调一次。
 * 参数：无。返回：无。
 */
void TestSerialBus::sendAtRequestTimesOutOnce()
{
    FakeBytePort port;
    pages::SerialBus bus;
    bus.setPortOverride(&port);
    QVERIFY(bus.startMonitor(QStringLiteral("COM7"), QStringLiteral("115200"), false));
    QVERIFY(QTest::qWaitFor([&bus]() { return bus.isOpen(); }, 2000));

    int calls = 0;
    bool okFlag = true;
    bus.sendAtRequest(0x0F03, QByteArray(), 100, this,
                      [&calls, &okFlag](bool ok, const protocol::AtFrame &)
                      {
                          ++calls;
                          okFlag = ok;
                      });
    QVERIFY(QTest::qWaitFor([&calls]() { return calls > 0; }, 2000));
    QCOMPARE(calls, 1);
    QVERIFY(!okFlag);
    QTest::qWait(200);
    QCOMPARE(calls, 1);
}

/*
 * 取消请求：立刻回调 ok=false，之后的回包不再触发第二次。
 * 参数：无。返回：无。
 */
void TestSerialBus::cancelRequestFiresHandlerOnce()
{
    FakeBytePort port;
    pages::SerialBus bus;
    bus.setPortOverride(&port);
    QVERIFY(bus.startMonitor(QStringLiteral("COM7"), QStringLiteral("115200"), false));
    QVERIFY(QTest::qWaitFor([&bus]() { return bus.isOpen(); }, 2000));

    int calls = 0;
    bool okFlag = true;
    const quint64 requestId = bus.sendAtRequest(
        0x0F03, QByteArray(), 5000, this,
        [&calls, &okFlag](bool ok, const protocol::AtFrame &)
        {
            ++calls;
            okFlag = ok;
        });
    QVERIFY(requestId != 0);
    bus.cancelRequest(requestId);
    QCOMPARE(calls, 1);
    QVERIFY(!okFlag);

    port.feed(protocol::buildAtFrame(0x8F03));
    QTest::qWait(200);
    QCOMPARE(calls, 1);
}

/*
 * 接收方对象已销毁时丢弃回调，不许碰已析构的对象。
 * 参数：无。返回：无。
 */
void TestSerialBus::destroyedContextDropsCallback()
{
    FakeBytePort port;
    pages::SerialBus bus;
    bus.setPortOverride(&port);
    QVERIFY(bus.startMonitor(QStringLiteral("COM7"), QStringLiteral("115200"), false));
    QVERIFY(QTest::qWaitFor([&bus]() { return bus.isOpen(); }, 2000));

    int calls = 0;
    QObject *context = new QObject;
    bus.sendAtRequest(0x0F03, QByteArray(), 5000, context,
                      [&calls](bool, const protocol::AtFrame &)
                      {
                          ++calls;
                      });
    delete context;
    port.feed(protocol::buildAtFrame(0x8F03));
    QTest::qWait(300);
    QCOMPARE(calls, 0);
}

/*
 * 子线程同步请求：回包到达后解除阻塞并带回帧。
 * 参数：无。返回：无。
 */
void TestSerialBus::sendAtAndWaitUnblocksOnReply()
{
    FakeBytePort port;
    pages::SerialBus bus;
    bus.setPortOverride(&port);
    QVERIFY(bus.startMonitor(QStringLiteral("COM7"), QStringLiteral("115200"), false));
    QVERIFY(QTest::qWaitFor([&bus]() { return bus.isOpen(); }, 2000));

    bool okFlag = false;
    protocol::AtFrame reply;
    std::atomic<bool> done{false};
    std::thread waiter([&bus, &okFlag, &reply, &done]()
    {
        okFlag = bus.sendAtAndWait(0x0F03, QByteArray(), 2000, &reply);
        done = true;
    });
    /* 等请求帧真的写到端口：写没写出去要先确认，否则喂回包也没人接。 */
    const QByteArray requestFrame = protocol::buildAtFrame(0x0F03);
    QElapsedTimer clock;
    clock.start();
    bool sent = false;
    while (!sent && clock.elapsed() < 2000)
    {
        sent = port.written().contains(requestFrame);
        if (!sent)
        {
            QTest::qWait(10);
        }
    }
    const QByteArray frame = protocol::buildAtFrame(0x8F03, QByteArray("\x01", 1));
    port.feed(frame);
    /* 回包是在界面线程里匹配的：这里边等边转事件循环，不能干等线程结束。 */
    clock.restart();
    while (!done.load() && clock.elapsed() < 3000)
    {
        QTest::qWait(10);
    }
    waiter.join();
    QVERIFY2(sent, "同步请求没有把请求帧写出去");
    QVERIFY(okFlag);
    QCOMPARE(reply.commandId, static_cast<quint16>(0x8F03));
    QCOMPARE(reply.payload, QByteArray("\x01", 1));
}

/*
 * 日志文件行格式：设备行「[时间] 文本」，工具提示「[时间] >>> 文本」(serial_page.py:2759-2760、2910-2911)。
 * 参数：无。返回：无。
 */
void TestSerialBus::logFileWritesTimestampedLines()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("serial-test.log"));

    pages::SerialBus bus;
    QVERIFY(bus.openLogFile(path));
    QCOMPARE(bus.logFilePath(), path);
    bus.log(joytool::LogLevel::Info, QStringLiteral("hello"));
    bus.log(joytool::LogLevel::Monitor, QStringLiteral("hint"));
    bus.closeLogFile();
    QVERIFY(bus.logFilePath().isEmpty());

    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QStringList lines = QString::fromUtf8(file.readAll()).split(QLatin1Char('\n'));
    QVERIFY(lines.size() >= 3);
    const QRegularExpression deviceLine(QStringLiteral("^\\[\\d{2}:\\d{2}:\\d{2}\\.\\d{3}\\] hello$"));
    const QRegularExpression monitorLine(
        QStringLiteral("^\\[\\d{2}:\\d{2}:\\d{2}\\.\\d{3}\\] >>> hint$"));
    QVERIFY2(deviceLine.match(lines.at(0)).hasMatch(), qPrintable(lines.at(0)));
    QVERIFY2(monitorLine.match(lines.at(1)).hasMatch(), qPrintable(lines.at(1)));
}

QTEST_GUILESS_MAIN(TestSerialBus)
#include "test_serial_bus.moc"
