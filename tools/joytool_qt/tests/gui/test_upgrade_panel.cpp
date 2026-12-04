#include <QProgressBar>
#include <QPushButton>
#include <QStackedWidget>

#include "upgrade_panel_harness.h"
#include "widgets/controls.h"
#include "widgets/theme.h"

/*
 * 升级页界面单测（offscreen 平台）：卡片文案与导航、四项前置校验、失败/超时收尾、取消与互斥。
 * 进入桥接与 CIAS 分片协议的用例在 test_upgrade_panel_lota.cpp。
 * 覆盖 FB-254..FB-272 中的界面与前置/收尾部分。
 */
class TestUpgradePanel : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void cardTextsMatchBaseline();
    void toolNavigationHasSingleTool();
    void firmwareLabelFollowsSelection();
    void timingDefaultsMatchSource();
    void refusesWhenToolOrFactoryRuns();
    void refusesWhenDisconnected();
    void refusesWithoutFirmwareFile();
    void refusesEmptyFirmware();
    void refusesOversizeFirmware();
    void refusesUnreadableFirmware();
    void deviceFailAborts();
    void cancelStopsTransfer();
    void cancelDuringBridgeWait();
    void finishFailureReportsCode();
    void finishTimeoutReportsNoResponse();
};

void TestUpgradePanel::initTestCase()
{
    qRegisterMetaType<protocol::AtFrame>("protocol::AtFrame");
    qRegisterMetaType<protocol::CiasFrame>("protocol::CiasFrame");
    qRegisterMetaType<transport::SerialState>("transport::SerialState");
}

/*
 * 标题、前置提示、说明与完成提示逐字对齐，提示用 warn 色 (FB-254)。
 * 参数：无。返回：无。
 */
void TestUpgradePanel::cardTextsMatchBaseline()
{
    pages::SerialBus bus;
    pages::UpgradePanel panel(&bus);

    QLabel *title = panel.findChild<QLabel *>(QStringLiteral("upgradeTitleLabel"));
    QVERIFY(title != nullptr);
    QCOMPARE(title->text(), QStringLiteral("US673 固件升级"));

    QLabel *needConnect = panel.findChild<QLabel *>(QStringLiteral("upgradeNeedConnectLabel"));
    QVERIFY(needConnect != nullptr);
    QCOMPARE(needConnect->text(), QStringLiteral("需先在『监视』页连接 ESP32"));
    QVERIFY2(needConnect->styleSheet().contains(widgets::theme::getColor(QStringLiteral("warn"))),
             qPrintable(needConnect->styleSheet()));

    QLabel *desc = panel.findChild<QLabel *>(QStringLiteral("upgradeDescriptionLabel"));
    QVERIFY(desc != nullptr);
    QCOMPARE(desc->text(),
             QStringLiteral("选 *_ota.bin，经 ESP32 原生USB 透传直连 US673 烧录 (CIAS OTA)"));

    QLabel *hint = panel.findChild<QLabel *>(QStringLiteral("upgradeFinishHint"));
    QVERIFY(hint != nullptr);
    QCOMPARE(hint->text(),
             QStringLiteral("完成后 US673 自动重启；若 30 秒内未重启，请断电重连后再核对版本号。"));

    QCOMPARE(statusText(panel), QStringLiteral("就绪"));
    QProgressBar *bar = panel.findChild<QProgressBar *>(QStringLiteral("upgradeProgressBar"));
    QVERIFY(bar != nullptr);
    QCOMPARE(bar->maximum(), 100);
    QCOMPARE(bar->value(), 0);
    QLabel *caption = panel.findChild<QLabel *>(QStringLiteral("upgradeProgressCaption"));
    QVERIFY(caption != nullptr);
    QCOMPARE(caption->text(), QStringLiteral("PC→US673"));
}

/*
 * 导航只有一个「US673 固件升级」标签且处于选中态，详情页只有一页 (serial_page.py:3445-3468)。
 * 参数：无。返回：无。
 */
