#include <QElapsedTimer>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QMutex>
#include <QMutexLocker>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtTest>

#include "model/log_buffer.h"
#include "model/settings.h"
#include "pages/serial/FactoryPanel.h"
#include "pages/serial/SerialBus.h"
#include "protocol/at.h"
#include "transport/byte_port.h"

/*
 * 产测页单测：用假串口驱动真实总线与真实产测页，跑完整的 ①→⑤ 序列，不碰硬件。
 * 覆盖：界面初值、配置读写、启动校验、五步序列与下发帧、版本门槛、各步失败终止、
 *       WiFi 状态收敛、人工判定、取消、恢复出厂。
 * 依赖 joytool_ui（FactoryPanel 在 ui/pages/serial）；故本用例放在 tests/gui/ 下随界面库一起链。
 */
namespace
{
/* 假串口：会话在工作线程读写、用例在测试线程喂字节，所以全部字段加锁。 */
class FakeFactoryPort : public transport::BytePort
{
public:
    explicit FakeFactoryPort(QObject *parent = nullptr)
        : transport::BytePort(parent)
    {
    }

    bool openPort(const QString &portName, int baudRate) override
    {
        QMutexLocker locker(&m_lock);
        m_portName = portName;
        m_baudRate = baudRate;
        m_open = true;
        return true;
    }

    void closePort() override
    {
        QMutexLocker locker(&m_lock);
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

    /* 会话写出的全部字节。参数：无。返回：字节串副本。 */
    QByteArray written() const
    {
        QMutexLocker locker(&m_lock);
        return m_written;
    }

private:
    mutable QMutex m_lock;  /* 保护下面全部字段：读写跨两个线程 */
    QByteArray m_pending;   /* 还没被会话读走的字节 */
    QByteArray m_written;   /* 会话写出的字节 */
    QString m_portName;     /* 打开的端口名 */
    int m_baudRate = 0;     /* 打开的波特率 */
    bool m_open = false;    /* 端口是否打开 */
};

/* 从写出的字节里按帧头切出全部 AT 帧；只按线格式切，字段解析交给 core 的 parseAtFrame。 */
QList<protocol::AtFrame> framesIn(const QByteArray &bytes)
{
    const QByteArray head("\x41\x54\x00\x01", 4);
    QList<protocol::AtFrame> frames;
    int index = bytes.indexOf(head);
    while (index >= 0 && index + 8 <= bytes.size())
    {
        const int payloadLength = (static_cast<unsigned char>(bytes.at(index + 6)) << 8)
                                  | static_cast<unsigned char>(bytes.at(index + 7));
        const int total = 8 + payloadLength + 1;
        /* 业务条件：整帧还没写全，切到这里停手，等下一轮再切。 */
        if (index + total > bytes.size())
        {
            break;
        }
        frames.append(protocol::parseAtFrame(bytes.mid(index, total)));
        index = bytes.indexOf(head, index + total);
    }
    return frames;
}

/* 指定命令字的帧条数。参数：bytes 写出的字节，aid 命令字。返回：条数。 */
int frameCount(const QByteArray &bytes, quint16 aid)
{
    int count = 0;
    for (const protocol::AtFrame &frame : framesIn(bytes))
    {
        if (frame.commandId == aid)
        {
            ++count;
        }
    }
    return count;
}

/* 最后一条指定命令字帧的负载。参数：bytes 写出的字节，aid 命令字。返回：负载，没有该帧返回空。 */
QByteArray lastPayload(const QByteArray &bytes, quint16 aid)
{
    QByteArray payload;
    for (const protocol::AtFrame &frame : framesIn(bytes))
    {
        if (frame.commandId == aid)
        {
            payload = frame.payload;
        }
    }
    return payload;
}

/* 日志缓冲里是否已经有这一行；缓冲要先由视图搬一次才落进存储。 */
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

/* 日志缓冲里是否已经有以 prefix 开头的一行；缓冲要先由视图搬一次才落进存储。 */
bool hasLineStartingWith(joytool::LogBuffer *buffer, const QString &prefix)
{
    buffer->takeVisibleBatch();
    for (int index = 0; index < buffer->totalCount(); ++index)
    {
        if (buffer->lineAt(index).text.startsWith(prefix))
        {
            return true;
        }
    }
    return false;
}

/*
 * 一套测试装置：假串口 + 真实总线 + 真实产测页。
 * 构造时把总线指向假串口并起监视；弹窗关掉、配置文件指向临时目录。
 */
class Harness
{
public:
    Harness()
    {
        m_bus.setPortOverride(&m_port);
        m_bus.startMonitor(QStringLiteral("COM7"), QStringLiteral("115200"), false);
        m_panel.setDialogsEnabled(false);
        m_panel.setConfigFile(m_configFile);
        m_panel.loadConfig();
    }

    /* 等串口真正打开（startMonitor 是异步的）。返回：等到了为真。 */
    bool waitOpen()
    {
        return QTest::qWaitFor([this]() { return m_bus.isOpen(); }, 2000);
    }

