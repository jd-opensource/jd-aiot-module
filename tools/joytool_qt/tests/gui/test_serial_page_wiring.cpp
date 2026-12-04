#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLineEdit>
#include <QMutex>
#include <QMutexLocker>
#include <QPushButton>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QtTest>

#include <atomic>

#include "model/command_table.h"
#include "model/log_buffer.h"
#include "model/paths.h"
#include "pages/serial/AudioPanel.h"
#include "pages/serial/FactoryPanel.h"
#include "pages/serial/SendPanel.h"
#include "pages/serial/SerialBus.h"
#include "pages/serial/SerialPage.h"
#include "transport/byte_port.h"

/*
 * 跨面板互斥接线单测（offscreen，不碰硬件）：断开中止产测、产测/升级/录音对编译烧录与发送的挡下、
 * 以及互斥结束后控件恢复。
 * 基线：FB-012、FB-126、FB-131、FB-134、FB-135、FB-156、FB-231、FB-256、FB-257、FB-288。
 */
namespace
{
/* 假串口：只关心打开状态与写出的字节。 */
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
    mutable QMutex m_lock;            /* 保护 m_written */
    QByteArray m_written;             /* 会话写出的字节 */
    std::atomic<bool> m_open{false};  /* 端口是否打开 */
};

/* 程序目录必须有 commands.json：没有就从仓库模板播种一份（应用首次启动也会这么做）。 */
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

/* 日志缓冲里是否已经有含这段文本的行。参数：buffer 缓冲，text 片段。返回：命中为真。 */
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

/* 填好产测必需的 WiFi 参数并关掉模态提示框。参数：page 串口页，configFile 配置落盘路径。 */
void prepareFactory(pages::SerialPage *page, const QString &configFile)
{
    pages::FactoryPanel *factory = page->findChild<pages::FactoryPanel *>();
    factory->setDialogsEnabled(false);
    factory->setConfigFile(configFile);
    page->findChild<QLineEdit *>(QStringLiteral("factorySsidEdit"))->setText(QStringLiteral("test1"));
    page->findChild<QLineEdit *>(QStringLiteral("factoryPasswordEdit"))
        ->setText(QStringLiteral("12345678"));
}
}

class TestSerialPageWiring : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void init();
    void factoryRunAppliesMutexAndAbort();
    void factoryStartBlockedWhileToolRuns();
    void upgradeDisablesConnectAndToolButtons();
    void recordingBlocksAllSendEntries();
};

void TestSerialPageWiring::initTestCase()
{
    qRegisterMetaType<transport::SerialState>("transport::SerialState");
    qRegisterMetaType<protocol::AtFrame>("protocol::AtFrame");
}

/* 每个用例前把进程级活动读数清干净，免得上一个用例的页面留下残留。 */
void TestSerialPageWiring::init()
{
    pages::setPortActivity(pages::PortActivityFlag::None);
}

/*
 * 产测进行中：编译/烧录按钮保持可点但点下被挡（文案对齐源码），发送与循环发送被挡；
 * 断开串口主动中止产测，结束后控件恢复 (FB-012、FB-134、FB-288、FB-231)。
 * 参数：无。返回：无。
 */
