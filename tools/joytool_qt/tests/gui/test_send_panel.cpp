#include <QCheckBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QLineEdit>
#include <QMutex>
#include <QMutexLocker>
#include <QPushButton>
#include <QVBoxLayout>
#include <QtTest>

#include <atomic>

#include "model/command_table.h"
#include "model/log_buffer.h"
#include "model/paths.h"
#include "pages/serial/CommandTablePanel.h"
#include "pages/serial/SendPanel.h"
#include "pages/serial/SerialBus.h"
#include "transport/byte_port.h"

/*
 * 发送面板单测（offscreen，不碰硬件）：HEX/文本解析、单次发送与 PC-TX 行、回车发送、
 * 未连接提示、循环发送的行间延时与停止、以及按需导出的界面截图。
 * 基线：FB-123、FB-125..FB-130、FB-132..FB-138。
 */
namespace
{
/* 假串口：只关心打开状态与写出的字节（发送面板只写不读）。 */
class FakeBytePort : public transport::BytePort
{
public:
    explicit FakeBytePort(QObject *parent = nullptr)
        : transport::BytePort(parent)
    {
    }

    bool openPort(const QString &portName, int baudRate) override
    {
        Q_UNUSED(portName);
        Q_UNUSED(baudRate);
        m_open = true;
        return true;
    }

    void closePort() override
    {
        m_open = false;
    }

    bool isOpen() const override
    {
        return m_open.load();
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
        return 0;
    }

    QByteArray readBytes(int maxBytes) override
    {
        Q_UNUSED(maxBytes);
        return QByteArray();
    }

    quint16 vendorId() const override
    {
        return 0x303A;
    }

    int readTimeoutMs() const override
    {
        return transport::kSerialReadTimeoutMs;
    }

    /* 会话写出的全部字节。参数：无。返回：字节串副本。 */
    QByteArray written() const
    {
        QMutexLocker locker(&m_lock);
        return m_written;
    }

private:
    mutable QMutex m_lock;         /* 保护 m_written：测试线程写断言、会话线程追加 */
    QByteArray m_written;          /* 会话写出的字节 */
    std::atomic<bool> m_open{false};  /* 端口是否打开，两个线程都会读 */
};

/* 记一条命令。参数：table 表，data 数据，hex 是否十六进制，delayMs 循环延时，loop 是否循环。 */
void appendCommand(CommandTable *table, const QString &data, bool hex, int delayMs, bool loop)
{
    CommandRow row;
    row.label = data;
    row.hex = hex;
    row.data = data;
    row.delayMs = delayMs;
    row.loop = loop;
    table->appendRow(row);
}

/* 日志缓冲里是否已经有这一行。参数：buffer 缓冲，text 行文本。返回：命中为真。 */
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

/* 起一次监视并把端口换成假口。参数：bus 总线，port 假口。返回：true 表示端口已打开。 */
bool startMonitor(pages::SerialBus *bus, FakeBytePort *port)
{
    bus->setPortOverride(port);
    if (!bus->startMonitor(QStringLiteral("COM7"), QStringLiteral("115200"), false))
    {
        return false;
    }
    return QTest::qWaitFor([bus]() { return bus->isOpen(); }, 2000);
}
}

class TestSendPanel : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void parseRejectsBadHex();
    void parseTextAppendsCrlfOnly();
    void sendGuardsLogAndSkipPort();
    void freeSendHexWritesBytesAndTxLine();
    void freeSendTextEchoesRawText();
    void freeSendCrlfAppendsBytes();
    void freeSendOnEnter();
    void freeSendWithoutConnectionLogsHint();
    void loopSendsRowsInOrderAndStops();
    void loopWithoutCheckedRowsStopsWithHint();
    void capturePanelScreenshot();
};

void TestSendPanel::initTestCase()
{
    qRegisterMetaType<transport::SerialState>("transport::SerialState");
    qRegisterMetaType<protocol::AtFrame>("protocol::AtFrame");
}

/*
 * HEX 解析的三类错误 (FB-125)。参数：无。返回：无。
 */
