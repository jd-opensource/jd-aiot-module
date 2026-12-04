#include <QColor>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QTextDocument>
#include <QtEndian>
#include <QtTest>

#include "pages/serial/XmodePanel.h"
#include "protocol/at.h"
#include "protocol/crc16.h"
#include "transport/byte_port.h"
#include "widgets/theme.h"

/*
 * MCU 升级页界面单测（offscreen 平台，不弹窗）：
 * 用假 BytePort 喂 AT 握手帧与 XMODEM 数据帧，驱动真实 XmodemReceiver 与真实页面，
 * 断言第二路串口的控件、六个故障注入分支、进度与状态行两态文案、四色日志的 1500 行上限、
 * 输出文件 mcu_fw_<时间戳>.bin 的创建与写盘。
 * 基线：FB-171..FB-203（界面接线部分；状态机语义由 tests/test_xmodem_engine.cpp 覆盖）。
 */
namespace
{
/* 假串口：同一线程里读写，页面轮询时取走这里喂的字节，写入的字节都留在 m_written 里。 */
class FakeBytePort : public transport::BytePort
{
public:
    explicit FakeBytePort(QObject *parent = nullptr)
        : transport::BytePort(parent)
    {
    }

    bool openPort(const QString &portName, int baudRate) override
    {
        m_lastPortName = portName;
        m_lastBaudRate = baudRate;
        /* 业务条件：用例要求这一轮打开失败时，保持关闭并让 lastError 返回预设原因。 */
        if (m_failOpen)
        {
            m_open = false;
            return false;
        }
        m_open = true;
        return true;
    }

    /* 打开失败的原因；不打开失败时是空串。 */
    QString lastError() const override
    {
        return m_lastError;
    }

    void closePort() override
    {
        m_open = false;
    }

    bool isOpen() const override
    {
        return m_open;
    }

    qint64 writeBytes(const QByteArray &bytes) override
    {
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
        return static_cast<int>(m_pending.size());
    }

    QByteArray readBytes(int maxBytes) override
    {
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

    /* 喂一段设备字节，等同对端发来数据。参数：bytes 对端字节。返回：无。 */
    void feed(const QByteArray &bytes)
    {
        m_pending += bytes;
        emit readyRead();
    }

    /* 模拟掉线。参数：reason 掉线原因。返回：无。 */
    void failRead(const QString &reason)
    {
        emit readFailed(reason);
    }

    /* 让下一次打开失败并带上原因。参数：reason 失败原因，空串表示端口给不出原因。返回：无。 */
    void failOpenWith(const QString &reason)
    {
        m_failOpen = true;
        m_lastError = reason;
    }

    /* 写到串口的全部字节。参数：无。返回：字节副本。 */
    QByteArray written() const
    {
        return m_written;
    }

    /* 某个字节出现了几次。参数：value 字节值。返回：次数。 */
    int countWritten(char value) const
    {
        return static_cast<int>(m_written.count(value));
    }

    /* 是否包含一段字节。参数：needle 要找的片段。返回：布尔。 */
    bool writtenContains(const QByteArray &needle) const
    {
        return m_written.contains(needle);
    }

    QString lastPortName() const
    {
        return m_lastPortName;
    }

    int lastBaudRate() const
    {
        return m_lastBaudRate;
    }

private:
    QByteArray m_written;    // 页面写出去的字节
    QByteArray m_pending;    // 等页面取走的字节
    QString m_lastPortName;  // 最近一次打开的端口名
    int m_lastBaudRate = 0;  // 最近一次打开的波特率
    bool m_open = false;     // 端口是否打开
    bool m_failOpen = false; // 下一次打开是否故意失败
    QString m_lastError;     // 打开失败时给出的原因
};

/* 按 XMODEM 格式拼一帧：SOH + id + ~id + 128 字节块 + CRC16 高字节先发。 */
QByteArray makeDataFrame(quint8 packetId, const QByteArray &payload)
{
    QByteArray body = payload.left(128);
    while (body.size() < 128)
    {
        body.append(static_cast<char>(0x1A));
    }
    QByteArray frame;
    frame.append(static_cast<char>(0x01));
    frame.append(static_cast<char>(packetId));
    frame.append(static_cast<char>(0xFF - packetId));
    frame.append(body);
    const quint16 crc = protocol::crc16Xmodem(body);
    frame.append(static_cast<char>((crc >> 8) & 0xFF));
    frame.append(static_cast<char>(crc & 0xFF));
    return frame;
}
}

/* 测试夹具：页面、假端口、临时 logs 目录捆在一起，用例只描述点哪个按钮、喂什么字节。 */
class XmodePanelHarness
{
public:
    XmodePanelHarness()
    {
        m_panel.setBytePort(&m_port);
        m_panel.setLogsDir(m_logs.path());
    }