void TestSerialPageWiring::factoryRunAppliesMutexAndAbort()
{
    ensureCommandTable();
    QTemporaryDir configDir;
    QVERIFY(configDir.isValid());

    FakeBytePort port;
    pages::SerialPage page;
    page.resize(1280, 820);
    page.show();
    pages::SerialBus *bus = page.findChild<pages::SerialBus *>();
    QVERIFY(bus != nullptr);
    QVERIFY(startMonitor(bus, &port));
    prepareFactory(&page, configDir.filePath(QStringLiteral("factory_config.json")));
    pages::FactoryPanel *factory = page.findChild<pages::FactoryPanel *>();
    pages::SendPanel *sendPanel = page.findChild<pages::SendPanel *>(QStringLiteral("sendPanel"));
    QVERIFY(sendPanel != nullptr);

    /* 起一轮循环发送，产测启动时必须把它停掉 (FB-233)。 */
    page.findChild<QPushButton *>(QStringLiteral("loopSendButton"))->click();
    QVERIFY(sendPanel->isLoopRunning());

    page.findChild<QPushButton *>(QStringLiteral("factoryStartButton"))->click();
    QVERIFY(QTest::qWaitFor([factory]() { return factory->isTestRunning(); }, 3000));
    QVERIFY(page.activePortTasks().testFlag(pages::PortActivityFlag::Factory));
    QVERIFY2(!sendPanel->isLoopRunning(), "产测启动后循环发送必须停掉 (FB-233)");
    /* 先确认这一轮不会自己秒退（第一步在等设备回包），后面「断开后停掉」才能归因到中止信号。 */
    QTest::qWait(300);
    QVERIFY2(factory->isTestRunning(), "产测第一步还在等回包，不该已经结束");

    /* 产测期间工具按钮按源码保持可点，点下只记一条提示，不会起子进程。 */
    QPushButton *buildButton = page.findChild<QPushButton *>(QStringLiteral("buildButton"));
    QVERIFY(buildButton != nullptr);
    QVERIFY2(buildButton->isEnabled(), "产测期间编译按钮保持可点（源码只在点了才提示）");
    buildButton->click();
    QVERIFY(hasLineContaining(bus->logBuffer(), QStringLiteral("!! 产测进行中, 请稍候")));
    QVERIFY(!hasLineContaining(bus->logBuffer(), QStringLiteral("=== 开始编译")));

    /* 循环发送与手工发送都被挡下 (FB-134、FB-126)。 */
    page.findChild<QPushButton *>(QStringLiteral("loopSendButton"))->click();
    QVERIFY(hasLineContaining(bus->logBuffer(), QStringLiteral("!! 产测进行中, 无法启动循环发送")));
    page.findChild<QLineEdit *>(QStringLiteral("freeSendEdit"))->setText(QStringLiteral("41"));
    page.findChild<QPushButton *>(QStringLiteral("freeSendButton"))->click();
    QVERIFY(hasLineContaining(bus->logBuffer(), QStringLiteral("!! 产测进行中, 暂停其它发送")));
    /* 串口上此刻可能有产测自己发的帧，所以这里只认日志：被挡下时 sendUserData 在写之前就返回了。 */

    /* 断开串口：SerialPage 主动中止产测，不等五步跑完 (FB-012)。 */
    bus->stopMonitor();
    QVERIFY(QTest::qWaitFor([factory]() { return !factory->isTestRunning(); }, 8000));
    QVERIFY(!page.activePortTasks().testFlag(pages::PortActivityFlag::Factory));
    QVERIFY2(buildButton->isEnabled(), "产测结束后编译按钮恢复可用");
    page.hide();
}

/*
 * 编译/烧录或 US673 升级在跑时，产测拒绝启动并记源码文案 (FB-231)。
 * 参数：无。返回：无。
 */
void TestSerialPageWiring::factoryStartBlockedWhileToolRuns()
{
    ensureCommandTable();
    QTemporaryDir configDir;
    QVERIFY(configDir.isValid());

    FakeBytePort port;
    pages::SerialPage page;
    page.show();
    pages::SerialBus *bus = page.findChild<pages::SerialBus *>();
    QVERIFY(bus != nullptr);
    QVERIFY(startMonitor(bus, &port));
    prepareFactory(&page, configDir.filePath(QStringLiteral("factory_config.json")));
    pages::FactoryPanel *factory = page.findChild<pages::FactoryPanel *>();

    page.reportPortActivity(pages::PortActivityFlag::Tool, true);
    page.findChild<QPushButton *>(QStringLiteral("factoryStartButton"))->click();
    QVERIFY(!factory->isTestRunning());
    QCOMPARE(factory->lastNotice(),
             QStringLiteral("产测|有编译/烧录/US673 升级任务在运行, 请稍候"));
    QVERIFY(!page.activePortTasks().testFlag(pages::PortActivityFlag::Factory));

    /* 升级占着串口时同样拒绝。 */
    page.reportPortActivity(pages::PortActivityFlag::Tool, false);
    page.reportPortActivity(pages::PortActivityFlag::Upgrade, true);
    page.findChild<QPushButton *>(QStringLiteral("factoryStartButton"))->click();
    QVERIFY(!factory->isTestRunning());
    page.reportPortActivity(pages::PortActivityFlag::Upgrade, false);
    page.hide();
}

/*
 * US673 升级期间：连接/断开与三个编译烧录按钮置灰，守卫文案也对齐；结束后全部恢复 (FB-256、FB-257)。
 * 参数：无。返回：无。
 */