void TestSendPanel::parseRejectsBadHex()
{
    QByteArray bytes;
    QString error;

    QVERIFY(!pages::parseSendData(QStringLiteral("   "), true, false, &bytes, &error));
    QCOMPARE(error, QStringLiteral("空数据"));

    QVERIFY(!pages::parseSendData(QStringLiteral("1 23"), true, false, &bytes, &error));
    QCOMPARE(error, QStringLiteral("HEX 位数为奇数"));

    QVERIFY(!pages::parseSendData(QStringLiteral("41 ZZ"), true, false, &bytes, &error));
    QCOMPARE(error, QStringLiteral("HEX 含非法字符"));

    QVERIFY(pages::parseSendData(QStringLiteral("41,54"), true, false, &bytes, &error));
    QCOMPARE(bytes, QByteArray("\x41\x54", 2));
}

/*
 * 发不出去的三种情况只提示不写串口：未连接、解析失败、循环未连接 (FB-125、FB-126、FB-136)。
 * 参数：无。返回：无。
 */
void TestSendPanel::sendGuardsLogAndSkipPort()
{
    FakeBytePort port;
    pages::SerialBus bus;
    CommandTable table;
    pages::SendPanel panel(&bus, &table);
    QLineEdit *edit = panel.findChild<QLineEdit *>(QStringLiteral("freeSendEdit"));
    QPushButton *send = panel.findChild<QPushButton *>(QStringLiteral("freeSendButton"));

    edit->setText(QStringLiteral("1 23"));
    send->click();
    QVERIFY(port.written().isEmpty());
    QVERIFY(hasLine(bus.logBuffer(), QStringLiteral("!! 未连接, 无法发送")));

    panel.findChild<QPushButton *>(QStringLiteral("loopSendButton"))->click();
    QVERIFY(!panel.isLoopRunning());
    QVERIFY(hasLine(bus.logBuffer(), QStringLiteral("!! 未连接, 无法循环发送")));

    /* 连上以后解析失败仍然不发，日志里带原因与原始输入 (serial_page.py:3282-3284)。 */
    QVERIFY(startMonitor(&bus, &port));
    send->click();
    QVERIFY(port.written().isEmpty());
    QVERIFY(hasLine(bus.logBuffer(),
                    QStringLiteral("!! 数据解析失败: HEX 位数为奇数  [1 23]")));
}

/*
 * 文本模式只有勾了「加\r\n」才追加 (FB-129)。参数：无。返回：无。
 */
void TestSendPanel::parseTextAppendsCrlfOnly()
{
    QByteArray bytes;
    QString error;
    QVERIFY(pages::parseSendData(QStringLiteral("AT"), false, false, &bytes, &error));
    QCOMPARE(bytes, QByteArray("AT"));
    QVERIFY(pages::parseSendData(QStringLiteral("AT"), false, true, &bytes, &error));
    QCOMPARE(bytes, QByteArray("AT\r\n"));
}

/*
 * 自由发送 HEX：字节进串口，日志是「PC-TX> 41 54」(FB-126、FB-127)。参数：无。返回：无。
 */
void TestSendPanel::freeSendHexWritesBytesAndTxLine()
{
    FakeBytePort port;
    pages::SerialBus bus;
    QVERIFY(startMonitor(&bus, &port));

    CommandTable table;
    pages::SendPanel panel(&bus, &table);
    QLineEdit *edit = panel.findChild<QLineEdit *>(QStringLiteral("freeSendEdit"));
    QPushButton *send = panel.findChild<QPushButton *>(QStringLiteral("freeSendButton"));
    QVERIFY(edit != nullptr && send != nullptr);
    QVERIFY(panel.findChild<QCheckBox *>(QStringLiteral("freeSendHexCheck"))->isChecked());
    QVERIFY(!panel.findChild<QCheckBox *>(QStringLiteral("freeSendCrlfCheck"))->isChecked());

    edit->setText(QStringLiteral("41 54"));
    send->click();
    QCOMPARE(port.written(), QByteArray("\x41\x54", 2));
    QVERIFY(hasLine(bus.logBuffer(), QStringLiteral("PC-TX> 41 54")));
}

