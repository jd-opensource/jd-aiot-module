#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QMutexLocker>
#include <QPushButton>
#include <QStatusBar>
#include <QtTest>
#include <atomic>

#include "MainWindow.h"
#include "model/command_table.h"
#include "model/log_buffer.h"
#include "model/paths.h"
#include "pages/serial/SendPanel.h"
#include "pages/serial/SerialBus.h"
#include "pages/serial/SerialPage.h"
#include "transport/byte_port.h"
#include "widgets/nav_bar.h"

/*
 * 主窗口外壳与串口页的联动单测（offscreen 平台，不碰硬件）：
 * 导航栏与发送面板的宽度门槛、展开面板时收起导航、展开导航前让发送面板让位、
 * 面板拒绝让位时放弃展开并把提示写进监视区。
 * 基线：FB-480、FB-502。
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

private:
    mutable QMutex m_lock;            /* 保护 m_written */
    QByteArray m_written;             /* 会话写出的字节 */
    std::atomic<bool> m_open{false};  /* 端口是否打开 */
};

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
}

class TestShellShare : public QObject
{
    Q_OBJECT

private slots:
    void shareThresholdIs1200();
    void expandPanelCollapsesSidebarAtMinWidth();
    void expandPanelKeepsSidebarWhenWide();
    void expandSidebarYieldsSendPanel();
    void expandSidebarGivenUpWhileLooping();
    void shutdownStopsMonitor();
    void destroyPageKeepsBusAliveForPanels();
};

/*
 * 宽度门槛：1199 不允许并存、1200 允许 (FB-480；阈值须大于窗口最小宽度 1180)。
 * 参数：无。返回：无。
 */
void TestShellShare::shareThresholdIs1200()
{
    QVERIFY(!widgets::metrics::canShareSidebarWidth(1199));
    QVERIFY(widgets::metrics::canShareSidebarWidth(1200));

    pages::SerialPage page;
    page.resize(1199, 820);
    QCOMPARE(page.width(), 1199);
    QVERIFY(!page.canShareWithSidebar());
    page.resize(1200, 820);
    QCOMPARE(page.width(), 1200);
    QVERIFY(page.canShareWithSidebar());
}

/*
 * 窗口 1180（最小宽）且导航展开时展开发送面板：导航自动收起 (FB-480)。
 * 参数：无。返回：无。
 */
void TestShellShare::expandPanelCollapsesSidebarAtMinWidth()
{
    ensureCommandTable();
    MainWindow window;
    window.resize(widgets::metrics::WINDOW_MIN_WIDTH, widgets::metrics::WINDOW_MIN_HEIGHT);
    QCOMPARE(window.width(), widgets::metrics::WINDOW_MIN_WIDTH);
    QVERIFY(window.isSidebarVisible());
    pages::SerialPage *page = window.findChild<pages::SerialPage *>();
    QVERIFY(page != nullptr);
    QVERIFY(!page->isSendPanelVisible());

    QVERIFY(page->setSendPanelVisible(true));
    QVERIFY(page->isSendPanelVisible());
    QVERIFY(!window.isSidebarVisible());
}

/*
 * 窗口 1280 时两块放得下：展开发送面板不动导航 (FB-480)。
 * 参数：无。返回：无。
 */
void TestShellShare::expandPanelKeepsSidebarWhenWide()
{
    ensureCommandTable();
    MainWindow window;
    window.resize(1280, 800);
    QVERIFY(window.isSidebarVisible());
    pages::SerialPage *page = window.findChild<pages::SerialPage *>();
    QVERIFY(page != nullptr);

    QVERIFY(page->setSendPanelVisible(true));
    QVERIFY(page->isSendPanelVisible());
    QVERIFY(window.isSidebarVisible());
}

/*
 * 放不下时展开导航：先收起发送面板，再展开导航 (FB-502)。
 * 参数：无。返回：无。
 */
void TestShellShare::expandSidebarYieldsSendPanel()
{
    ensureCommandTable();
    MainWindow window;
    window.resize(widgets::metrics::WINDOW_MIN_WIDTH, widgets::metrics::WINDOW_MIN_HEIGHT);
    pages::SerialPage *page = window.findChild<pages::SerialPage *>();
    QVERIFY(page != nullptr);
    QVERIFY(page->setSendPanelVisible(true));
    QVERIFY(!window.isSidebarVisible());

    window.setSidebarVisible(true);
    QVERIFY(window.isSidebarVisible());
    QVERIFY(!page->isSendPanelVisible());
}

