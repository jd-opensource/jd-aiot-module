#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QtTest>

#include "factory_panel_harness.h"

/*
 * 产测页界面单测：初值、配置读写、启动校验与恢复出厂按钮（序列流程见 test_factory_panel_flow.cpp）。
 * 依赖夹具 factory_panel_harness.h；基线：FB-204..FB-216、FB-228..FB-232、FB-234、FB-251..FB-253。
 */
using namespace factorytest;

class TestFactoryPanel : public QObject
{
    Q_OBJECT

private slots:
    void panelBuildMatchesBaseline();
    void configLoadsAndSaves();
    void saveConfigFailureLogsNotice();
    void startRejectsBadWifi();
    void startAndResetWithoutPortWarn();
    void resetSendsFactoryFrame();
};
/*
 * 界面初值逐项对齐源码 (FB-206、FB-210、FB-211、FB-212、FB-213、FB-214、FB-215、FB-216)。
 * 参数：无。返回：无。
 */
void TestFactoryPanel::panelBuildMatchesBaseline()
{
    Harness harness;

    QCOMPARE(harness.startButton()->text(), QStringLiteral("启动产测"));
    QCOMPARE(harness.verdictLabel()->text(), QStringLiteral("未测试"));
    /* 徽章宽 8 字符：最小宽与最大宽相等即固定宽 (FB-206)。 */
    QVERIFY(harness.verdictLabel()->width() > 0);
    QVERIFY2(harness.verdictLabel()->minimumWidth() == harness.verdictLabel()->maximumWidth(),
             "总判定徽章是固定宽度");
    QCOMPARE(harness.okButton()->text(), QStringLiteral("✓ 正常"));
    QVERIFY2(!harness.okButton()->isEnabled(), "人工判定按钮构造时必须是灰的");
    QCOMPARE(harness.ngButton()->text(), QStringLiteral("✗ 异常"));
    QVERIFY2(!harness.ngButton()->isEnabled(), "人工判定按钮构造时必须是灰的");
    QCOMPARE(harness.resetButton()->text(), QStringLiteral("恢复出厂设置"));
    QCOMPARE(harness.summaryLabel()->text(), QStringLiteral("版本 —  ·  WiFi —"));
    QCOMPARE(harness.hintLabel()->text(), QStringLiteral("(回环步骤时启用)"));
    QCOMPARE(harness.ssidEdit()->text(), QString());
    QCOMPARE(harness.pwdEdit()->text(), QString());
    QVERIFY2(harness.pwdEdit()->echoMode() == QLineEdit::Normal, "密码框按源码不掩码");

    const QStringList keys{QStringLiteral("version"), QStringLiteral("enter"),
                           QStringLiteral("wifi_send"), QStringLiteral("wifi_conn"),
                           QStringLiteral("loop")};
    const QStringList names{QStringLiteral("① 固件版本"), QStringLiteral("② 进入产测"),
                            QStringLiteral("③ 下发 WiFi"), QStringLiteral("④ WiFi 连接"),
                            QStringLiteral("⑤ 回环 (MIC+SPK)")};
    for (int index = 0; index < keys.size(); ++index)
    {
        QVERIFY2(harness.stepName(keys.at(index)) != nullptr, qPrintable(keys.at(index)));
        QCOMPARE(harness.stepName(keys.at(index))->text(), names.at(index));
        QCOMPARE(harness.stepLabel(keys.at(index))->text(), QStringLiteral("—"));
    }

    QVERIFY(harness.logView() != nullptr);
    QVERIFY2(harness.logView()->isReadOnly(), "产测日志只读");
    QLabel *logTitle = harness.panel().findChild<QLabel *>(QStringLiteral("factoryLogTitle"));
    QVERIFY(logTitle != nullptr);
    QCOMPARE(logTitle->text(), QStringLiteral("产测日志"));
}
/*
 * 配置读写：有文件时回填两框、缺文件静默留空、启动产测时写回（ssid 去空格、密码原值）
 * (FB-204、FB-205、FB-234)。
 * 参数：无。返回：无。
 */