    /* 按控件名找按钮。参数：name 控件名。返回：按钮，找不到返回空。 */
    QPushButton *button(const char *name) const
    {
        return m_panel.findChild<QPushButton *>(QString::fromLatin1(name));
    }

    /* 按控件名找标签。参数：name 控件名。返回：标签，找不到返回空。 */
    QLabel *label(const char *name) const
    {
        return m_panel.findChild<QLabel *>(QString::fromLatin1(name));
    }

    /* 选一个假端口并点「打开串口」。参数：无。返回：无。 */
    void openPanel()
    {
        QComboBox *portBox = m_panel.findChild<QComboBox *>(QStringLiteral("xportComboBox"));
        portBox->addItem(QStringLiteral("COM_TEST"));
        portBox->setCurrentIndex(portBox->count() - 1);
        button("xopenPortButton")->click();
    }

    /* 把当前波特率下拉改成一段文本。参数：text 新文本。返回：无。 */
    void setBaudText(const QString &text)
    {
        QComboBox *baudBox = m_panel.findChild<QComboBox *>(QStringLiteral("xbaudComboBox"));
        baudBox->setCurrentText(text);
    }

    /* 走完握手：0x0801 报固件大小，0x8802 切 XMODEM 并点亮六个故障按钮。
       注意：状态机是 20ms 一拍的定时器驱动的，喂完字节必须等「真的进了 XMODEM」再返回，
       只等固定 60ms 在机器忙时会只跑 1~2 拍，用例随机红（反复实测过）。 */
    void completeHandshake(qint64 firmwareBytes)
    {
        QByteArray sizeBytes(4, '\0');
        qToBigEndian<quint32>(static_cast<quint32>(firmwareBytes), sizeBytes.data());
        m_port.feed(protocol::buildAtFrame(0x0801, sizeBytes));
        m_port.feed(protocol::buildAtFrame(0x8802, QByteArray(1, '\x01')));
        waitUntil([this]() { return m_port.bytesAvailable() == 0; }, 2000);
        /* 故障按钮可点 = 状态机已经进 XMODEM 阶段，比「等 60ms」可靠。 */
        waitUntil([this]()
                  {
                      QPushButton *can = button("xfaultCanButton");
                      return can != nullptr && can->isEnabled();
                  },
                  3000);
    }

    /* 喂一段字节并等状态机的下一拍消费完。参数：bytes 对端字节。返回：无。 */
    void feedAndWait(const QByteArray &bytes)
    {
        m_port.feed(bytes);
        waitUntil([this]() { return m_port.bytesAvailable() == 0; }, 2000);
        /* 字节被读走后再放一拍，让本拍的收尾（回 ACK、写状态行）跑完。 */
        QTest::qWait(40);
    }

    /* 轮询等一个条件成立。参数：predicate 条件，timeoutMs 上限。返回：条件成立为真。 */
    bool waitUntil(const std::function<bool()> &predicate, int timeoutMs)
    {
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < timeoutMs)
        {
            if (predicate())
            {
                return true;
            }
            QTest::qWait(10);
        }
        return predicate();
    }

    /* 读四色日志的纯文本。参数：无。返回：全部行。 */
    QString logText() const
    {
        QPlainTextEdit *log = m_panel.findChild<QPlainTextEdit *>(QStringLiteral("xreceiveLog"));
        return log->toPlainText();
    }

    /* 状态行文字。参数：无。返回：文案。 */
    QString statusText() const
    {
        return label("xreceiveStatusLabel")->text();
    }

    /* 进度条当前值。参数：无。返回：0..100。 */
    int progressValue() const
    {
        QProgressBar *bar = m_panel.findChild<QProgressBar *>(QStringLiteral("xreceiveProgressBar"));
        return bar->value();
    }