void TestUpgradePanel::toolNavigationHasSingleTool()
{
    pages::SerialBus bus;
    pages::UpgradePanel panel(&bus);

    widgets::Chip *chip = panel.findChild<widgets::Chip *>(QStringLiteral("upgradeToolChip"));
    QVERIFY(chip != nullptr);
    QCOMPARE(chip->text(), QStringLiteral("US673 固件升级"));
    QVERIFY(chip->isActive());

    widgets::SectionTitle *title = panel.findChild<widgets::SectionTitle *>();
    QVERIFY(title != nullptr);
    QCOMPARE(title->text(), QStringLiteral("升级工具"));

    QStackedWidget *pages = panel.findChild<QStackedWidget *>(QStringLiteral("upgradeToolPages"));
    QVERIFY(pages != nullptr);
    QCOMPARE(pages->count(), 1);
    QCOMPARE(pages->currentIndex(), 0);
}

/*
 * 固件未选时显示占位文案与弱化色，选中后显示文件名并恢复正常色 (FB-255)。
 * 参数：无。返回：无。
 */
void TestUpgradePanel::firmwareLabelFollowsSelection()
{
    pages::SerialBus bus;
    pages::UpgradePanel panel(&bus);
    QLabel *label = panel.findChild<QLabel *>(QStringLiteral("upgradeFileLabel"));
    QVERIFY(label != nullptr);
    QCOMPARE(label->text(), QStringLiteral("(未选择 *_ota.bin)"));
    QVERIFY(label->styleSheet().contains(widgets::theme::getColor(QStringLiteral("muted"))));

    panel.setFirmwarePath(QStringLiteral("D:/fw/x/fw_ota.bin"));
    QCOMPARE(panel.firmwarePath(), QStringLiteral("D:/fw/x/fw_ota.bin"));
    QCOMPARE(label->text(), QStringLiteral("fw_ota.bin"));
    QVERIFY2(label->styleSheet().contains(widgets::theme::getColor(QStringLiteral("text"))),
             qPrintable(label->styleSheet()));

    panel.setFirmwarePath(QString());
    QCOMPARE(label->text(), QStringLiteral("(未选择 *_ota.bin)"));
}

/*
 * 阶段等待时长的默认值就是源码常量 (serial_page.py:220-221、3695、3726)。
 * 参数：无。返回：无。
 */
void TestUpgradePanel::timingDefaultsMatchSource()
{
    pages::SerialBus bus;
    pages::UpgradePanel panel(&bus);
    const pages::UpgradePanel::Timing timing = panel.timing();
    QCOMPARE(timing.responseTimeoutMs, 5000);
    QCOMPARE(timing.finishTimeoutMs, 120000);
    QCOMPARE(timing.bridgeSwitchMs, 300);
    QCOMPARE(timing.bridgeExitMs, 3000);
}

/*
 * 编译/烧录或产测在跑时拒绝升级，文案逐字一致且不发任何帧 (FB-257、FB-258)。
 * 参数：无。返回：无。
 */
void TestUpgradePanel::refusesWhenToolOrFactoryRuns()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    Rig rig;
    QVERIFY(rig.connectPort());
    rig.panel.setFirmwarePath(writeFirmware(dir, 10));

    QPushButton *start = rig.panel.findChild<QPushButton *>(QStringLiteral("startUpgradeButton"));
    QVERIFY(start != nullptr);

    rig.panel.setPortActivity(pages::UpgradePanel::PortActivity::Tool);
    start->click();
    QCOMPARE(statusText(rig.panel), QStringLiteral("!! 有编译/烧录任务在运行, 请稍候"));
    QVERIFY(!rig.panel.isRunning());

    rig.panel.setPortActivity(pages::UpgradePanel::PortActivity::Factory);
    start->click();
    QCOMPARE(statusText(rig.panel), QStringLiteral("!! 产测进行中, 请稍候"));
    QVERIFY(!rig.panel.isRunning());
    QVERIFY(rig.port.written().isEmpty());

    rig.panel.setPortActivity(pages::UpgradePanel::PortActivity::None);
}