void TestSerialPageWiring::upgradeDisablesConnectAndToolButtons()
{
    FakeBytePort port;
    pages::SerialPage page;
    page.show();
    pages::SerialBus *bus = page.findChild<pages::SerialBus *>();
    QVERIFY(bus != nullptr);
    QVERIFY(startMonitor(bus, &port));

    QPushButton *connectButton = page.findChild<QPushButton *>(QStringLiteral("connectButton"));
    QPushButton *buildButton = page.findChild<QPushButton *>(QStringLiteral("buildButton"));
    QPushButton *flashButton = page.findChild<QPushButton *>(QStringLiteral("flashButton"));
    QPushButton *bothButton = page.findChild<QPushButton *>(QStringLiteral("buildFlashButton"));
    QVERIFY(connectButton != nullptr && buildButton != nullptr);
    QVERIFY(flashButton != nullptr && bothButton != nullptr);

    page.reportPortActivity(pages::PortActivityFlag::Upgrade, true);
    QVERIFY2(!connectButton->isEnabled(), "升级期间连接/断开按钮置灰");
    QVERIFY(!buildButton->isEnabled());
    QVERIFY(!flashButton->isEnabled());
    QVERIFY(!bothButton->isEnabled());

    /* 置灰是界面态，守卫仍然在：放行一次点击，必须记源码文案且不起任务。 */
    buildButton->setEnabled(true);
    buildButton->click();
    QVERIFY(hasLineContaining(bus->logBuffer(), QStringLiteral("!! US673 串口烧录进行中, 请稍候")));
    QVERIFY(!hasLineContaining(bus->logBuffer(), QStringLiteral("=== 开始编译")));

    /* 升级期间手工发送也要挡下（FB-126 的透明传输那一半）。 */
    page.findChild<QLineEdit *>(QStringLiteral("freeSendEdit"))->setText(QStringLiteral("41"));
    page.findChild<QPushButton *>(QStringLiteral("freeSendButton"))->click();
    QVERIFY(hasLineContaining(bus->logBuffer(),
                              QStringLiteral("!! US673 串口烧录进行中, 暂停其它发送")));
    QVERIFY(port.written().isEmpty());

    page.reportPortActivity(pages::PortActivityFlag::Upgrade, false);
    QVERIFY(connectButton->isEnabled());
    QVERIFY(buildButton->isEnabled());
    QVERIFY(flashButton->isEnabled());
    QVERIFY(bothButton->isEnabled());
    page.hide();
}

/*
 * 录音控制进行中：自由发送、命令表「发送本行」、循环发送都被挡下，退出后恢复 (FB-131、FB-135、FB-156)。
 * 录音状态用 AudioPanel 自己的 recordingRunningChanged 驱动，验证 SerialPage 那条 connect 真的通了。
 * 参数：无。返回：无。
 */
void TestSerialPageWiring::recordingBlocksAllSendEntries()
{
    ensureCommandTable();
    FakeBytePort port;
    pages::SerialPage page;
    page.resize(1280, 820);
    page.show();
    pages::SerialBus *bus = page.findChild<pages::SerialBus *>();
    QVERIFY(bus != nullptr);
    QVERIFY(startMonitor(bus, &port));
    pages::AudioPanel *audio = page.findChild<pages::AudioPanel *>();
    QVERIFY(audio != nullptr);

    QVERIFY(QMetaObject::invokeMethod(audio, "recordingRunningChanged", Q_ARG(bool, true)));
    QVERIFY(page.activePortTasks().testFlag(pages::PortActivityFlag::Recording));
    page.findChild<QLineEdit *>(QStringLiteral("freeSendEdit"))->setText(QStringLiteral("41"));
    page.findChild<QPushButton *>(QStringLiteral("freeSendButton"))->click();
    QVERIFY(hasLineContaining(bus->logBuffer(), QStringLiteral("!! 录音控制进行中，无法手动发送 AT")));

    QTableWidget *table = page.findChild<QTableWidget *>(QStringLiteral("commandTable"));
    QVERIFY(table != nullptr && table->rowCount() > 0);
    table->selectRow(0);
    page.findChild<QPushButton *>(QStringLiteral("sendRowButton"))->click();
    QVERIFY(hasLineContaining(bus->logBuffer(), QStringLiteral("!! 录音控制进行中，无法手动发送 AT")));

    pages::SendPanel *sendPanel = page.findChild<pages::SendPanel *>(QStringLiteral("sendPanel"));
    QVERIFY(sendPanel != nullptr);
    page.findChild<QPushButton *>(QStringLiteral("loopSendButton"))->click();
    QVERIFY(hasLineContaining(bus->logBuffer(),
                              QStringLiteral("!! 录音控制进行中，无法启动循环发送")));
    QVERIFY(!sendPanel->isLoopRunning());
    QVERIFY(port.written().isEmpty());

    /* 录音控制结束后发送恢复正常（同一条信号报 false）。 */
    QVERIFY(QMetaObject::invokeMethod(audio, "recordingRunningChanged", Q_ARG(bool, false)));
    QVERIFY(!page.activePortTasks().testFlag(pages::PortActivityFlag::Recording));
    page.findChild<QPushButton *>(QStringLiteral("freeSendButton"))->click();
    QCOMPARE(port.written(), QByteArray("\x41", 1));
    page.hide();
}

QTEST_MAIN(TestSerialPageWiring)
#include "test_serial_page_wiring.moc"
