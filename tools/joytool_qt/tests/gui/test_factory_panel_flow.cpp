#include <QRegularExpression>
#include <QSignalSpy>
#include <QtTest>

#include "factory_panel_harness.h"

/*
 * 产测序列流程单测：五步顺序、版本门槛、各步失败、WiFi 状态收敛、人工判定、取消中止、恢复出厂帧。
 * 依赖夹具 factory_panel_harness.h；基线：FB-209..FB-211、FB-217..FB-227、FB-235..FB-250。
 */
using namespace factorytest;

class TestFactoryPanelFlow : public QObject
{
    Q_OBJECT

private slots:
    void fullSequencePasses();
    void oldVersionTerminates();
    void unparsableVersionTerminates();
    void enterFailureTerminates();
    void wifiFailureStillRunsLoop();
    void wifiPollContinuesOnTransientStatuses();
    void manualAbnormalFails();
    void cancelRequestsStop();
    void abortRunningTestStopsSequence();
    void wifiPollStopsWhenDeviceGoesOffline();
};
/*
 * 一整轮通过：五步顺序、下发帧、逐项文案、汇总行、人工确认与终判
 * (FB-209、FB-215、FB-219、FB-220、FB-222、FB-223、FB-224、FB-225、FB-237、FB-238、FB-241、
 *  FB-242、FB-243、FB-245、FB-246、FB-248、FB-249)。
 * 参数：无。返回：无。
 */