/*
 * 未连接时拒绝升级 (FB-259)。
 * 参数：无。返回：无。
 */
void TestUpgradePanel::refusesWhenDisconnected()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    pages::SerialBus bus;
    pages::UpgradePanel panel(&bus);
    panel.setFirmwarePath(writeFirmware(dir, 10));

    QPushButton *start = panel.findChild<QPushButton *>(QStringLiteral("startUpgradeButton"));
    QVERIFY(start != nullptr);
    start->click();
    QCOMPARE(statusText(panel), QStringLiteral("!! 未连接, 无法升级 US673"));
    QVERIFY(!panel.isRunning());
}

/*
 * 未选固件或文件已不存在时拒绝升级 (FB-260)。
 * 参数：无。返回：无。
 */
void TestUpgradePanel::refusesWithoutFirmwareFile()
{
    Rig rig;
    QVERIFY(rig.connectPort());
    QPushButton *start = rig.panel.findChild<QPushButton *>(QStringLiteral("startUpgradeButton"));
    QVERIFY(start != nullptr);

    start->click();
    QCOMPARE(statusText(rig.panel), QStringLiteral("!! 请先选择 US673 固件 (*_ota.bin)"));
    QVERIFY(!rig.panel.isRunning());

    rig.panel.setFirmwarePath(QStringLiteral("D:/no/such/fw_ota.bin"));
    start->click();
    QCOMPARE(statusText(rig.panel), QStringLiteral("!! 请先选择 US673 固件 (*_ota.bin)"));
    QVERIFY(!rig.panel.isRunning());
    QVERIFY(rig.port.written().isEmpty());
}

/*
 * 空固件拒绝，且不写进入桥接的帧、不发 OTA_START (FB-266)。
 * 参数：无。返回：无。
 */
void TestUpgradePanel::refusesEmptyFirmware()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    Rig rig;
    QVERIFY(rig.connectPort());
    rig.panel.setFirmwarePath(writeFirmware(dir, 0));

    QPushButton *start = rig.panel.findChild<QPushButton *>(QStringLiteral("startUpgradeButton"));
    QVERIFY(start != nullptr);
    start->click();

    QCOMPARE(statusText(rig.panel), QStringLiteral("固件为空"));
    QVERIFY(!rig.panel.isRunning());
    /* 源码收尾时仍会写退出魔术字（端口开着就写），但绝不会发进入桥接与 OTA 帧。 */
    QCOMPARE(rig.port.written(), QByteArray::fromHex("5E713DB00BE11799"));
    QCOMPARE(countCiasFrames(rig.port.written(), 0x0501), 0);
    QVERIFY(hasLogLine(rig.bus, QStringLiteral("=== US673 串口透传升级结束 (失败/中止) ===")));
}

/*
 * 超过 2 MiB 的固件拒绝，文案带上实际大小与上限 (FB-267)。
 * 参数：无。返回：无。
 */
void TestUpgradePanel::refusesOversizeFirmware()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    Rig rig;
    QVERIFY(rig.connectPort());
    rig.panel.setFirmwarePath(writeFirmware(dir, 2 * 1024 * 1024 + 1));

    QPushButton *start = rig.panel.findChild<QPushButton *>(QStringLiteral("startUpgradeButton"));
    QVERIFY(start != nullptr);
    start->click();

    QCOMPARE(statusText(rig.panel), QStringLiteral("固件 2097153B 超上限 2097152B"));
    QVERIFY(!rig.panel.isRunning());
    QCOMPARE(countCiasFrames(rig.port.written(), 0x0501), 0);
    QVERIFY(!rig.port.written().contains(protocol::buildAtFrame(0x0F0B)));
}

/*
 * 固件读不出来（这里是目录）按失败收尾，不发桥接帧 (FB-265)。
 * 参数：无。返回：无。
 */
