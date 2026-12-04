#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QtTest>

#include "model/log_buffer.h"
#include "pages/serial/ConnectionBar.h"
#include "pages/serial/DebugPanel.h"
#include "pages/serial/LogView.h"
#include "pages/serial/SerialBus.h"
#include "pages/serial/SerialPage.h"

/*
 * 监视页界面单测（offscreen 平台，不弹窗）：
 * 断言连接条控件与三态文案、三个工具按钮文字、日志文件占位文案，
 * 以及日志视图的操作信号确实落到了 LogBuffer 上。
 * 基线：FB-004、FB-005、FB-006、FB-008、FB-009、FB-013、FB-283、FB-284。
 */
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

QTEST_MAIN(TestSerialPageCore)
#include "test_serial_page_core.moc"