/*
 * 循环发送中发送面板拒绝让位：放弃本次展开，面板仍在，提示只进监视区 (FB-502)。
 * 参数：无。返回：无。
 */
void TestShellShare::expandSidebarGivenUpWhileLooping()
{
    ensureCommandTable();
    /* 假口必须先于主窗口声明：总线的工作线程在窗口销毁时才退出，端口活得比窗口长才不会悬空。 */
    FakeBytePort port;
    MainWindow window;
    window.resize(widgets::metrics::WINDOW_MIN_WIDTH, widgets::metrics::WINDOW_MIN_HEIGHT);
    pages::SerialPage *page = window.findChild<pages::SerialPage *>();
    QVERIFY(page != nullptr);
    QVERIFY(page->setSendPanelVisible(true));
    QVERIFY(!window.isSidebarVisible());

    pages::SendPanel *sendPanel = page->findChild<pages::SendPanel *>(QStringLiteral("sendPanel"));
    QVERIFY(sendPanel != nullptr);
    pages::SerialBus *bus = page->findChild<pages::SerialBus *>();
    QVERIFY(bus != nullptr);
    QVERIFY(startMonitor(bus, &port));
    sendPanel->findChild<QPushButton *>(QStringLiteral("loopSendButton"))->click();
    QVERIFY(sendPanel->isLoopRunning());

    window.setSidebarVisible(true);
    QVERIFY(!window.isSidebarVisible());
    QVERIFY(page->isSendPanelVisible());
    QVERIFY(hasLineContaining(bus->logBuffer(), QStringLiteral("!! 循环发送中，请先停止循环")));
    QVERIFY(window.statusBar()->currentMessage() != QStringLiteral("!! 循环发送中，请先停止循环"));

    sendPanel->stopLoop();
    QVERIFY(!sendPanel->isLoopRunning());
    bus->stopMonitor();
}

/*
 * 关窗收尾：主窗口按方法名调用 shutdown()，监视必须停下、端口关闭、最后一行是停止提示 (FB-481)。
 * 参数：无。返回：无。
 */
void TestShellShare::shutdownStopsMonitor()
{
    ensureCommandTable();
    FakeBytePort port;
    pages::SerialPage page;
    page.resize(1280, 820);
    page.show();
    pages::SerialBus *bus = page.findChild<pages::SerialBus *>();
    QVERIFY(bus != nullptr);
    QVERIFY(startMonitor(bus, &port));
    QVERIFY(bus->isMonitoring());

    /* 主窗口 closeEvent 就是这么调的：按 meta-object 方法名 invoke。 */
    QVERIFY(QMetaObject::invokeMethod(&page, "shutdown", Qt::DirectConnection));
    QVERIFY(!bus->isMonitoring());
    QVERIFY(!bus->isOpen());
    QVERIFY(hasLineContaining(bus->logBuffer(), QStringLiteral("=== 已停止监视 ===")));
    page.hide();
}

/*
 * 析构顺序：子页先死、总线后死。旧实现按 QObject 子对象顺序先删总线，
 * AudioPanel 析构里问 bus->isOpen() 就踩已释放内存（关窗 0xC0000374）；这条用例守这个顺序。
 * 参数：无。返回：无。
 */
void TestShellShare::destroyPageKeepsBusAliveForPanels()
{
    ensureCommandTable();
    FakeBytePort port;
    pages::SerialPage *page = new pages::SerialPage;
    page->resize(1280, 820);
    page->show();
    pages::SerialBus *bus = page->findChild<pages::SerialBus *>();
    QVERIFY(bus != nullptr);
    QVERIFY(startMonitor(bus, &port));
    QVERIFY(bus->isOpen());
    /* 删页面会级联删 AudioPanel → AudioRecordController::shutdown → bus->isOpen()，
       顺序错了这里就崩（用例进程直接挂，等同于回归拦截）。 */
    delete page;
}

QTEST_MAIN(TestShellShare)
#include "test_shell_share.moc"