/*
 * 文本模式：日志回显原文而不是十六进制 (FB-126)。参数：无。返回：无。
 */
void TestSendPanel::freeSendTextEchoesRawText()
{
    FakeBytePort port;
    pages::SerialBus bus;
    QVERIFY(startMonitor(&bus, &port));

    CommandTable table;
    pages::SendPanel panel(&bus, &table);
    panel.findChild<QCheckBox *>(QStringLiteral("freeSendHexCheck"))->setChecked(false);
    QLineEdit *edit = panel.findChild<QLineEdit *>(QStringLiteral("freeSendEdit"));
    edit->setText(QStringLiteral("boot"));
    panel.findChild<QPushButton *>(QStringLiteral("freeSendButton"))->click();

    QCOMPARE(port.written(), QByteArray("boot"));
    QVERIFY(hasLine(bus.logBuffer(), QStringLiteral("PC-TX> boot")));

    /* 取消 HEX 后同样的「41」按文本发两个字节 0x34 0x31 (FB-130)。 */
    edit->setText(QStringLiteral("41"));
    panel.findChild<QPushButton *>(QStringLiteral("freeSendButton"))->click();
    QCOMPARE(port.written(), QByteArray("boot41"));
}

/*
 * 勾「加\r\n」后文本发送末尾多两个字节 (FB-129)。参数：无。返回：无。
 */
void TestSendPanel::freeSendCrlfAppendsBytes()
{
    FakeBytePort port;
    pages::SerialBus bus;
    QVERIFY(startMonitor(&bus, &port));

    CommandTable table;
    pages::SendPanel panel(&bus, &table);
    panel.findChild<QCheckBox *>(QStringLiteral("freeSendHexCheck"))->setChecked(false);
    panel.findChild<QCheckBox *>(QStringLiteral("freeSendCrlfCheck"))->setChecked(true);
    panel.findChild<QLineEdit *>(QStringLiteral("freeSendEdit"))->setText(QStringLiteral("AT"));
    panel.findChild<QPushButton *>(QStringLiteral("freeSendButton"))->click();

    QCOMPARE(port.written(), QByteArray("AT\r\n"));
    QVERIFY(hasLine(bus.logBuffer(), QStringLiteral("PC-TX> AT")));
}

/*
 * 输入框回车等同点「发送」(FB-128)。参数：无。返回：无。
 */
void TestSendPanel::freeSendOnEnter()
{
    FakeBytePort port;
    pages::SerialBus bus;
    QVERIFY(startMonitor(&bus, &port));

    CommandTable table;
    pages::SendPanel panel(&bus, &table);
    panel.show();
    QLineEdit *edit = panel.findChild<QLineEdit *>(QStringLiteral("freeSendEdit"));
    edit->setText(QStringLiteral("42"));
    edit->setFocus();
    QTest::keyClick(edit, Qt::Key_Return);

    QCOMPARE(port.written(), QByteArray("\x42", 1));
    panel.hide();
}

/*
 * 未连接时只提示不发 (FB-126)。参数：无。返回：无。
 */
void TestSendPanel::freeSendWithoutConnectionLogsHint()
{
    FakeBytePort port;
    pages::SerialBus bus;
    CommandTable table;
    pages::SendPanel panel(&bus, &table);
    panel.findChild<QLineEdit *>(QStringLiteral("freeSendEdit"))->setText(QStringLiteral("41"));
    panel.findChild<QPushButton *>(QStringLiteral("freeSendButton"))->click();

    QVERIFY(port.written().isEmpty());
    QVERIFY(hasLine(bus.logBuffer(), QStringLiteral("!! 未连接, 无法发送")));
}

/*
 * 循环发送：按表顺序逐行发、行间至少等该行延时，点停止后按钮复位 (FB-132、FB-137)。
 * 参数：无。返回：无。
 */