    FakeBytePort m_port;          // 假第二路串口
    QTemporaryDir m_logs;         // 临时 logs 目录
    pages::XmodePanel m_panel;    // 被测页面
};

class TestXmodePanel : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void portControlsMatchBaseline();
    void openWithoutPortLogsError();
    void baudTextFallsBackTo115200();
    void openFailureLogCarriesReason();
    void openCreatesOutputFileAndWaitsForOta();
    void faultButtonsEnableAfterHandshakeAndResetAfterFinish();
    void receivesFirmwareAndWritesFileOnEot();
    void progressShowsPercentWhenTotalKnown();
    void faultCanAbortSendsDoubleCan();
    void faultDropAckTogglesAndRecovers();
    void faultPidRebootSendsPidFramesAndDropsData();
    void faultEotNackOnceThenAck();
    void faultEotNoAckTogglesAndRecovers();
    void faultNackNextRejectsOnePacket();
    void stopButtonClosesPortAndAborts();
    void readFailureAbortsReceive();
    void fileCreateFailureAbortsReceive();
    void logKeepsLast1500LinesWithTimestampAndColor();
};

void TestXmodePanel::initTestCase()
{
    qRegisterMetaType<transport::XmodemLogLevel>("transport::XmodemLogLevel");
}

/*
 * 第二路串口的控件与初始态：端口只读、波特率五项默认 115200、按钮/标签/进度条文案 (FB-171、FB-181)。
 */
void TestXmodePanel::portControlsMatchBaseline()
{
    XmodePanelHarness harness;

    QComboBox *portBox = harness.m_panel.findChild<QComboBox *>(QStringLiteral("xportComboBox"));
    QVERIFY(portBox != nullptr);
    QVERIFY2(!portBox->isEditable(), "第二路端口下拉必须只读");

    QComboBox *baudBox = harness.m_panel.findChild<QComboBox *>(QStringLiteral("xbaudComboBox"));
    QVERIFY(baudBox != nullptr);
    QVERIFY2(baudBox->isEditable(), "第二路波特率允许手输");
    QCOMPARE(baudBox->count(), 5);
    QCOMPARE(baudBox->itemText(0), QStringLiteral("115200"));
    QCOMPARE(baudBox->itemText(4), QStringLiteral("1000000"));
    QCOMPARE(baudBox->currentText(), QStringLiteral("115200"));

    QCOMPARE(harness.button("xopenPortButton")->text(), QStringLiteral("打开串口"));
    QCOMPARE(harness.button("xstopReceiveButton")->text(), QStringLiteral("停止接收"));
    QVERIFY2(!harness.button("xstopReceiveButton")->isEnabled(), "没接收时「停止接收」灰掉");
    QCOMPARE(harness.label("xportStateLabel")->text(), QStringLiteral("未打开"));
    QCOMPARE(harness.statusText(), QStringLiteral("就绪  (0 包 / 0 字节)"));
    QCOMPARE(harness.progressValue(), 0);

    const char *faultNames[] = {"xfaultCanButton", "xfaultDropAckButton", "xfaultPidRebootButton",
                                "xfaultEotNackButton", "xfaultEotNoAckButton", "xfaultNackButton"};
    for (const char *name : faultNames)
    {
        QPushButton *faultButton = harness.button(name);
        QVERIFY2(faultButton != nullptr, name);
        QVERIFY2(!faultButton->isEnabled(), "进 XMODEM 前六个故障按钮全灰");
    }
    QCOMPARE(harness.button("xfaultCanButton")->text(), QStringLiteral("CAN 中止"));
    QCOMPARE(harness.button("xfaultDropAckButton")->text(), QStringLiteral("丢 ACK 至超时"));
    QCOMPARE(harness.button("xfaultPidRebootButton")->text(), QStringLiteral("MCU 重启/PID 干扰"));
    QCOMPARE(harness.button("xfaultEotNackButton")->text(), QStringLiteral("EOT 首次 NACK"));
    QCOMPARE(harness.button("xfaultEotNoAckButton")->text(), QStringLiteral("EOT 不 ACK"));
    QCOMPARE(harness.button("xfaultNackButton")->text(), QStringLiteral("下一包 NACK"));
}