void TestUpgradePanel::refusesUnreadableFirmware()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    Rig rig;
    QVERIFY(rig.connectPort());
    /* 目录能通过「文件存在」这道校验，但 QFile 打不开，正好走到读文件失败分支。 */
    rig.panel.setFirmwarePath(dir.path());

    QPushButton *start = rig.panel.findChild<QPushButton *>(QStringLiteral("startUpgradeButton"));
    QVERIFY(start != nullptr);
    start->click();

    QVERIFY2(statusText(rig.panel).startsWith(QStringLiteral("读文件失败: ")),
             qPrintable(statusText(rig.panel)));
    QVERIFY(!rig.panel.isRunning());
    QVERIFY(!rig.port.written().contains(protocol::buildAtFrame(0x0F0B)));
}

/*
 * 设备报 FAIL 立即中止，不再重发分片 (FB-275)。
 * 参数：无。返回：无。
 */
void TestUpgradePanel::deviceFailAborts()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    Rig rig;
    QVERIFY(rig.connectPort());
    rig.panel.setTiming({1000, 1000, 5, 5});
    rig.panel.setFirmwarePath(writeFirmware(dir, 10));

    QPushButton *start = rig.panel.findChild<QPushButton *>(QStringLiteral("startUpgradeButton"));
    QVERIFY(start != nullptr);
    start->click();
    QVERIFY(waitForCiasFrames(rig.port, 0x0501, 1));
    rig.port.feed(protocol::buildCiasFrame(0x0501));
    QVERIFY(waitForCiasFrames(rig.port, 0x0502, 1));

    rig.port.feed(protocol::buildCiasFrame(0x050F));
    QVERIFY(QTest::qWaitFor([&rig]()
    {
        return !rig.panel.isRunning();
    }, 3000));
    QCOMPARE(statusText(rig.panel), QStringLiteral("US673 报告 FAIL"));
    QTest::qWait(100);
    QCOMPARE(countCiasFrames(rig.port.written(), 0x0502), 1);
}

/*
 * 取消：写监视日志、状态行变「已取消」、不再发分片、按钮复位、活动信号回到 false (FB-261、FB-272)。
 * 参数：无。返回：无。
 */
void TestUpgradePanel::cancelStopsTransfer()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    Rig rig;
    QVERIFY(rig.connectPort());
    rig.panel.setTiming({1000, 1000, 5, 5});
    rig.panel.setFirmwarePath(writeFirmware(dir, 2040));
    QSignalSpy activeSpy(&rig.panel, &pages::UpgradePanel::upgradeActiveChanged);

    QPushButton *start = rig.panel.findChild<QPushButton *>(QStringLiteral("startUpgradeButton"));
    QPushButton *cancel = rig.panel.findChild<QPushButton *>(QStringLiteral("cancelUpgradeButton"));
    QVERIFY(start != nullptr && cancel != nullptr);
    start->click();
    QVERIFY(waitForCiasFrames(rig.port, 0x0501, 1));
    rig.port.feed(protocol::buildCiasFrame(0x0501));
    QVERIFY(waitForCiasFrames(rig.port, 0x0502, 1));

    cancel->click();
    QVERIFY(hasLogLine(rig.bus, QStringLiteral("=== 请求取消 US673 升级 ===")));
    QVERIFY(QTest::qWaitFor([&rig]()
    {
        return !rig.panel.isRunning();
    }, 3000));
    QCOMPARE(statusText(rig.panel), QStringLiteral("已取消"));
    QVERIFY(start->isEnabled());
    QVERIFY(!cancel->isEnabled());
    QTest::qWait(100);
    QCOMPARE(countCiasFrames(rig.port.written(), 0x0502), 1);
    /* 取消也是一条结束出口：活动信号必须回到 false。 */
    QCOMPARE(activeSpy.count(), 2);
    QCOMPARE(activeSpy.at(0).at(0).toBool(), true);
    QCOMPARE(activeSpy.at(1).at(0).toBool(), false);
}