void TestSendPanel::loopSendsRowsInOrderAndStops()
{
    FakeBytePort port;
    pages::SerialBus bus;
    QVERIFY(startMonitor(&bus, &port));

    CommandTable table;
    appendCommand(&table, QStringLiteral("41"), true, 80, true);
    appendCommand(&table, QStringLiteral("42"), true, 80, true);
    pages::SendPanel panel(&bus, &table);
    QPushButton *loopButton = panel.findChild<QPushButton *>(QStringLiteral("loopSendButton"));
    QVERIFY(loopButton != nullptr);
    QCOMPARE(loopButton->text(), QStringLiteral("循环发送"));

    loopButton->click();
    QCOMPARE(loopButton->text(), QStringLiteral("停止循环"));
    QVERIFY(panel.isLoopRunning());

    QElapsedTimer clock;
    clock.start();
    qint64 firstAt = -1;
    qint64 secondAt = -1;
    while (clock.elapsed() < 3000 && (firstAt < 0 || secondAt < 0))
    {
        if (firstAt < 0 && hasLine(bus.logBuffer(), QStringLiteral("PC-TX> 41")))
        {
            firstAt = clock.elapsed();
        }
        if (secondAt < 0 && hasLine(bus.logBuffer(), QStringLiteral("PC-TX> 42")))
        {
            secondAt = clock.elapsed();
        }
        QTest::qWait(5);
    }
    QVERIFY2(firstAt >= 0 && secondAt >= 0, "循环没有把两行都发出去");
    QVERIFY2(secondAt - firstAt >= 60, "行间延时不足 80ms 的下限");

    loopButton->click();
    QVERIFY(!panel.isLoopRunning());
    QCOMPARE(loopButton->text(), QStringLiteral("循环发送"));
    QVERIFY(hasLine(bus.logBuffer(), QStringLiteral("=== 循环发送已停止 ===")));
}

/*
 * 没有勾选循环行时启动即停并提示 (FB-138)。参数：无。返回：无。
 */
void TestSendPanel::loopWithoutCheckedRowsStopsWithHint()
{
    FakeBytePort port;
    pages::SerialBus bus;
    QVERIFY(startMonitor(&bus, &port));

    CommandTable table;
    appendCommand(&table, QStringLiteral("41"), true, 100, false);
    pages::SendPanel panel(&bus, &table);
    QPushButton *loopButton = panel.findChild<QPushButton *>(QStringLiteral("loopSendButton"));
    loopButton->click();

    QVERIFY(!panel.isLoopRunning());
    QCOMPARE(loopButton->text(), QStringLiteral("循环发送"));
    QVERIFY(hasLine(bus.logBuffer(), QStringLiteral("!! 无勾选'循环'的命令, 已停止")));
    QVERIFY(port.written().isEmpty());
}

/*
 * 按需导出截图：设置了 JOYTOOL_SHOT_DIR 时把发送面板 + 命令表渲染成 png（离线取证用）。
 * 参数：无。返回：无；没设环境变量就跳过。
 */
void TestSendPanel::capturePanelScreenshot()
{
    const QString dir = qEnvironmentVariable("JOYTOOL_SHOT_DIR");
    if (dir.isEmpty())
    {
        QSKIP("未设置 JOYTOOL_SHOT_DIR，跳过截图取证");
    }
    QDir().mkpath(dir);

    FakeBytePort port;
    pages::SerialBus bus;
    CommandTable table;
    const QString path = QDir(dir).filePath(QStringLiteral("commands.json"));
    QString error;
    table.seedFromTemplate(paths::resourcePath(QStringLiteral("commands.json")), path, &error);
    table.load(path, &error);

    QWidget window;
    QVBoxLayout *layout = new QVBoxLayout(&window);
    pages::SendPanel panel(&bus, &table, &window);
    pages::CommandTablePanel commandPanel(&bus, &table, &window);
    layout->addWidget(&panel);
    layout->addWidget(&commandPanel, 1);
    window.resize(900, 640);
    window.show();
    QTest::qWait(300);
    QVERIFY2(window.grab().save(QDir(dir).filePath(QStringLiteral("panels-send.png"))),
             "发送区截图保存失败");
    window.hide();
}

QTEST_MAIN(TestSendPanel)
#include "test_send_panel.moc"