/*
 * 没选端口就点打开：只记「!! 未选择端口」，按钮与端口状态不变 (serial_page.py:4227-4230)。
 */
void TestXmodePanel::openWithoutPortLogsError()
{
    XmodePanelHarness harness;
    harness.m_panel.findChild<QComboBox *>(QStringLiteral("xportComboBox"))->clear();

    harness.button("xopenPortButton")->click();

    QVERIFY(harness.logText().contains(QStringLiteral("!! 未选择端口")));
    QCOMPARE(harness.button("xopenPortButton")->text(), QStringLiteral("打开串口"));
    QCOMPARE(harness.label("xportStateLabel")->text(), QStringLiteral("未打开"));
    QVERIFY(!harness.m_port.isOpen());
}

/*
 * 波特率填成非数字时回落 115200 打开 (serial_page.py:4232-4234)。
 */
void TestXmodePanel::baudTextFallsBackTo115200()
{
    XmodePanelHarness harness;
    harness.setBaudText(QStringLiteral("fast"));

    harness.openPanel();

    QCOMPARE(harness.m_port.lastPortName(), QStringLiteral("COM_TEST"));
    QCOMPARE(harness.m_port.lastBaudRate(), 115200);
    QCOMPARE(harness.label("xportStateLabel")->text(), QStringLiteral("已打开 COM_TEST @ 115200"));
}

/*
 * 打开失败：端口给出原因就打在冒号后，给不出原因只打「!! 打开 COMx 失败」(serial_page.py:4243-4244)。
 */
void TestXmodePanel::openFailureLogCarriesReason()
{
    XmodePanelHarness refused;
    refused.m_port.failOpenWith(QStringLiteral("Access denied"));
    refused.openPanel();

    QVERIFY2(refused.logText().contains(QStringLiteral("!! 打开 COM_TEST 失败: Access denied")),
             qPrintable(refused.logText()));
    QCOMPARE(refused.button("xopenPortButton")->text(), QStringLiteral("打开串口"));
    QCOMPARE(refused.label("xportStateLabel")->text(), QStringLiteral("未打开"));
    QVERIFY(!refused.m_port.isOpen());

    XmodePanelHarness silent;
    silent.m_port.failOpenWith(QString());
    silent.openPanel();

    QVERIFY2(silent.logText().contains(QStringLiteral("!! 打开 COM_TEST 失败")),
             qPrintable(silent.logText()));
    QVERIFY2(!silent.logText().contains(QStringLiteral("!! 打开 COM_TEST 失败:")),
             "端口给不出原因时不要把冒号带上");
}

/*
 * 打开串口后自动进入接收：建 mcu_fw_<时间戳>.bin、状态行等 OTA、停止接收变可点 (FB-182)。
 */
void TestXmodePanel::openCreatesOutputFileAndWaitsForOta()
{
    XmodePanelHarness harness;

    harness.openPanel();

    QCOMPARE(harness.m_port.lastPortName(), QStringLiteral("COM_TEST"));
    QCOMPARE(harness.m_port.lastBaudRate(), 115200);
    QCOMPARE(harness.button("xopenPortButton")->text(), QStringLiteral("关闭串口"));
    QCOMPARE(harness.label("xportStateLabel")->text(), QStringLiteral("已打开 COM_TEST @ 115200"));
    QCOMPARE(harness.statusText(), QStringLiteral("等待 ESP32 发起 OTA…  (0 包 / 0 字节)"));
    QVERIFY(harness.button("xstopReceiveButton")->isEnabled());

    const QString filePath = harness.m_panel.outputFilePath();
    QVERIFY(!filePath.isEmpty());
    QVERIFY(QFileInfo::exists(filePath));
    QCOMPARE(QFileInfo(filePath).size(), qint64(0));
    QVERIFY(QRegularExpression(QStringLiteral("mcu_fw_\\d{8}_\\d{6}\\.bin$"))
                .match(QFileInfo(filePath).fileName())
                .hasMatch());
    QVERIFY(harness.logText().contains(QStringLiteral("=== 接收就绪 → mcu_fw_")));
    QVERIFY(harness.logText().contains(QStringLiteral("等待 ESP32 发 WRITE_OTA_START(0x0801)…")));
}