void TestFactoryPanelFlow::fullSequencePasses()
{
    Harness harness;
    QVERIFY(harness.waitOpen());
    QSignalSpy runSpy(&harness.panel(), SIGNAL(testRunningChanged(bool)));
    harness.fillWifi(QStringLiteral(" ap "), QStringLiteral("p w "));
    harness.startButton()->click();
    QVERIFY(harness.panel().isTestRunning());
    QCOMPARE(runSpy.count(), 1);
    QCOMPARE(runSpy.at(0).at(0).toBool(), true);
    QCOMPARE(harness.startButton()->text(), QStringLiteral("停止产测"));
    QCOMPARE(harness.verdictLabel()->text(), QStringLiteral("测试中…"));
    QVERIFY(harness.logView()->toPlainText().isEmpty());

    /* ① 0F03 读版本。 */
    QVERIFY(harness.waitForFrame(0x0F03));
    /* 事件经 50ms 定时器落地，这里等到「查询中…」出现再喂回包。 */
    QTRY_COMPARE(harness.stepLabel(QStringLiteral("version"))->text(), QStringLiteral("查询中…"));
    harness.reply(0x8F03, QByteArrayLiteral("V2.1.1"));
    QTRY_COMPARE(harness.stepLabel(QStringLiteral("version"))->text(), QStringLiteral("V2.1.1"));
    QCOMPARE(harness.summaryLabel()->text(), QStringLiteral("版本 V2.1.1  ·  WiFi —"));

    /* ② 0F01 进入产测。 */
    QVERIFY(harness.waitForFrame(0x0F01));
    harness.reply(0x8F01, QByteArray(1, 0));
    QTRY_COMPARE(harness.stepLabel(QStringLiteral("enter"))->text(), QStringLiteral("OK"));
    /* 汇总行只随 version、wifi_conn 两行变 (FB-220)。 */
    QCOMPARE(harness.summaryLabel()->text(), QStringLiteral("版本 V2.1.1  ·  WiFi —"));

    /* ③ 0F02 下发 WiFi：payload = [len][ssid][len][pwd]，ssid 去空格、密码原值连空格一起发。 */
    QVERIFY(harness.waitForFrame(0x0F02));
    QByteArray expected;
    expected.append(static_cast<char>(0x02));
    expected.append(QByteArrayLiteral("ap"));
    expected.append(static_cast<char>(0x04));
    expected.append(QByteArrayLiteral("p w "));
    QCOMPARE(lastPayload(harness.port().written(), 0x0F02), expected);
    harness.reply(0x8F02, QByteArray(1, 0));
    QTRY_COMPARE(harness.stepLabel(QStringLiteral("wifi_send"))->text(), QStringLiteral("OK"));

    /* ④ 0F04 轮询 WiFi，回包 0 表示已连接。 */
    QVERIFY(harness.waitForFrame(0x0F04));
    harness.reply(0x8F04, QByteArray(1, 0));
    QTRY_COMPARE(harness.stepLabel(QStringLiteral("wifi_conn"))->text(), QStringLiteral("已连接"));
    QCOMPARE(harness.summaryLabel()->text(), QStringLiteral("版本 V2.1.1  ·  WiFi 已连接"));

    /* ⑤ 0F06 回环，payload 3 启动，然后等人工确认。 */
    QVERIFY(harness.waitForFrame(0x0F06));
    QCOMPARE(lastPayload(harness.port().written(), 0x0F06), QByteArray(1, 0x03));
    harness.reply(0x8F06, QByteArray(1, 0));
    QTRY_VERIFY(harness.okButton()->isEnabled());
    QVERIFY(harness.ngButton()->isEnabled());
    QCOMPARE(harness.hintLabel()->text(),
             QStringLiteral("对 MIC 说话是否有回放? 点 正常 / 异常"));
    QCOMPARE(harness.stepLabel(QStringLiteral("loop"))->text(),
             QStringLiteral("回环, 请对 MIC 说话"));

    harness.okButton()->click();
    QTRY_COMPARE(harness.stepLabel(QStringLiteral("loop"))->text(), QStringLiteral("正常"));
    QVERIFY(!harness.okButton()->isEnabled());
    QVERIFY(!harness.ngButton()->isEnabled());
    QCOMPARE(harness.hintLabel()->text(), QString());
    QCOMPARE(harness.verdictLabel()->text(), QStringLiteral("PASS"));
    QTRY_COMPARE(harness.startButton()->text(), QStringLiteral("启动产测"));
    QVERIFY(!harness.panel().isTestRunning());
    /* 成功出口也只发一次「已停止」(FB-209 互斥信号)。 */
    QCOMPARE(runSpy.count(), 2);
    QCOMPARE(runSpy.at(1).at(0).toBool(), false);

    /* 日志逐条核对：版本行、回环行、终判行。 */
    const QString log = harness.logText();
    QVERIFY2(log.contains(QStringLiteral("→ 0F03 读固件版本")), qPrintable(log));
    QVERIFY2(log.contains(QStringLiteral("固件版本: V2.1.1  (≥V2.1.1 OK)")), qPrintable(log));
    QVERIFY2(log.contains(QStringLiteral("→ 0F02 下发 WiFi  ssid=ap")), qPrintable(log));
    QVERIFY2(log.contains(QStringLiteral("→ 0F04 轮询 WiFi 状态 (最长 30s)")), qPrintable(log));
    QVERIFY2(log.contains(QStringLiteral("✓ 回环正常")), qPrintable(log));
    QVERIFY2(log.contains(QStringLiteral("=== 产测结束: PASS  (wifi=True loop=True) ===")),
             qPrintable(log));

    /* 每行都带 [HH:MM:SS] 前缀 (FB-222)。 */
    const QRegularExpression stamp(QStringLiteral("^\\[\\d{2}:\\d{2}:\\d{2}\\] "));
    const QStringList lines = log.split(QLatin1Char('\n'));
    for (const QString &line : lines)
    {
        QVERIFY2(stamp.match(line).hasMatch(), qPrintable(line));
    }

    /* 停回环发两帧 payload 0：人工判定后一帧、收尾兜底一帧 (FB-245、FB-248)。 */
    QTRY_COMPARE(frameCount(harness.port().written(), 0x0F06), 3);
    QCOMPARE(lastPayload(harness.port().written(), 0x0F06), QByteArray(1, 0x00));
}
/*
 * ① 版本低于门槛就终止，不再发 0F01 (FB-240)。
 * 参数：无。返回：无。
 */
void TestFactoryPanelFlow::oldVersionTerminates()
{
    Harness harness;
    QVERIFY(harness.waitOpen());
    harness.fillWifi(QStringLiteral("ap"), QStringLiteral("pw"));
    harness.startButton()->click();
    QVERIFY(harness.waitForFrame(0x0F03));

    harness.reply(0x8F03, QByteArrayLiteral("2.0.9"));
    QTRY_COMPARE(harness.stepLabel(QStringLiteral("version"))->text(),
                 QStringLiteral("2.0.9 不支持"));
    QTRY_COMPARE(harness.verdictLabel()->text(), QStringLiteral("FAIL"));
    QVERIFY(!harness.panel().isTestRunning());
    QVERIFY2(harness.logText().contains(QStringLiteral("✗ 固件 2.0.9 低于 V2.1.1, 不支持, 终止")),
             qPrintable(harness.logText()));
    QVERIFY2(harness.logText().contains(
                 QStringLiteral("=== 产测结束: FAIL  (wifi=False loop=False) ===")),
             qPrintable(harness.logText()));
    QCOMPARE(frameCount(harness.port().written(), 0x0F01), 0);
    /* 收尾兜底停回环：设备还在放音也要停一下 (FB-248)。 */
    QTRY_COMPARE(frameCount(harness.port().written(), 0x0F06), 1);
}
/*
 * ① 版本串解析不出三段数字就终止 (FB-239)。
 * 参数：无。返回：无。
 */
