#include <QProgressBar>
#include <QPushButton>

#include "upgrade_panel_harness.h"

/*
 * 升级页 LOTA 协议用例（offscreen 平台）：进入桥接帧、OTA_START 握手、逐片确认与进度、
 * 校验错重传、100 次重试上限、CIAS 抽帧容错。
 * 界面文案、前置校验、取消与失败收尾的用例在 test_upgrade_panel.cpp。
 * 覆盖 FB-268、FB-270、FB-271、FB-273、FB-274、FB-276、FB-277、FB-280、FB-282。
 */
class TestUpgradePanelLota : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void startWritesBridgeFrameAndDisablesButtons();
    void handshakeRetriesThreeTimesThenFails();
    void ackDrivesProgressAndCompletes();
    void checksumErrorResendsSamePacket();
    void singlePacketStopsAfterHundredAttempts();
    void ignoresNonOtaAndJunkBytes();
};

void TestUpgradePanelLota::initTestCase()
{
    qRegisterMetaType<protocol::AtFrame>("protocol::AtFrame");
    qRegisterMetaType<protocol::CiasFrame>("protocol::CiasFrame");
    qRegisterMetaType<transport::SerialState>("transport::SerialState");
}

/*
 * 开始升级：写 9 字节进入桥接帧、按钮切换、进度归零，随后发 OTA_START (FB-256、FB-268、FB-270)。
 * 参数：无。返回：无。
 */
void TestUpgradePanelLota::startWritesBridgeFrameAndDisablesButtons()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    Rig rig;
    QVERIFY(rig.connectPort());
    rig.panel.setFirmwarePath(writeFirmware(dir, 10));
    QSignalSpy activeSpy(&rig.panel, &pages::UpgradePanel::upgradeActiveChanged);

    QPushButton *start = rig.panel.findChild<QPushButton *>(QStringLiteral("startUpgradeButton"));
    QPushButton *cancel = rig.panel.findChild<QPushButton *>(QStringLiteral("cancelUpgradeButton"));
    QProgressBar *bar = rig.panel.findChild<QProgressBar *>(QStringLiteral("upgradeProgressBar"));
    QVERIFY(start != nullptr && cancel != nullptr && bar != nullptr);

    start->click();
    QVERIFY(rig.panel.isRunning());
    QVERIFY(!start->isEnabled());
    QVERIFY(cancel->isEnabled());
    QCOMPARE(bar->value(), 0);
    QCOMPARE(activeSpy.count(), 1);
    QCOMPARE(activeSpy.at(0).at(0).toBool(), true);

    QVERIFY(QTest::qWaitFor([&rig]()
    {
        return rig.port.written().size() >= protocol::kCiasHeaderSize;
    }, 3000));
    QCOMPARE(rig.port.written().left(9), protocol::buildAtFrame(0x0F0B));

    QVERIFY(waitForCiasFrames(rig.port, 0x0501, 1));
    QByteArray startPayload;
    QVERIFY(findCiasPayload(rig.port.written(), 0x0501, 0, &startPayload));
    QCOMPARE(startPayload, littleEndian32(10));
    QCOMPARE(statusText(rig.panel), QStringLiteral("OTA_START size=10"));
    /* 状态行同时镜像到监视页 (FB-263)。 */
    QVERIFY(hasLogLine(rig.bus, QStringLiteral(">> US673: OTA_START size=10")));
}

/*
 * 三次握手都超时后按失败收尾，正好写了三次 OTA_START，活动信号回到 false (FB-270、FB-271)。
 * 参数：无。返回：无。
 */
void TestUpgradePanelLota::handshakeRetriesThreeTimesThenFails()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    Rig rig;
    QVERIFY(rig.connectPort());
    rig.panel.setTiming({10, 10, 5, 5});
    rig.panel.setFirmwarePath(writeFirmware(dir, 10));
    QSignalSpy activeSpy(&rig.panel, &pages::UpgradePanel::upgradeActiveChanged);

    QPushButton *start = rig.panel.findChild<QPushButton *>(QStringLiteral("startUpgradeButton"));
    QVERIFY(start != nullptr);
    start->click();

    QVERIFY(waitForStatus(rig.panel, QStringLiteral("OTA_START 无响应 (桥接/US673 未就绪)"), 5000));
    QCOMPARE(countCiasFrames(rig.port.written(), 0x0501), 3);
    QVERIFY(QTest::qWaitFor([&rig]()
    {
        return !rig.panel.isRunning();
    }, 3000));
    QVERIFY(start->isEnabled());
    QVERIFY(hasLogLine(rig.bus, QStringLiteral("=== US673 串口透传升级结束 (失败/中止) ===")));
    /* 失败也是一条结束出口：活动信号必须回到 false。 */
    QCOMPARE(activeSpy.count(), 2);
    QCOMPARE(activeSpy.at(1).at(0).toBool(), false);
}

/*
 * 逐片确认推进度、末尾 DATA_FINISH 成功置 100，退出桥接后切回文本模式 (FB-273、FB-277、FB-280)。
 * 参数：无。返回：无。
 */