/*
 * 握手与收尾两端的按钮复位：0x8802 后六个按钮可点，收完后恢复灰、文字回初始 (FB-171、FB-198)。
 */
void TestXmodePanel::faultButtonsEnableAfterHandshakeAndResetAfterFinish()
{
    XmodePanelHarness harness;
    harness.openPanel();
    harness.completeHandshake(128);

    QVERIFY2(harness.button("xfaultCanButton")->isEnabled(), "进 XMODEM 后故障按钮可点");
    QVERIFY(harness.button("xfaultNackButton")->isEnabled());
    QVERIFY(harness.logText().contains(QStringLiteral("收到 WRITE_OTA_START, 固件 128 字节 (1 包), 回复接受")));
    QVERIFY(harness.m_port.writtenContains(protocol::buildAtFrame(0x8801, QByteArray(1, '\x00'))));

    harness.feedAndWait(QByteArray(1, static_cast<char>(0x04)));

    QCOMPARE(harness.statusText(), QStringLiteral("接收完成 0 包 / 0 字节"));
    for (const char *name : {"xfaultCanButton", "xfaultDropAckButton", "xfaultPidRebootButton",
                             "xfaultEotNackButton", "xfaultEotNoAckButton", "xfaultNackButton"})
    {
        QVERIFY2(!harness.button(name)->isEnabled(), "收完后六个故障按钮重新灰掉");
    }
    QCOMPARE(harness.button("xfaultDropAckButton")->text(), QStringLiteral("丢 ACK 至超时"));
    QCOMPARE(harness.button("xfaultEotNoAckButton")->text(), QStringLiteral("EOT 不 ACK"));
    QVERIFY(!harness.button("xstopReceiveButton")->isEnabled());
}

/*
 * 正常收完：末包按固件大小截断写盘，状态行「接收完成」、进度 100、日志带比对提示 (FB-181、FB-194、FB-196)。
 */
void TestXmodePanel::receivesFirmwareAndWritesFileOnEot()
{
    XmodePanelHarness harness;
    harness.openPanel();
    harness.completeHandshake(200);

    harness.feedAndWait(makeDataFrame(1, QByteArray(128, 'A')));
    harness.feedAndWait(makeDataFrame(2, QByteArray(128, 'B')));
    QCOMPARE(harness.statusText(), QStringLiteral("接收中 2/2 包 (100%) / 200 字节"));

    harness.feedAndWait(QByteArray(1, static_cast<char>(0x04)));

    QCOMPARE(harness.statusText(), QStringLiteral("接收完成 2 包 / 200 字节"));
    QCOMPARE(harness.progressValue(), 100);
    QVERIFY(harness.logText().contains(QStringLiteral("=== 接收完成: 2 包 / 200 字节, 坏包 0 → mcu_fw_")));
    QVERIFY(harness.logText().contains(QStringLiteral("certutil -hashfile")));

    QFile file(harness.m_panel.outputFilePath());
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.size(), qint64(200));
    QCOMPARE(file.readAll(), QByteArray(128, 'A') + QByteArray(72, 'B'));
}

/*
 * 总包数已知时状态行显示百分比并同步进度条：120/400 包 = 30%、15360 字节 (FB-202)。
 */
void TestXmodePanel::progressShowsPercentWhenTotalKnown()
{
    XmodePanelHarness harness;
    harness.openPanel();
    harness.completeHandshake(51200);   /* 51200 / 128 = 400 包 */

    QByteArray burst;
    for (int packetId = 1; packetId <= 120; ++packetId)
    {
        burst += makeDataFrame(static_cast<quint8>(packetId), QByteArray(128, 'A'));
    }
    harness.m_port.feed(burst);
    QTest::qWait(150);

    QCOMPARE(harness.statusText(), QStringLiteral("接收中 120/400 包 (30%) / 15360 字节"));
    QCOMPARE(harness.progressValue(), 30);
}

/*
 * 故障 1：CAN 中止 → 串口发 `18 18`、状态行「接收中止」、按钮全部复位 (FB-173)。
 */