void TestFactoryPanelFlow::unparsableVersionTerminates()
{
    Harness harness;
    QVERIFY(harness.waitOpen());
    harness.fillWifi(QStringLiteral("ap"), QStringLiteral("pw"));
    harness.startButton()->click();
    QVERIFY(harness.waitForFrame(0x0F03));

    harness.reply(0x8F03, QByteArrayLiteral("abc"));
    QTRY_COMPARE(harness.stepLabel(QStringLiteral("version"))->text(),
                 QStringLiteral("无响应/无法解析"));
    QTRY_COMPARE(harness.verdictLabel()->text(), QStringLiteral("FAIL"));
    QVERIFY2(harness.logText().contains(QStringLiteral("✗ 未读到有效版本 (需 ≥V2.1.1), 终止")),
             qPrintable(harness.logText()));
    QCOMPARE(frameCount(harness.port().written(), 0x0F01), 0);
}
/*
 * ② 回包 status 非 0 就终止，不再发 0F02 (FB-241)。
 * 参数：无。返回：无。
 */
void TestFactoryPanelFlow::enterFailureTerminates()
{
    Harness harness;
    QVERIFY(harness.waitOpen());
    harness.fillWifi(QStringLiteral("ap"), QStringLiteral("pw"));
    harness.startButton()->click();

    QVERIFY(harness.waitForFrame(0x0F03));
    harness.reply(0x8F03, QByteArrayLiteral("V2.1.1"));
    QVERIFY(harness.waitForFrame(0x0F01));
    harness.reply(0x8F01, QByteArray(1, 1));

    QTRY_COMPARE(harness.stepLabel(QStringLiteral("enter"))->text(),
                 QStringLiteral("无响应/失败"));
    QTRY_COMPARE(harness.verdictLabel()->text(), QStringLiteral("FAIL"));
    QVERIFY2(harness.logText().contains(QStringLiteral("✗ 进入产测失败, 终止")),
             qPrintable(harness.logText()));
    QCOMPARE(frameCount(harness.port().written(), 0x0F02), 0);
}
/*
 * ④ 回包 3 表示密码或 SSID 错误：记一行原因、判失败，但 ⑤ 仍照常进行 (FB-243、FB-249)。
 * 参数：无。返回：无。
 */
void TestFactoryPanelFlow::wifiFailureStillRunsLoop()
{
    Harness harness;
    QVERIFY(harness.waitOpen());
    harness.fillWifi(QStringLiteral("ap"), QStringLiteral("bad"));
    harness.startButton()->click();

    QVERIFY(harness.waitForFrame(0x0F03));
    harness.reply(0x8F03, QByteArrayLiteral("V2.1.1"));
    QVERIFY(harness.waitForFrame(0x0F01));
    harness.reply(0x8F01, QByteArray(1, 0));
    QVERIFY(harness.waitForFrame(0x0F02));
    harness.reply(0x8F02, QByteArray(1, 0));
    QVERIFY(harness.waitForFrame(0x0F04));
    harness.reply(0x8F04, QByteArray(1, 3));

    QTRY_COMPARE(harness.stepLabel(QStringLiteral("wifi_conn"))->text(),
                 QStringLiteral("失败/超时"));
    QVERIFY2(harness.logText().contains(QStringLiteral("✗ WiFi 连接失败 (密码或 SSID 错误?)")),
             qPrintable(harness.logText()));
    QVERIFY2(harness.logText().contains(QStringLiteral("✗ WiFi 未连接")),
             qPrintable(harness.logText()));

    /* WiFi 失败也照常进 ⑤ 回环。 */
    QVERIFY(harness.waitForFrame(0x0F06));
    harness.reply(0x8F06, QByteArray(1, 0));
    QTRY_VERIFY(harness.okButton()->isEnabled());
    harness.okButton()->click();
    QTRY_COMPARE(harness.verdictLabel()->text(), QStringLiteral("FAIL"));
    QVERIFY2(harness.logText().contains(
                 QStringLiteral("=== 产测结束: FAIL  (wifi=False loop=True) ===")),
             qPrintable(harness.logText()));
}
/*
 * ④ 轮询：状态 1（断开）与 2（连接中）都不算结束，继续问到 0 才判已连接 (FB-243)。
 * 参数：无。返回：无。
 */