void TestUpgradePanelLota::ackDrivesProgressAndCompletes()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    Rig rig;
    QVERIFY(rig.connectPort());
    rig.panel.setTiming({1000, 1000, 5, 20});
    rig.panel.setFirmwarePath(writeFirmware(dir, 2040));
    QProgressBar *bar = rig.panel.findChild<QProgressBar *>(QStringLiteral("upgradeProgressBar"));
    QVERIFY(bar != nullptr);
    QSignalSpy activeSpy(&rig.panel, &pages::UpgradePanel::upgradeActiveChanged);

    QPushButton *start = rig.panel.findChild<QPushButton *>(QStringLiteral("startUpgradeButton"));
    QVERIFY(start != nullptr);
    start->click();
    QVERIFY(waitForCiasFrames(rig.port, 0x0501, 1));
    rig.port.feed(protocol::buildCiasFrame(0x0501));

    QVERIFY(waitForCiasFrames(rig.port, 0x0502, 1));
    QByteArray firstPacket;
    QVERIFY(findCiasPayload(rig.port.written(), 0x0502, 0, &firstPacket));
    QCOMPARE(firstPacket.size(), 4 + 1020);
    QCOMPARE(firstPacket.left(4), littleEndian32(0));
    QCOMPARE(statusText(rig.panel), QStringLiteral("US673 确认 OTA_START, 传输中…"));

    rig.port.feed(protocol::buildCiasFrame(0x0514, littleEndian32(0)));
    QVERIFY(QTest::qWaitFor([bar]()
    {
        return bar->value() == 50;
    }, 3000));

    QVERIFY(waitForCiasFrames(rig.port, 0x0502, 2));
    QByteArray secondPacket;
    QVERIFY(findCiasPayload(rig.port.written(), 0x0502, 1, &secondPacket));
    QCOMPARE(secondPacket.left(4), littleEndian32(1));

    rig.port.feed(protocol::buildCiasFrame(0x0514, littleEndian32(1)));
    QVERIFY(waitForCiasFrames(rig.port, 0x0515, 1));
    QCOMPARE(statusText(rig.panel), QStringLiteral("发送 DATA_FINISH, 等待 US673 校验…"));

    rig.port.feed(protocol::buildCiasFrame(0x0503));
    QVERIFY(QTest::qWaitFor([&rig]()
    {
        return !rig.panel.isRunning();
    }, 3000));
    QCOMPARE(bar->value(), 100);
    QCOMPARE(statusText(rig.panel), QStringLiteral("US673 升级成功! 设备将重启"));
    QVERIFY(hasLogLine(rig.bus, QStringLiteral("=== US673 串口透传升级结束 (成功) ===")));
    QVERIFY(rig.port.written().contains(QByteArray::fromHex("5E713DB00BE11799")));
    /* 成功出口：活动信号先 true 后 false，各一次。 */
    QCOMPARE(activeSpy.count(), 2);
    QCOMPARE(activeSpy.at(1).at(0).toBool(), false);

    /* 收尾把切帧方式换回文本：等切换事件落到工作线程后再喂一行 ESP32 日志。 */
    QTest::qWait(100);
    rig.port.feed(QByteArray("I (7) back to text\r\n"));
    QVERIFY(QTest::qWaitFor([&rig]()
    {
        return hasLogLine(rig.bus, QStringLiteral("I (7) back to text"));
    }, 3000));
}

/*
 * 校验错重发同一片，序号不前移 (FB-274)。
 * 参数：无。返回：无。
 */
void TestUpgradePanelLota::checksumErrorResendsSamePacket()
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

    rig.port.feed(protocol::buildCiasFrame(0x0513));
    QVERIFY(waitForCiasFrames(rig.port, 0x0502, 2));
    QByteArray resent;
    QVERIFY(findCiasPayload(rig.port.written(), 0x0502, 1, &resent));
    QCOMPARE(resent.left(4), littleEndian32(0));

    rig.port.feed(protocol::buildCiasFrame(0x0514, littleEndian32(0)));
    QVERIFY(waitForCiasFrames(rig.port, 0x0515, 1));
}

/*
 * 同一片最多发 100 次，然后按「重试 100 次失败」中止 (FB-276)。
 * 参数：无。返回：无。
 */
void TestUpgradePanelLota::singlePacketStopsAfterHundredAttempts()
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

    /* 握手已经过去，把单帧超时压到 2 毫秒，让 100 次重试在百毫秒级跑完。 */
    rig.panel.setTiming({2, 2, 5, 5});
    QVERIFY(waitForStatus(rig.panel, QStringLiteral("seq=0 重试 100 次失败"), 8000));
    QCOMPARE(countCiasFrames(rig.port.written(), 0x0502), 100);
    QVERIFY(QTest::qWaitFor([&rig]()
    {
        return !rig.panel.isRunning();
    }, 3000));
}

/*
 * 抽帧容错：magic 前的杂字节、假 magic、非 OTA 命令帧都不影响升级流程 (FB-282)。
 * 参数：无。返回：无。
 */
void TestUpgradePanelLota::ignoresNonOtaAndJunkBytes()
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

    /* 三字节杂字节 + 一帧非 OTA 命令的 CIAS 帧：都不该被当成 OTA 回包。 */
    rig.port.feed(QByteArray("\x01\x02\x03", 3) + protocol::buildCiasFrame(0x0600));
    QTest::qWait(100);
    QCOMPARE(countCiasFrames(rig.port.written(), 0x0502), 0);

    /* 假 magic 且长度 0xFFFF：抽帧器跳 1 字节重找，后面的合法 OTA_START 仍要认出来。 */
    QByteArray fakeMagic = QByteArray::fromHex("A5A55A5A") + QByteArray(12, '\0');
    fakeMagic[8] = static_cast<char>(0xFF);
    fakeMagic[9] = static_cast<char>(0xFF);
    rig.port.feed(fakeMagic + protocol::buildCiasFrame(0x0501));
    QVERIFY(waitForCiasFrames(rig.port, 0x0502, 1));
}

QTEST_MAIN(TestUpgradePanelLota)
#include "test_upgrade_panel_lota.moc"