void TestXmodePanel::faultCanAbortSendsDoubleCan()
{
    XmodePanelHarness harness;
    harness.openPanel();
    harness.completeHandshake(256);

    harness.button("xfaultCanButton")->click();
    QVERIFY(harness.logText().contains(QStringLiteral("已触发：发送双 CAN 并退出")));
    QTest::qWait(60);

    QVERIFY(harness.m_port.written().endsWith(QByteArray("\x18\x18", 2)));
    QVERIFY(harness.logText().contains(QStringLiteral("故障注入：已发送双 CAN")));
    QCOMPARE(harness.statusText(), QStringLiteral("接收中止 0 包 / 0 字节"));
    QVERIFY(!harness.button("xfaultCanButton")->isEnabled());
    QVERIFY(!harness.button("xstopReceiveButton")->isEnabled());
}

/*
 * 故障 2：丢 ACK 可恢复 → 数据包不回 ACK、日志提示；再点恢复后 ACK 回来 (FB-174)。
 */
void TestXmodePanel::faultDropAckTogglesAndRecovers()
{
    XmodePanelHarness harness;
    harness.openPanel();
    harness.completeHandshake(300);

    QPushButton *dropButton = harness.button("xfaultDropAckButton");
    dropButton->click();
    QCOMPARE(dropButton->text(), QStringLiteral("恢复 ACK"));
    QVERIFY(harness.logText().contains(QStringLiteral("已触发：持续丢弃数据 ACK")));

    const int ackBefore = harness.m_port.countWritten(static_cast<char>(0x06));
    harness.feedAndWait(makeDataFrame(1, QByteArray(128, 'A')));
    QCOMPARE(harness.m_port.countWritten(static_cast<char>(0x06)), ackBefore);
    QVERIFY(harness.logText().contains(QStringLiteral("故障注入：已丢弃数据 ACK")));

    dropButton->click();
    QCOMPARE(dropButton->text(), QStringLiteral("丢 ACK 至超时"));
    QVERIFY(harness.logText().contains(QStringLiteral("已恢复数据 ACK")));
    harness.feedAndWait(makeDataFrame(2, QByteArray(128, 'B')));
    QCOMPARE(harness.m_port.countWritten(static_cast<char>(0x06)), ackBefore + 1);
}

/*
 * 故障 3：MCU 重启/PID 干扰 → 串口出现 READ_PID 帧，期间收到的数据不写盘 (FB-175)。
 */
void TestXmodePanel::faultPidRebootSendsPidFramesAndDropsData()
{
    XmodePanelHarness harness;
    harness.openPanel();
    harness.completeHandshake(256);

    harness.button("xfaultPidRebootButton")->click();
    QVERIFY(harness.logText().contains(QStringLiteral("已触发：模拟 MCU 重启并发送 PID 干扰")));
    QTest::qWait(60);

    QVERIFY(harness.logText().contains(QStringLiteral("故障注入：MCU 重启，开始发送 PID 干扰帧")));
    QVERIFY(harness.m_port.writtenContains(protocol::buildAtFrame(0x0105, QByteArray(1, '\x06'))));

    harness.feedAndWait(makeDataFrame(1, QByteArray(128, 'A')));
    QCOMPARE(harness.statusText(), QStringLiteral("接收中 0/2 包 (0%) / 0 字节"));
    QCOMPARE(harness.progressValue(), 0);
}

/*
 * 故障 4：EOT 首次 NACK → 第一个 EOT 回 0x15，第二个 EOT 回 0x06 并按成功收尾 (FB-176)。
 */
void TestXmodePanel::faultEotNackOnceThenAck()
{
    XmodePanelHarness harness;
    harness.openPanel();
    harness.completeHandshake(128);

    harness.button("xfaultEotNoAckButton")->click();   /* 先置持续丢 ACK，验证会被互斥清掉 */
    QCOMPARE(harness.button("xfaultEotNoAckButton")->text(), QStringLiteral("恢复 EOT ACK"));

    harness.button("xfaultEotNackButton")->click();
    QVERIFY(harness.logText().contains(QStringLiteral("已触发：下一个 EOT 回复 NACK")));
    QCOMPARE(harness.button("xfaultEotNoAckButton")->text(), QStringLiteral("EOT 不 ACK"));

    harness.feedAndWait(QByteArray(1, static_cast<char>(0x04)));
    QVERIFY(harness.m_port.written().endsWith(QByteArray(1, static_cast<char>(0x15))));
    QVERIFY(harness.logText().contains(QStringLiteral("故障注入：首次 EOT 已回复 NACK")));
    QVERIFY(harness.button("xstopReceiveButton")->isEnabled());

    harness.feedAndWait(QByteArray(1, static_cast<char>(0x04)));
    QVERIFY(harness.m_port.written().endsWith(QByteArray(1, static_cast<char>(0x06))));
    QCOMPARE(harness.statusText(), QStringLiteral("接收完成 0 包 / 0 字节"));
}