/*
 * 进桥接的 0.3 秒里点取消：不再发 OTA_START，状态行「已取消」(FB-272)。
 * 参数：无。返回：无。
 */
void TestUpgradePanel::cancelDuringBridgeWait()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    Rig rig;
    QVERIFY(rig.connectPort());
    rig.panel.setTiming({1000, 1000, 200, 5});
    rig.panel.setFirmwarePath(writeFirmware(dir, 10));

    QPushButton *start = rig.panel.findChild<QPushButton *>(QStringLiteral("startUpgradeButton"));
    QPushButton *cancel = rig.panel.findChild<QPushButton *>(QStringLiteral("cancelUpgradeButton"));
    QVERIFY(start != nullptr && cancel != nullptr);
    start->click();
    cancel->click();

    QCOMPARE(statusText(rig.panel), QStringLiteral("已取消"));
    QVERIFY(QTest::qWaitFor([&rig]()
    {
        return !rig.panel.isRunning();
    }, 3000));
    QCOMPARE(countCiasFrames(rig.port.written(), 0x0501), 0);
}

/*
 * DATA_FINISH 阶段收到非成功响应：状态行带上响应码 (FB-278)。
 * 参数：无。返回：无。
 */
void TestUpgradePanel::finishFailureReportsCode()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    Rig rig;
    QVERIFY(rig.connectPort());
    rig.panel.setTiming({1000, 1000, 5, 5});
    rig.panel.setFirmwarePath(writeFirmware(dir, 10));

    QPushButton *start = rig.panel.findChild<QPushButton *>(QStringLiteral("startUpgradeButton"));
    QVERIFY(start != nullptr);
    start->click();
    QVERIFY(waitForCiasFrames(rig.port, 0x0501, 1));
    rig.port.feed(protocol::buildCiasFrame(0x0501));
    QVERIFY(waitForCiasFrames(rig.port, 0x0502, 1));
    rig.port.feed(protocol::buildCiasFrame(0x0514, littleEndian32(0)));
    QVERIFY(waitForCiasFrames(rig.port, 0x0515, 1));

    rig.port.feed(protocol::buildCiasFrame(0x050F));
    QVERIFY(waitForStatus(rig.panel, QStringLiteral("升级失败/超时 (resp=0x50f)")));
    QVERIFY(QTest::qWaitFor([&rig]()
    {
        return !rig.panel.isRunning();
    }, 3000));
}

/*
 * DATA_FINISH 阶段完全没响应：状态行写 (resp=None) (FB-278)。
 * 参数：无。返回：无。
 */
void TestUpgradePanel::finishTimeoutReportsNoResponse()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    Rig rig;
    QVERIFY(rig.connectPort());
    rig.panel.setTiming({1000, 1000, 5, 5});
    rig.panel.setFirmwarePath(writeFirmware(dir, 10));

    QPushButton *start = rig.panel.findChild<QPushButton *>(QStringLiteral("startUpgradeButton"));
    QVERIFY(start != nullptr);
    start->click();
    QVERIFY(waitForCiasFrames(rig.port, 0x0501, 1));
    rig.port.feed(protocol::buildCiasFrame(0x0501));
    QVERIFY(waitForCiasFrames(rig.port, 0x0502, 1));
    /* 把收尾等待压到 10 毫秒，再确认最后一片，进入 DATA_FINISH 阶段后不再喂任何回包。 */
    rig.panel.setTiming({1000, 10, 5, 5});
    rig.port.feed(protocol::buildCiasFrame(0x0514, littleEndian32(0)));
    QVERIFY(waitForCiasFrames(rig.port, 0x0515, 1));

    QVERIFY(waitForStatus(rig.panel, QStringLiteral("升级失败/超时 (resp=None)")));
    QVERIFY(QTest::qWaitFor([&rig]()
    {
        return !rig.panel.isRunning();
    }, 3000));
}

QTEST_MAIN(TestUpgradePanel)
#include "test_upgrade_panel.moc"