void TestFactoryPanel::configLoadsAndSaves()
{
    Harness harness;
    QVERIFY(harness.waitOpen());

    /* 预置一份配置后再读：两框按文件中两个键回填。 */
    settings::FactoryConfig preset;
    preset.wifiSsid = QStringLiteral("AP1");
    preset.wifiPassword = QStringLiteral("pw1");
    QString error;
    QVERIFY(settings::saveFactoryConfig(harness.configFile(), preset, &error));
    harness.panel().loadConfig();
    QCOMPARE(harness.ssidEdit()->text(), QStringLiteral("AP1"));
    QCOMPARE(harness.pwdEdit()->text(), QStringLiteral("pw1"));

    /* 配置文件不存在：留空且不弹窗。 */
    harness.panel().setConfigFile(harness.configFile() + QStringLiteral(".missing"));
    harness.panel().loadConfig();
    QCOMPARE(harness.ssidEdit()->text(), QString());
    QCOMPARE(harness.pwdEdit()->text(), QString());
    QCOMPARE(harness.panel().lastNotice(), QString());

    /* 启动一次：ssid 去首尾空格、密码原值写回文件。 */
    harness.panel().setConfigFile(harness.configFile());
    harness.fillWifi(QStringLiteral(" ap "), QStringLiteral("p w "));
    harness.startButton()->click();
    QVERIFY(harness.panel().isTestRunning());
    QVERIFY(harness.waitForFrame(0x0F03));

    settings::FactoryConfig written;
    QVERIFY(settings::loadFactoryConfig(harness.configFile(), &written, &error));
    QCOMPARE(written.wifiSsid, QStringLiteral("ap"));
    /* 密码原值写回，首尾空格保留 (FB-205、FB-208)。 */
    QCOMPARE(written.wifiPassword, QStringLiteral("p w "));

    /* 让这一轮尽快收尾，别让装置析构时干等回包超时。 */
    harness.reply(0x8F03, QByteArrayLiteral("1.0.0"));
    QTRY_COMPARE(harness.verdictLabel()->text(), QStringLiteral("FAIL"));
    QTRY_COMPARE(harness.startButton()->text(), QStringLiteral("启动产测"));
}
/*
 * 配置写不进文件时只在监视日志提示，不弹窗、不打断产测 (FB-205)。
 * 参数：无。返回：无。
 */
void TestFactoryPanel::saveConfigFailureLogsNotice()
{
    Harness harness;
    QVERIFY(harness.waitOpen());

    /* 把配置路径指到「父路径是个文件」的位置，写文件必然失败。 */
    const QString blockerPath = harness.configFile() + QStringLiteral(".blocker");
    QFile blocker(blockerPath);
    QVERIFY(blocker.open(QIODevice::WriteOnly));
    blocker.close();
    harness.panel().setConfigFile(blockerPath + QStringLiteral("/factory_config.json"));

    harness.fillWifi(QStringLiteral("ap"), QStringLiteral("pw"));
    harness.startButton()->click();
    QVERIFY2(harness.panel().isTestRunning(), "写配置失败不打断产测");
    QCOMPARE(harness.panel().lastNotice(), QString());
    QVERIFY2(QTest::qWaitFor([&harness]()
    {
        return hasLineStartingWith(harness.bus().logBuffer(),
                                   QStringLiteral("!! 保存产测配置失败: "));
    }, 2000), "监视日志里没有保存失败提示");

    /* 收掉这一轮，避免析构时干等回包超时。 */
    harness.panel().abortRunningTest();
    QTRY_COMPARE_WITH_TIMEOUT(harness.verdictLabel()->text(), QStringLiteral("FAIL"), 8000);
}
/*
 * 启动校验：空值、超长逐条拦下且不改按钮文案 (FB-228、FB-229、FB-230)。
 * 参数：无。返回：无。
 */