void TestFactoryPanelFlow::wifiPollContinuesOnTransientStatuses()
{
    Harness harness;
    QVERIFY(harness.waitOpen());
    harness.fillWifi(QStringLiteral("ap"), QStringLiteral("pw"));
    harness.startButton()->click();

    QVERIFY(harness.waitForFrame(0x0F03));
    harness.reply(0x8F03, QByteArrayLiteral("V2.1.1"));
    QVERIFY(harness.waitForFrame(0x0F01));
    harness.reply(0x8F01, QByteArray(1, 0));
    QVERIFY(harness.waitForFrame(0x0F02));
    harness.reply(0x8F02, QByteArray(1, 0));

    /* 前两轮分别回「断开」「连接中」，各等一个 1 秒轮询间隔。 */
    QVERIFY(harness.waitForFrame(0x0F04, 1));
    harness.reply(0x8F04, QByteArray(1, 1));
    QVERIFY(harness.waitForFrame(0x0F04, 2, 4000));
    harness.reply(0x8F04, QByteArray(1, 2));
    QVERIFY(harness.waitForFrame(0x0F04, 3, 4000));
    harness.reply(0x8F04, QByteArray(1, 0));

    QTRY_COMPARE_WITH_TIMEOUT(harness.stepLabel(QStringLiteral("wifi_conn"))->text(),
                              QStringLiteral("已连接"), 8000);
    QVERIFY2(!harness.logText().contains(QStringLiteral("✗ WiFi 连接失败")),
             qPrintable(harness.logText()));

    /* 收掉这一轮，避免析构时干等人工判定的 120 秒。 */
    harness.panel().abortRunningTest();
    QTRY_COMPARE_WITH_TIMEOUT(harness.verdictLabel()->text(), QStringLiteral("FAIL"), 8000);
}
/*
 * ⑤ 人工点「✗ 异常」：回环判 ng、终判 FAIL，WiFi 仍算通过 (FB-211、FB-218、FB-249)。
 * 参数：无。返回：无。
 */
void TestFactoryPanelFlow::manualAbnormalFails()
{
    Harness harness;
    QVERIFY(harness.waitOpen());
    harness.fillWifi(QStringLiteral("ap"), QStringLiteral("pw"));
    harness.startButton()->click();

    QVERIFY(harness.waitForFrame(0x0F03));
    harness.reply(0x8F03, QByteArrayLiteral("V2.1.1"));
    QVERIFY(harness.waitForFrame(0x0F01));
    harness.reply(0x8F01, QByteArray(1, 0));
    QVERIFY(harness.waitForFrame(0x0F02));
    harness.reply(0x8F02, QByteArray(1, 0));
    QVERIFY(harness.waitForFrame(0x0F04));
    harness.reply(0x8F04, QByteArray(1, 0));
    QVERIFY(harness.waitForFrame(0x0F06));
    harness.reply(0x8F06, QByteArray(1, 0));

    QTRY_VERIFY(harness.ngButton()->isEnabled());
    harness.ngButton()->click();
    QTRY_COMPARE(harness.stepLabel(QStringLiteral("loop"))->text(),
                 QStringLiteral("异常/未确认"));
    QTRY_COMPARE(harness.verdictLabel()->text(), QStringLiteral("FAIL"));
    QVERIFY2(harness.logText().contains(QStringLiteral("✗ 回环异常/未确认")),
             qPrintable(harness.logText()));
    QVERIFY2(harness.logText().contains(
                 QStringLiteral("=== 产测结束: FAIL  (wifi=True loop=False) ===")),
             qPrintable(harness.logText()));
}
/*
 * 运行中再点启动按钮＝请求停止，收尾按既有子项判 FAIL；运行中禁止恢复出厂
 * (FB-226、FB-227、FB-252)。
 * 参数：无。返回：无。
 */