    /* 等到端口里出现第 count 条指定命令字的请求帧。返回：等到了为真。 */
    bool waitForFrame(quint16 aid, int count = 1, int timeoutMs = 3000)
    {
        QElapsedTimer clock;
        clock.start();
        while (clock.elapsed() < timeoutMs)
        {
            if (frameCount(m_port.written(), aid) >= count)
            {
                return true;
            }
            QTest::qWait(10);
        }
        return false;
    }

    /* 喂一帧设备回包。参数：aid 回包命令字，payload 负载。返回：无。 */
    void reply(quint16 aid, const QByteArray &payload = QByteArray())
    {
        m_port.feed(protocol::buildAtFrame(aid, payload));
    }

    /* 填好 WiFi 名与密码。参数：ssid/pwd 输入值。返回：无。 */
    void fillWifi(const QString &ssid, const QString &pwd)
    {
        m_panel.findChild<QLineEdit *>(QStringLiteral("factorySsidEdit"))->setText(ssid);
        m_panel.findChild<QLineEdit *>(QStringLiteral("factoryPasswordEdit"))->setText(pwd);
    }

    /* 产测日志全文。返回：文本框内容。 */
    QString logText() const
    {
        return m_panel.findChild<QPlainTextEdit *>(QStringLiteral("factoryLogView"))->toPlainText();
    }

    /* 以下按对象名取控件；用例逐条 QVERIFY 非空。 */
    QPushButton *startButton() const
    {
        return m_panel.findChild<QPushButton *>(QStringLiteral("factoryStartButton"));
    }
    QPushButton *okButton() const
    {
        return m_panel.findChild<QPushButton *>(QStringLiteral("factoryOkButton"));
    }
    QPushButton *ngButton() const
    {
        return m_panel.findChild<QPushButton *>(QStringLiteral("factoryNgButton"));
    }
    QPushButton *resetButton() const
    {
        return m_panel.findChild<QPushButton *>(QStringLiteral("factoryResetButton"));
    }
    QLabel *verdictLabel() const
    {
        return m_panel.findChild<QLabel *>(QStringLiteral("factoryVerdictLabel"));
    }
    QLabel *summaryLabel() const
    {
        return m_panel.findChild<QLabel *>(QStringLiteral("factorySummaryLabel"));
    }
    QLabel *hintLabel() const
    {
        return m_panel.findChild<QLabel *>(QStringLiteral("factoryManualHintLabel"));
    }
    QLabel *stepLabel(const QString &key) const
    {
        return m_panel.findChild<QLabel *>(QStringLiteral("factoryStep_") + key);
    }
    QLabel *stepName(const QString &key) const
    {
        return m_panel.findChild<QLabel *>(QStringLiteral("factoryStepName_") + key);
    }
    QLineEdit *ssidEdit() const
    {
        return m_panel.findChild<QLineEdit *>(QStringLiteral("factorySsidEdit"));
    }
    QLineEdit *pwdEdit() const
    {
        return m_panel.findChild<QLineEdit *>(QStringLiteral("factoryPasswordEdit"));
    }
    QPlainTextEdit *logView() const
    {
        return m_panel.findChild<QPlainTextEdit *>(QStringLiteral("factoryLogView"));
    }
    /* 配置文件路径。返回：临时目录里的 factory_config.json。 */
    const QString &configFile() const
    {
        return m_configFile;
    }
    pages::FactoryPanel &panel()
    {
        return m_panel;
    }
    pages::SerialBus &bus()
    {
        return m_bus;
    }
    FakeFactoryPort &port()
    {
        return m_port;
    }

private:
    FakeFactoryPort m_port;   /* 假串口，活得比总线久 */
    pages::SerialBus m_bus;   /* 真实总线，自带工作线程 */
    QTemporaryDir m_tempDir;  /* 配置文件放临时目录，不污染构建目录 */
    QString m_configFile = m_tempDir.filePath(QStringLiteral("factory_config.json"));
    pages::FactoryPanel m_panel{&m_bus};  /* 被测页面 */
};
}

class TestFactoryPanel : public QObject
{
    Q_OBJECT

private slots:
    void panelBuildMatchesBaseline();
    void configLoadsAndSaves();
    void saveConfigFailureLogsNotice();
    void startRejectsBadWifi();
    void startAndResetWithoutPortWarn();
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
 * 一整轮通过：五步顺序、下发帧、逐项文案、汇总行、人工确认与终判
 * (FB-209、FB-215、FB-219、FB-220、FB-222、FB-223、FB-224、FB-225、FB-237、FB-238、FB-241、
 *  FB-242、FB-243、FB-245、FB-246、FB-248、FB-249)。
 * 参数：无。返回：无。
 */
void TestFactoryPanel::fullSequencePasses()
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
void TestFactoryPanel::oldVersionTerminates()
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
void TestFactoryPanel::unparsableVersionTerminates()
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
void TestFactoryPanel::enterFailureTerminates()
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
void TestFactoryPanel::wifiFailureStillRunsLoop()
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
void TestFactoryPanel::wifiPollContinuesOnTransientStatuses()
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
void TestFactoryPanel::manualAbnormalFails()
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
void TestFactoryPanel::cancelRequestsStop()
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
void TestFactoryPanel::abortRunningTestStopsSequence()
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
void TestFactoryPanel::wifiPollStopsWhenDeviceGoesOffline()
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