void TestFactoryPanel::startRejectsBadWifi()
{
    Harness harness;

    harness.fillWifi(QStringLiteral("   "), QString());
    harness.startButton()->click();
    QCOMPARE(harness.panel().lastNotice(), QStringLiteral("产测|请先填写 WiFi 名和密码"));
    QVERIFY(!harness.panel().isTestRunning());
    QCOMPARE(harness.startButton()->text(), QStringLiteral("启动产测"));

    harness.fillWifi(QString(32, QLatin1Char('a')), QStringLiteral("pw"));
    harness.startButton()->click();
    QCOMPARE(harness.panel().lastNotice(), QStringLiteral("产测|WiFi 名超长 (UTF-8 最多 31 字节)"));

    harness.fillWifi(QStringLiteral("ap"), QString(64, QLatin1Char('p')));
    harness.startButton()->click();
    QCOMPARE(harness.panel().lastNotice(), QStringLiteral("产测|WiFi 密码超长 (最多 63 字节)"));

    /* 31 与 63 字节放行，接着卡在「串口未连接」这一条 (FB-232)。 */
    harness.fillWifi(QString(31, QLatin1Char('a')), QString(63, QLatin1Char('p')));
    harness.startButton()->click();
    QCOMPARE(harness.panel().lastNotice(), QStringLiteral("产测|串口未连接, 请先在调试界面连接设备"));
    QVERIFY(!harness.panel().isTestRunning());
    QVERIFY(harness.port().written().isEmpty());
}
/*
 * 未连接串口时：启动与恢复出厂都被拦下，不下发任何帧 (FB-232、FB-251)。
 * 参数：无。返回：无。
 */
void TestFactoryPanel::startAndResetWithoutPortWarn()
{
    Harness harness;

    harness.fillWifi(QStringLiteral("ap"), QStringLiteral("pw"));
    harness.startButton()->click();
    QCOMPARE(harness.panel().lastNotice(), QStringLiteral("产测|串口未连接, 请先在调试界面连接设备"));
    QCOMPARE(harness.startButton()->text(), QStringLiteral("启动产测"));

    harness.resetButton()->click();
    QCOMPARE(harness.panel().lastNotice(),
             QStringLiteral("恢复出厂|串口未连接, 请先在调试界面连接设备"));
    QVERIFY(harness.port().written().isEmpty());
}
/*
 * 恢复出厂：确认后下发单帧 0x0203，并写监视日志 (FB-212、FB-253)。
 * 参数：无。返回：无。
 */
void TestFactoryPanel::resetSendsFactoryFrame()
{
    Harness harness;
    QVERIFY(harness.waitOpen());

    QCOMPARE(harness.panel().lastNotice(), QString());
    harness.resetButton()->click();

    /* 单测里确认框按「是」处理，也没人点「否」：这里只验下发那一半。 */
    QCOMPARE(harness.panel().lastNotice(),
             QStringLiteral("恢复出厂设置|将向设备下发恢复出厂 (0x0203), 设备会立即重启并清除配置。\n"
                            "确认执行?"));
    QVERIFY(QTest::qWaitFor([&harness]()
    {
        return frameCount(harness.port().written(), 0x0203) == 1;
    }, 2000));
    QCOMPARE(lastPayload(harness.port().written(), 0x0203), QByteArray());
    QVERIFY(QTest::qWaitFor([&harness]()
    {
        return hasLine(harness.bus().logBuffer(),
                       QStringLiteral("=== 已下发恢复出厂设置 (0203), 设备将重启 ==="));
    }, 2000));
    /* 恢复出厂不等回包，设备重启后自己回来。 */
    QCOMPARE(frameCount(harness.port().written(), 0x0203), 1);
}

QTEST_MAIN(TestFactoryPanel)
#include "test_factory_panel.moc"