void TestFactoryPanelFlow::cancelRequestsStop()
{
    Harness harness;
    QVERIFY(harness.waitOpen());
    harness.fillWifi(QStringLiteral("ap"), QStringLiteral("pw"));
    harness.startButton()->click();
    QVERIFY(harness.waitForFrame(0x0F03));

    harness.resetButton()->click();
    QCOMPARE(harness.panel().lastNotice(),
             QStringLiteral("恢复出厂|产测进行中, 请先停止产测再操作"));
    QCOMPARE(frameCount(harness.port().written(), 0x0203), 0);

    harness.startButton()->click();
    QVERIFY2(QTest::qWaitFor([&harness]()
    {
        return hasLine(harness.bus().logBuffer(), QStringLiteral("=== 请求停止产测 ==="));
    }, 2000), "监视日志没出现请求停止行");

    QTRY_COMPARE_WITH_TIMEOUT(harness.verdictLabel()->text(), QStringLiteral("FAIL"), 8000);
    QTRY_COMPARE_WITH_TIMEOUT(harness.startButton()->text(), QStringLiteral("启动产测"), 8000);
    QVERIFY(!harness.panel().isTestRunning());
    QVERIFY2(harness.logText().contains(
                 QStringLiteral("=== 产测结束: FAIL  (wifi=False loop=False) ===")),
             qPrintable(harness.logText()));
}
/*
 * 外部中止：abortRunningTest 走内部取消路径，状态信号先真后假，且不写「请求停止产测」那行
 * （那行只属于按钮，见 serial_page.py:2541-2542 断开时只置取消标志）。
 * 参数：无。返回：无。
 */
void TestFactoryPanelFlow::abortRunningTestStopsSequence()
{
    Harness harness;
    QVERIFY(harness.waitOpen());
    QSignalSpy spy(&harness.panel(), SIGNAL(testRunningChanged(bool)));

    harness.fillWifi(QStringLiteral("ap"), QStringLiteral("pw"));
    harness.startButton()->click();
    QVERIFY(harness.panel().isTestRunning());
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(0).toBool(), true);

    QVERIFY(harness.waitForFrame(0x0F03));
    harness.panel().abortRunningTest();

    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 2, 8000);
    QCOMPARE(spy.at(1).at(0).toBool(), false);
    QVERIFY(!harness.panel().isTestRunning());
    QCOMPARE(harness.startButton()->text(), QStringLiteral("启动产测"));
    QVERIFY2(harness.logText().contains(
                 QStringLiteral("=== 产测结束: FAIL  (wifi=False loop=False) ===")),
             qPrintable(harness.logText()));
    QVERIFY2(!hasLine(harness.bus().logBuffer(), QStringLiteral("=== 请求停止产测 ===")),
             "外部中止不该写按钮那行日志");
}
/*
 * ④ 轮询中设备掉线：立刻报「设备离线」并收尾，不等满 30 秒 (FB-244)。
 * 参数：无。返回：无。
 */
void TestFactoryPanelFlow::wifiPollStopsWhenDeviceGoesOffline()
{
    Harness harness;
    QVERIFY(harness.waitOpen());
    harness.fillWifi(QStringLiteral("ap"), QStringLiteral("pw"));
    harness.startButton()->click();

    QVERIFY(harness.waitForFrame(0x0F03));
    harness.reply(0x8F03, QByteArrayLiteral("V2.1.1"));
    QVERIFY(harness.waitForFrame(0x0F01));
    harness.reply(0x8F01, QByteArray(1, 0));
    QVERIFY(harness.waitForFrame(0x0F02));
    harness.reply(0x8F02, QByteArray(1, 0));
    QVERIFY(harness.waitForFrame(0x0F04));

    /* 拔线等价于关掉串口：轮询循环下一次就应报设备离线。 */
    harness.bus().stopMonitor();
    QTRY_COMPARE_WITH_TIMEOUT(harness.stepLabel(QStringLiteral("wifi_conn"))->text(),
                              QStringLiteral("设备离线"), 8000);
    QVERIFY2(harness.logText().contains(QStringLiteral("✗ ESP32 已离线，停止等待 WiFi")),
             qPrintable(harness.logText()));
    QTRY_COMPARE_WITH_TIMEOUT(harness.verdictLabel()->text(), QStringLiteral("FAIL"), 8000);
    QVERIFY(!harness.panel().isTestRunning());
}

QTEST_MAIN(TestFactoryPanelFlow)
#include "test_factory_panel_flow.moc"