/*
 * 故障 5：EOT 不 ACK 可恢复 → 期间不回 ACK 只记日志，恢复后 ACK 回来并完成 (FB-177)。
 */
void TestXmodePanel::faultEotNoAckTogglesAndRecovers()
{
    XmodePanelHarness harness;
    harness.openPanel();
    harness.completeHandshake(128);

    QPushButton *noAckButton = harness.button("xfaultEotNoAckButton");
    noAckButton->click();
    QCOMPARE(noAckButton->text(), QStringLiteral("恢复 EOT ACK"));
    QVERIFY(harness.logText().contains(QStringLiteral("已触发：持续丢弃 EOT ACK")));

    const int ackBefore = harness.m_port.countWritten(static_cast<char>(0x06));
    harness.feedAndWait(QByteArray(1, static_cast<char>(0x04)));
    QCOMPARE(harness.m_port.countWritten(static_cast<char>(0x06)), ackBefore);
    QVERIFY(harness.logText().contains(QStringLiteral("故障注入：已丢弃 EOT ACK")));
    QVERIFY(harness.button("xstopReceiveButton")->isEnabled());

    noAckButton->click();
    QCOMPARE(noAckButton->text(), QStringLiteral("EOT 不 ACK"));
    QVERIFY(harness.logText().contains(QStringLiteral("已恢复 EOT ACK")));
    harness.feedAndWait(QByteArray(1, static_cast<char>(0x04)));
    QCOMPARE(harness.m_port.countWritten(static_cast<char>(0x06)), ackBefore + 1);
    QCOMPARE(harness.statusText(), QStringLiteral("接收完成 0 包 / 0 字节"));
}

/*
 * 故障 6：下一包 NACK → 校验通过也回 0x15 并记坏包，重发同一包后正常写盘 (FB-178)。
 */
void TestXmodePanel::faultNackNextRejectsOnePacket()
{
    XmodePanelHarness harness;
    harness.openPanel();
    harness.completeHandshake(128);

    harness.button("xfaultNackButton")->click();
    QVERIFY(harness.logText().contains(QStringLiteral("已触发：下一包回复 NACK")));

    const QByteArray frame = makeDataFrame(1, QByteArray(128, 'A'));
    harness.feedAndWait(frame);
    QVERIFY(harness.m_port.written().endsWith(QByteArray(1, static_cast<char>(0x15))));
    QVERIFY(harness.logText().contains(QStringLiteral("故障注入：包 1 已回复 NACK")));
    QCOMPARE(QFileInfo(harness.m_panel.outputFilePath()).size(), qint64(0));

    harness.feedAndWait(frame);
    QVERIFY(harness.m_port.written().endsWith(QByteArray(1, static_cast<char>(0x06))));
    QCOMPARE(QFileInfo(harness.m_panel.outputFilePath()).size(), qint64(0));

    harness.feedAndWait(QByteArray(1, static_cast<char>(0x04)));
    QCOMPARE(harness.statusText(), QStringLiteral("接收完成 1 包 / 128 字节"));

    QFile file(harness.m_panel.outputFilePath());
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.size(), qint64(128));
    QCOMPARE(file.readAll(), QByteArray(128, 'A'));
}

/*
 * 「停止接收」：接收中点击 → 日志两行、端口状态回未打开、按钮与故障按钮全灰 (FB-172、FB-198)。
 */
