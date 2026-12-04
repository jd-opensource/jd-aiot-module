#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QMutex>
#include <QMutexLocker>
#include <QPushButton>
#include <QTableWidget>
#include <QtTest>

#include <atomic>

#include "model/command_table.h"
#include "model/log_buffer.h"
#include "model/paths.h"
#include "pages/serial/CommandTablePanel.h"
#include "pages/serial/ConnectionBar.h"
#include "pages/serial/DebugPanel.h"
#include "pages/serial/LogView.h"
#include "pages/serial/SendPanel.h"
#include "pages/serial/SerialBus.h"
#include "pages/serial/SerialPage.h"
#include "protocol/at.h"
#include "transport/byte_port.h"

/*
 * 监视页界面单测（offscreen 平台，不弹窗）：
 * 断言连接条控件与三态文案、三个工具按钮文字、日志文件占位文案、日志视图信号落到 LogBuffer，
 * 以及发送面板与标签栏的循环联动（FB-124、FB-133）和命令表改动后 DEV-RX 名称即时生效。
 * 基线：FB-004、FB-005、FB-006、FB-008、FB-009、FB-013、FB-124、FB-133、FB-283、FB-284。
 */
namespace
{
/* 假串口：只关心打开状态与写出的字节，界面用例不接硬件。 */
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

    /* 会话写出的全部字节。参数：无。返回：字节串副本。 */
    QByteArray written() const
    {
        QMutexLocker locker(&m_lock);
        return m_written;
    }

private:
    mutable QMutex m_lock;            /* 保护 m_written 与 m_pending */
    QByteArray m_written;             /* 会话写出的字节 */
    QByteArray m_pending;             /* 还没被会话读走的字节 */
    std::atomic<bool> m_open{false};  /* 端口是否打开 */
};

/* 程序目录必须有一份 commands.json：没有就从仓库里的模板播种一份（应用首次启动也会这么做）。 */
void ensureCommandTable()
{
    const QString appPath = QDir(paths::appDir()).filePath(QStringLiteral("commands.json"));
    if (QFileInfo::exists(appPath))
    {
        return;
    }
    const QString repoPath = QDir(QCoreApplication::applicationDirPath())
                                 .absoluteFilePath(QStringLiteral("../../resources/commands.json"));
    CommandTable seeder;
    QString error;
    seeder.seedFromTemplate(repoPath, appPath, &error);
    QFile::setPermissions(appPath, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser
                                       | QFile::WriteUser | QFile::ReadGroup | QFile::ReadOther);
}