void TestXmodePanel::stopButtonClosesPortAndAborts()
{
    XmodePanelHarness harness;
    harness.openPanel();
    harness.completeHandshake(256);

    QPushButton *stopButton = harness.button("xstopReceiveButton");
    QVERIFY(stopButton->isEnabled());
    stopButton->click();

    QVERIFY(harness.logText().contains(QStringLiteral("=== 停止接收并关闭串口 ===")));
    QVERIFY(harness.logText().contains(QStringLiteral("=== 接收中止: 已收 0 包 / 0 字节 ===")));
    QCOMPARE(harness.statusText(), QStringLiteral("接收中止 0 包 / 0 字节"));
    QCOMPARE(harness.label("xportStateLabel")->text(), QStringLiteral("未打开"));
    QCOMPARE(harness.button("xopenPortButton")->text(), QStringLiteral("打开串口"));
    QVERIFY(!stopButton->isEnabled());
    QVERIFY(!harness.m_port.isOpen());
    QVERIFY(!harness.button("xfaultCanButton")->isEnabled());
}

/*
 * 读串口失败：日志「!! 串口读失败: <原因>」并按中止收尾 (FB-200)。
 */
void TestXmodePanel::readFailureAbortsReceive()
{
    XmodePanelHarness harness;
    harness.openPanel();
    harness.completeHandshake(256);

    harness.m_port.failRead(QStringLiteral("设备已拔出"));

    QVERIFY(harness.logText().contains(QStringLiteral("!! 串口读失败: 设备已拔出")));
    QCOMPARE(harness.statusText(), QStringLiteral("接收中止 0 包 / 0 字节"));
    QVERIFY(!harness.button("xstopReceiveButton")->isEnabled());
}

/*
 * 输出文件建不出来（logs 目录的父路径是个文件）：日志「!! 创建文件失败:」并按中止收尾 (FB-200)。
 */
void TestXmodePanel::fileCreateFailureAbortsReceive()
{
    XmodePanelHarness harness;
    const QString blockerPath = QDir(harness.m_logs.path()).filePath(QStringLiteral("blocker"));
    QFile blocker(blockerPath);
    QVERIFY(blocker.open(QIODevice::WriteOnly));
    blocker.close();
    harness.m_panel.setLogsDir(blockerPath + QStringLiteral("/logs"));

    harness.openPanel();

    QVERIFY(harness.logText().contains(QStringLiteral("!! 创建文件失败:")));
    QCOMPARE(harness.statusText(), QStringLiteral("接收中止 0 包 / 0 字节"));
    QVERIFY(!harness.button("xstopReceiveButton")->isEnabled());
    QVERIFY(!harness.logText().contains(QStringLiteral("=== 接收就绪")));
}

/*
 * 四色日志：每条 `[HH:MM:SS] 消息`，2000 行只留最新 1500 行，首行颜色按等级 (FB-179)。
 */
void TestXmodePanel::logKeepsLast1500LinesWithTimestampAndColor()
{
    XmodePanelHarness harness;
    for (int index = 0; index < 2000; ++index)
    {
        const transport::XmodemLogLevel level = (index % 2 == 0) ? transport::XmodemLogLevel::Ok
                                                                 : transport::XmodemLogLevel::Err;
        harness.m_panel.appendReceiveLog(level, QStringLiteral("line-%1").arg(index));
    }

    QPlainTextEdit *log = harness.m_panel.findChild<QPlainTextEdit *>(QStringLiteral("xreceiveLog"));
    QCOMPARE(log->document()->blockCount(), 1500);
    QVERIFY2(!harness.logText().contains(QStringLiteral("line-499")), "超限时从头部裁掉旧行");
    QVERIFY(harness.logText().contains(QStringLiteral("line-500")));
    const QStringList lines = harness.logText().split(QLatin1Char('\n'));
    QCOMPARE(lines.size(), 1500);
    QVERIFY(QRegularExpression(QStringLiteral("^\\[\\d{2}:\\d{2}:\\d{2}\\] line-1999$"))
                .match(lines.last())
                .hasMatch());

    const QColor firstColor = log->document()->firstBlock().begin().fragment().charFormat()
                                  .foreground().color();
    /* 第 500 行（下标 500）是偶数行，按 Ok 色写，裁完正好是保留区第一行。 */
    QCOMPARE(firstColor.name(), QColor(widgets::theme::levelColor(QStringLiteral("I"))).name());
}

QTEST_MAIN(TestXmodePanel)
#include "test_xmode_panel.moc"