/* 记日志缓冲里是否已经有含这段文本的行。参数：buffer 缓冲，text 片段。返回：命中为真。 */
bool hasLineContaining(joytool::LogBuffer *buffer, const QString &text)
{
    buffer->takeVisibleBatch();
    for (int index = 0; index < buffer->totalCount(); ++index)
    {
        if (buffer->lineAt(index).text.contains(text))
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

class TestSerialPageCore : public QObject
{
    Q_OBJECT

private slots:
    void connectionBarHasPortAndBaudControls();
    void connectionStatusStartsDisconnected();
    void connectWithoutPortKeepsMonitorOff();
    void toolButtonsMatchBaselineLabels();
    void logFileFieldShowsPlaceholder();
    void logViewSignalsReachLogBuffer();
    void hideSendPanelBlockedWhileLooping();
    void stopLoopButtonFollowsLoopState();
    void devRxNameFollowsCommandTableEdit();
    void statusBarFollowsBusAndLogFile();
    void captureStatusBarScreenshot();
    void captureLoopScreenshots();
};

/*
 * 端口下拉只读、波特率五项可编辑且默认 115200 (FB-004、FB-005)。
 * 参数：无。返回：无。
 */
void TestSerialPageCore::connectionBarHasPortAndBaudControls()
{
    pages::SerialPage page;

    QComboBox *portBox = page.findChild<QComboBox *>(QStringLiteral("portComboBox"));
    QVERIFY(portBox != nullptr);
    QVERIFY2(!portBox->isEditable(), "端口下拉必须只读");
    QCOMPARE(portBox->count(), pages::listSerialPorts().size());

    QComboBox *baudBox = page.findChild<QComboBox *>(QStringLiteral("baudComboBox"));
    QVERIFY(baudBox != nullptr);
    QVERIFY2(baudBox->isEditable(), "波特率允许手输");
    QCOMPARE(baudBox->count(), 5);
    QCOMPARE(baudBox->itemText(0), QStringLiteral("115200"));
    QCOMPARE(baudBox->itemText(4), QStringLiteral("921600"));
    QCOMPARE(baudBox->currentText(), QStringLiteral("115200"));
}

/*
 * 初始态：按钮「连接」、复位开关未勾、右侧标签「未连接」(FB-006、FB-008、FB-013)。
 * 参数：无。返回：无。
 */
void TestSerialPageCore::connectionStatusStartsDisconnected()
{
    pages::SerialPage page;

    QPushButton *connectButton = page.findChild<QPushButton *>(QStringLiteral("connectButton"));
    QVERIFY(connectButton != nullptr);
    QCOMPARE(connectButton->text(), QStringLiteral("连接"));

    QCheckBox *resetCheck = page.findChild<QCheckBox *>(QStringLiteral("resetOnConnectCheck"));
    QVERIFY(resetCheck != nullptr);
    QVERIFY2(!resetCheck->isChecked(), "默认连接不复位设备");

    QLabel *statusLabel = page.findChild<QLabel *>(QStringLiteral("connectionStatusLabel"));
    QVERIFY(statusLabel != nullptr);
    QCOMPARE(statusLabel->text(), QStringLiteral("未连接"));
}

/*
 * 端口为空时点连接：不启动监视、按钮文案不变、状态标签提示未选端口 (FB-009)。
 * 参数：无。返回：无。
 */
void TestSerialPageCore::connectWithoutPortKeepsMonitorOff()
{
    pages::SerialPage page;

    QComboBox *portBox = page.findChild<QComboBox *>(QStringLiteral("portComboBox"));
    QVERIFY(portBox != nullptr);
    portBox->setCurrentIndex(-1);
    QVERIFY(portBox->currentText().isEmpty());

    QPushButton *connectButton = page.findChild<QPushButton *>(QStringLiteral("connectButton"));
    QVERIFY(connectButton != nullptr);
    connectButton->click();

    QLabel *statusLabel = page.findChild<QLabel *>(QStringLiteral("connectionStatusLabel"));
    QVERIFY(statusLabel != nullptr);
    QCOMPARE(statusLabel->text(), QStringLiteral("!! 未选择端口"));
    QCOMPARE(connectButton->text(), QStringLiteral("连接"));

    pages::SerialBus *bus = page.findChild<pages::SerialBus *>();
    QVERIFY(bus != nullptr);
    QVERIFY(!bus->isMonitoring());
}

/*
 * 三个工具按钮文字逐字对齐 Python TOOL_LABEL (FB-283、FB-284)。
 * 参数：无。返回：无。
 */
void TestSerialPageCore::toolButtonsMatchBaselineLabels()
{
    pages::SerialPage page;

    QPushButton *buildButton = page.findChild<QPushButton *>(QStringLiteral("buildButton"));
    QVERIFY(buildButton != nullptr);
    QCOMPARE(buildButton->text(), QStringLiteral("编译"));

    QPushButton *flashButton = page.findChild<QPushButton *>(QStringLiteral("flashButton"));
    QVERIFY(flashButton != nullptr);
    QCOMPARE(flashButton->text(), QStringLiteral("烧录"));

    QPushButton *bothButton = page.findChild<QPushButton *>(QStringLiteral("buildFlashButton"));
    QVERIFY(bothButton != nullptr);
    QCOMPARE(bothButton->text(), QStringLiteral("编译+烧录"));
}

/*
 * 日志文件框只读，未连接时显示占位文案 (FB-053 的界面半边)。
 * 参数：无。返回：无。
 */
void TestSerialPageCore::logFileFieldShowsPlaceholder()
{
    pages::SerialPage page;

    QLineEdit *logFileEdit = page.findChild<QLineEdit *>(QStringLiteral("logFileEdit"));
    QVERIFY(logFileEdit != nullptr);
    QVERIFY2(logFileEdit->isReadOnly(), "日志文件路径框只读");
    QCOMPARE(logFileEdit->text(), QStringLiteral("未在记录日志 (连接串口后自动生成)"));
}

/*
 * 日志视图的搜索/暂停/清空信号要落到 LogBuffer 上。
 * 参数：无。返回：无。
 */
void TestSerialPageCore::logViewSignalsReachLogBuffer()
{
    pages::SerialPage page;

    pages::LogView *view = page.findChild<pages::LogView *>(QStringLiteral("debugLogView"));
    QVERIFY(view != nullptr);
    pages::SerialBus *bus = page.findChild<pages::SerialBus *>();
    QVERIFY(bus != nullptr);
    joytool::LogBuffer *buffer = bus->logBuffer();

    QVERIFY(QMetaObject::invokeMethod(view, "searchChanged", Q_ARG(QString, QStringLiteral("boot")),
                                      Q_ARG(bool, true)));
    QCOMPARE(buffer->searchTerm(), QStringLiteral("boot"));
    QVERIFY(buffer->isOnlyMatch());

    QVERIFY(QMetaObject::invokeMethod(view, "pauseToggled", Q_ARG(bool, true)));
    QVERIFY(buffer->isPaused());
    QVERIFY(QMetaObject::invokeMethod(view, "pauseToggled", Q_ARG(bool, false)));
    QVERIFY(!buffer->isPaused());

    QVERIFY(QMetaObject::invokeMethod(view, "autoScrollToggled", Q_ARG(bool, false)));
    QVERIFY(!buffer->isAutoScrollOn());

    bus->log(joytool::LogLevel::Info, QStringLiteral("boot start"));
    QCOMPARE(buffer->pendingCount(), 1);
    /* 日志视图的刷新才把待取行搬进存储：这里替视图搬一次，再验证清屏能把行清掉。 */
    QCOMPARE(buffer->takeVisibleBatch().size(), 1);
    QCOMPARE(buffer->totalCount(), 1);
    QVERIFY(QMetaObject::invokeMethod(view, "clearRequested"));
    QCOMPARE(buffer->totalCount(), 0);
    QCOMPARE(buffer->pendingCount(), 0);
}

/*
 * 循环发送中不许收起发送面板：拒绝、留提示、面板仍可见 (FB-124)。
 * 参数：无。返回：无。
 */
void TestSerialPageCore::hideSendPanelBlockedWhileLooping()
{
    ensureCommandTable();
    FakeBytePort port;
    pages::SerialPage page;
    page.resize(1280, 820);
    page.show();
    pages::SerialBus *bus = page.findChild<pages::SerialBus *>();
    QVERIFY(bus != nullptr);
    QVERIFY(startMonitor(bus, &port));

    QPushButton *toggle = page.findChild<QPushButton *>(QStringLiteral("sendPanelToggleButton"));
    QVERIFY(toggle != nullptr);
    toggle->click();
    QCOMPARE(toggle->text(), QStringLiteral("隐藏发送面板"));
    QWidget *sendArea = page.findChild<QWidget *>(QStringLiteral("sendArea"));
    QVERIFY(sendArea != nullptr);
    QVERIFY(!sendArea->isHidden());

    pages::SendPanel *sendPanel = page.findChild<pages::SendPanel *>(QStringLiteral("sendPanel"));
    QVERIFY(sendPanel != nullptr);
    sendPanel->findChild<QPushButton *>(QStringLiteral("loopSendButton"))->click();
    QVERIFY(sendPanel->isLoopRunning());

    toggle->click();
    QCOMPARE(toggle->text(), QStringLiteral("隐藏发送面板"));
    QVERIFY(!sendArea->isHidden());
    QVERIFY(hasLineContaining(bus->logBuffer(), QStringLiteral("!! 循环发送中，请先停止循环")));

    /* 停掉循环后就能正常收起，面板状态不留故障 (serial_page.py:2385-2394)。 */
    sendPanel->stopLoop();
    QVERIFY(!sendPanel->isLoopRunning());
    toggle->click();
    QVERIFY(sendArea->isHidden());
    page.hide();
}

/*
 * 标签栏右端的「停止循环」：循环运行时出现，点了循环停下且按钮消失 (FB-133)。
 * 参数：无。返回：无。
 */
void TestSerialPageCore::stopLoopButtonFollowsLoopState()
{
    ensureCommandTable();
    FakeBytePort port;
    pages::SerialPage page;
    page.resize(1280, 820);
    page.show();
    pages::SerialBus *bus = page.findChild<pages::SerialBus *>();
    QVERIFY(bus != nullptr);
    QVERIFY(startMonitor(bus, &port));

    QPushButton *stopButton = page.findChild<QPushButton *>(QStringLiteral("stopLoopButton"));
    QVERIFY(stopButton != nullptr);
    QCOMPARE(stopButton->text(), QStringLiteral("停止循环"));
    QVERIFY(stopButton->isHidden());

    pages::SendPanel *sendPanel = page.findChild<pages::SendPanel *>(QStringLiteral("sendPanel"));
    QVERIFY(sendPanel != nullptr);
    sendPanel->findChild<QPushButton *>(QStringLiteral("loopSendButton"))->click();
    QVERIFY(QTest::qWaitFor([stopButton]() { return !stopButton->isHidden(); }, 1000));
    QVERIFY(sendPanel->isLoopRunning());

    stopButton->click();
    QVERIFY(!sendPanel->isLoopRunning());
    QVERIFY(stopButton->isHidden());
    QVERIFY(hasLineContaining(bus->logBuffer(), QStringLiteral("=== 循环发送已停止 ===")));
    page.hide();
}

/*
 * 命令表改动后，DEV-RX 行的名称跟着变（回包映射即时重建）。
 * 0x82FF 被「熄屏」与「进入sleep」两条同回包字的命令占用，名字互相冲突时只显示命令字；
 * 把「熄屏」那行在编辑区写回一次（这条命令就此不再参与映射），下一次回包就显示「进入sleep」。
 * 参数：无。返回：无。
 */
void TestSerialPageCore::devRxNameFollowsCommandTableEdit()
{
    ensureCommandTable();
    FakeBytePort port;
    pages::SerialPage page;
    page.resize(1280, 820);
    page.show();
    pages::SerialBus *bus = page.findChild<pages::SerialBus *>();
    QVERIFY(bus != nullptr);
    QVERIFY(startMonitor(bus, &port));

    const QByteArray reply = protocol::buildAtFrame(0x82FF, QByteArray("\x00", 1));
    port.feed(reply);
    QVERIFY(QTest::qWaitFor(
        [bus]()
        {
            return hasLineContaining(bus->logBuffer(), QStringLiteral("DEV-RX> 41 54 00 01 82 FF"));
        },
        2000));
    bus->logBuffer()->takeVisibleBatch();
    QString firstLine;
    for (int index = 0; index < bus->logBuffer()->totalCount(); ++index)
    {
        const QString line = bus->logBuffer()->lineAt(index).text;
        if (line.startsWith(QStringLiteral("DEV-RX> 41 54 00 01 82 FF")))
        {
            firstLine = line;
        }
    }
    QVERIFY2(firstLine.contains(QStringLiteral("0x82FF len=1")), qPrintable(firstLine));
    QVERIFY2(!firstLine.contains(QStringLiteral("熄屏")), qPrintable(firstLine));
    QVERIFY2(!firstLine.contains(QStringLiteral("进入sleep")), qPrintable(firstLine));

    /* 在命令表里把「熄屏」这一行的备注写回一次，触发 tableChanged -> 重建回包映射。 */
    pages::CommandTablePanel *commandPanel =
        page.findChild<pages::CommandTablePanel *>(QStringLiteral("commandTablePanel"));
    QVERIFY(commandPanel != nullptr);
    QTableWidget *tableWidget = commandPanel->findChild<QTableWidget *>(QStringLiteral("commandTable"));
    QVERIFY(tableWidget != nullptr);
    int row = -1;
    for (int index = 0; index < tableWidget->rowCount(); ++index)
    {
        QTableWidgetItem *item = tableWidget->item(index, 3);
        if (item != nullptr && item->text() == QStringLiteral("熄屏"))
        {
            row = index;
        }
    }
    QVERIFY2(row >= 0, "命令表里没找到「熄屏」这一行");
    tableWidget->selectRow(row);
    commandPanel->applyEdit();

    port.feed(reply);
    QVERIFY(QTest::qWaitFor(
        [bus]()
        {
            return hasLineContaining(bus->logBuffer(), QStringLiteral("0x82FF 进入sleep"));
        },
        2000));
    page.hide();
}

/*
 * 按需导出两张界面截图（设置了 JOYTOOL_SHOT_DIR 才做）：展开发送面板 / 循环中标签栏出现停止循环。
 * 参数：无。返回：无；没设环境变量就跳过。
 */
void TestSerialPageCore::captureLoopScreenshots()
{
    const QString dir = qEnvironmentVariable("JOYTOOL_SHOT_DIR");
    if (dir.isEmpty())
    {
        QSKIP("未设置 JOYTOOL_SHOT_DIR，跳过截图取证");
    }
    QDir().mkpath(dir);
    ensureCommandTable();

    FakeBytePort port;
    pages::SerialPage page;
    page.resize(1280, 820);
    page.show();
    pages::SerialBus *bus = page.findChild<pages::SerialBus *>();
    QVERIFY(bus != nullptr);
    QVERIFY(startMonitor(bus, &port));
    QTest::qWait(200);

    QPushButton *toggle = page.findChild<QPushButton *>(QStringLiteral("sendPanelToggleButton"));
    toggle->click();
    QTest::qWait(200);
    QVERIFY2(page.grab().save(QDir(dir).filePath(QStringLiteral("send-panel.png"))),
             "发送面板展开截图保存失败");

    pages::SendPanel *sendPanel = page.findChild<pages::SendPanel *>(QStringLiteral("sendPanel"));
    sendPanel->findChild<QPushButton *>(QStringLiteral("loopSendButton"))->click();
    QPushButton *stopButton = page.findChild<QPushButton *>(QStringLiteral("stopLoopButton"));
    QVERIFY(QTest::qWaitFor([stopButton]() { return !stopButton->isHidden(); }, 1000));
    QTest::qWait(200);
    QVERIFY2(page.grab().save(QDir(dir).filePath(QStringLiteral("loop-stop.png"))),
             "循环中标签栏截图保存失败");
    sendPanel->stopLoop();
    page.hide();
}

/*
 * 四段状态栏第一段与第三段跟着真实串口与日志文件走（FB-050、FB-052 的展示半边）。
 * 参数：无。返回：无。
 */
void TestSerialPageCore::statusBarFollowsBusAndLogFile()
{
    ensureCommandTable();
    FakeBytePort port;
    pages::SerialPage page;
    page.resize(1280, 820);
    page.show();
    pages::SerialBus *bus = page.findChild<pages::SerialBus *>();
    QVERIFY(bus != nullptr);
    QLabel *connLabel = page.findChild<QLabel *>(QStringLiteral("logConnectionLabel"));
    QLabel *countLabel = page.findChild<QLabel *>(QStringLiteral("logCountLabel"));
    QLabel *fileLabel = page.findChild<QLabel *>(QStringLiteral("logFileLabel"));
    QVERIFY(connLabel != nullptr && countLabel != nullptr && fileLabel != nullptr);

    /* 未连接：第一段有文字、第三段按源码隐藏（没在记录日志）。 */
    QCOMPARE(connLabel->text(), QStringLiteral("未连接"));
    QVERIFY(fileLabel->isHidden());
    QVERIFY(countLabel->text().startsWith(QStringLiteral("显示")));

    QVERIFY(startMonitor(bus, &port));
    QCOMPARE(connLabel->text(), QStringLiteral("● 已连接 COM7@115200"));

    /* 写够 5KB 日志，等 1 秒的状态刷新把第三段换成非零大小。 */
    for (int index = 0; index < 40; ++index)
    {
        bus->log(joytool::LogLevel::Info,
                 QStringLiteral("line %1 %2").arg(index).arg(QString(100, QLatin1Char('.'))));
    }
    QVERIFY(QTest::qWaitFor(
        [fileLabel]()
        {
            /* 业务条件：段已显示、是本次日志文件名、且大小已经不再是 0KB（1 秒刷新一次）。 */
            return !fileLabel->isHidden() && fileLabel->text().contains(QStringLiteral("serial-"))
                   && !fileLabel->text().contains(QStringLiteral("(0KB)"));
        },
        4000));
    QVERIFY2(fileLabel->text().contains(QStringLiteral("KB")), qPrintable(fileLabel->text()));

    /* 断开后第一段回「未连接」，第三段再次隐藏。 */
    bus->stopMonitor();
    QCOMPARE(connLabel->text(), QStringLiteral("未连接"));
    QVERIFY(fileLabel->isHidden());
    page.hide();
}

/*
 * 按需导出四段状态栏截图：连上假端口 + 暂停一次，四段就都有内容。
 * 参数：无。返回：无；没设 JOYTOOL_SHOT_DIR 就跳过。
 */
void TestSerialPageCore::captureStatusBarScreenshot()
{
    const QString dir = qEnvironmentVariable("JOYTOOL_SHOT_DIR");
    if (dir.isEmpty())
    {
        QSKIP("未设置 JOYTOOL_SHOT_DIR，跳过截图取证");
    }
    QDir().mkpath(dir);
    ensureCommandTable();

    FakeBytePort port;
    pages::SerialPage page;
    page.resize(1280, 820);
    page.show();
    pages::SerialBus *bus = page.findChild<pages::SerialBus *>();
    QVERIFY(bus != nullptr);
    QVERIFY(startMonitor(bus, &port));
    for (int index = 0; index < 40; ++index)
    {
        bus->log(joytool::LogLevel::Info,
                 QStringLiteral("I (%1) demo: 状态栏四段取证行 %2").arg(index).arg(index));
    }
    QTest::qWait(1300);
    /* 点一次「暂停」，让第四段也有内容。 */
    QPushButton *pauseButton =
        page.findChild<QPushButton *>(QStringLiteral("logPause"));
    QVERIFY(pauseButton != nullptr);
    pauseButton->click();
    QTest::qWait(200);
    QVERIFY2(page.grab().save(QDir(dir).filePath(QStringLiteral("log-status-real.png"))),
             "四段状态栏截图保存失败");
    bus->stopMonitor();
    page.hide();
}

QTEST_MAIN(TestSerialPageCore)
#include "test_serial_page_core.moc"
