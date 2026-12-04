#include <QFile>
#include <QLabel>
#include <QMutex>
#include <QMutexLocker>
#include <QProgressBar>
#include <QPushButton>
#include <QStackedWidget>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>

#include "model/log_buffer.h"
#include "pages/serial/SerialBus.h"
#include "pages/serial/UpgradePanel.h"
#include "protocol/at.h"
#include "protocol/cias.h"
#include "transport/byte_port.h"
#include "widgets/controls.h"
#include "widgets/theme.h"

/*
 * 升级页界面单测（offscreen 平台）：用假 BytePort 驱动真实 SerialBus 与真实升级状态机，
 * 不碰硬件。覆盖 FB-254..FB-282：文案、前置校验、进桥接帧、OTA_START 三次握手、
 * 逐片确认与进度、校验错重传、FAIL 中止、100 次重试上限、DATA_FINISH、取消、
 * 退出桥接与切回文本模式、CIAS 抽帧的容错。
 */
namespace
{
/* 假串口：会话在工作线程读写，用例在测试线程喂字节，全部加锁。 */
class FakeBytePort : public transport::BytePort
{
public:
    explicit FakeBytePort(QObject *parent = nullptr)
        : transport::BytePort(parent)
    {
    }

    bool openPort(const QString &portName, int baudRate) override
    {
        Q_UNUSED(portName)
        Q_UNUSED(baudRate)
        QMutexLocker locker(&m_lock);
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
        Q_UNUSED(high)
    }

    void setRts(bool high) override
    {
        Q_UNUSED(high)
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

    /* 喂一段设备字节并通知会话可读。参数说明：bytes 设备输出。返回：无。 */
    void feed(const QByteArray &bytes)
    {
        {
            QMutexLocker locker(&m_lock);
            m_pending += bytes;
        }
        emit readyRead();
    }

    /* 会话写出的全部字节。参数说明：无。返回：字节串副本。 */
    QByteArray written() const
    {
        QMutexLocker locker(&m_lock);
        return m_written;
    }

private:
    mutable QMutex m_lock;   /* 保护下面全部字段：读写跨两个线程 */
    QByteArray m_pending;    /* 还没被会话读走的字节 */
    QByteArray m_written;    /* 会话写出的字节 */
    bool m_open = false;     /* 端口是否打开 */
};

/* 一套跑升级流程的最小环境：假端口 + 真实总线 + 升级页（时间参数压到毫秒级）。 */
struct Rig
{
    FakeBytePort port;
    pages::SerialBus bus;
    pages::UpgradePanel panel;

    Rig()
        : panel(&bus)
    {
        panel.setTiming({100, 100, 5, 5});
    }

    /* 起监视并等端口打开。参数说明：无。返回：true 表示串口已打开。 */
    bool connectPort()
    {
        bus.setPortOverride(&port);
        const bool started = bus.startMonitor(QStringLiteral("COM7"), QStringLiteral("115200"), false);
        return started && QTest::qWaitFor([this]()
        {
            return bus.isOpen();
        }, 2000);
    }
};

/* 4 字节小端整数，用来造设备 ack 与比对分片序号。参数说明：value 数值。返回：4 字节。 */
QByteArray littleEndian32(quint32 value)
{
    QByteArray bytes(sizeof(quint32), '\0');
    qToLittleEndian(value, reinterpret_cast<uchar *>(bytes.data()));
    return bytes;
}

/* 写一份固件文件。参数说明：dir 临时目录，size 字节数。返回：文件路径。 */
QString writeFirmware(const QTemporaryDir &dir, int size)
{
    const QString path = dir.filePath(QStringLiteral("fw_ota.bin"));
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
    {
        return QString();
    }
    QByteArray content(size, '\0');
    for (int index = 0; index < size; ++index)
    {
        content[index] = static_cast<char>(index % 251);
    }
    file.write(content);
    file.close();
    return path;
}

/* 按 CIAS 帧头逐个走过写出流，找第 index 个指定命令字的帧。 */
/* 参数说明：written 写的字节，commandId 命令字，index 第几个（0 起），payloadOut 负载出口。 */
/* 返回：true 表示找到了这一帧（负载可能为空，例如 OTA_START 的确认）。 */
bool findCiasPayload(const QByteArray &written, quint16 commandId, int index, QByteArray *payloadOut)
{
    const QByteArray magic = QByteArray::fromHex("A5A55A5A");
    int matched = 0;
    int offset = written.indexOf(magic);
    while (offset >= 0 && offset + protocol::kCiasHeaderSize <= written.size())
    {
        const char *base = written.constData() + offset;
        const quint16 cmd = qFromLittleEndian<quint16>(reinterpret_cast<const uchar *>(base + 6));
        const quint16 length = qFromLittleEndian<quint16>(reinterpret_cast<const uchar *>(base + 8));
        if (cmd == commandId)
        {
            if (matched == index)
            {
                if (payloadOut != nullptr)
                {
                    *payloadOut = written.mid(offset + protocol::kCiasHeaderSize, length);
                }
                return true;
            }
            matched += 1;
        }
        offset = written.indexOf(magic, offset + protocol::kCiasHeaderSize + length);
    }
    return false;
}

/* 写出流里出现了几个指定命令字的 CIAS 帧。参数说明：written 写的字节，commandId 命令字。返回：个数。 */
int countCiasFrames(const QByteArray &written, quint16 commandId)
{
    int count = 0;
    while (findCiasPayload(written, commandId, count, nullptr))
    {
        count += 1;
    }
    return count;
}

/* 日志缓冲里是否已经有一模一样的行（先替视图把待取行搬进存储）。 */
/* 参数说明：bus 串口总线，text 行文本。返回：命中为真。 */
bool hasLogLine(pages::SerialBus &bus, const QString &text)
{
    joytool::LogBuffer *buffer = bus.logBuffer();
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

/* 状态行当前文字。参数说明：panel 升级页。返回：标签文本。 */
QString statusText(pages::UpgradePanel &panel)
{
    QLabel *label = panel.findChild<QLabel *>(QStringLiteral("upgradeStatusLabel"));
    return label == nullptr ? QString() : label->text();
}

/* 等状态行变成指定文案。参数说明：panel 升级页，text 期望文案，timeoutMs 超时。返回：true 表示等到了。 */
bool waitForStatus(pages::UpgradePanel &panel, const QString &text, int timeoutMs = 3000)
{
    return QTest::qWaitFor([&panel, &text]()
    {
        return statusText(panel) == text;
    }, timeoutMs);
}

/* 等端口写出里某个命令字的 CIAS 帧达到指定个数。 */
/* 参数说明：port 假端口，commandId 命令字，atLeast 至少几个，timeoutMs 超时。返回：true 表示等到了。 */
bool waitForCiasFrames(FakeBytePort &port, quint16 commandId, int atLeast, int timeoutMs = 3000)
{
    return QTest::qWaitFor([&port, commandId, atLeast]()
    {
        return countCiasFrames(port.written(), commandId) >= atLeast;
    }, timeoutMs);
}
}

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
    void startWritesBridgeFrameAndDisablesButtons();
    void handshakeRetriesThreeTimesThenFails();
    void ackDrivesProgressAndCompletes();
    void checksumErrorResendsSamePacket();
    void deviceFailAborts();
    void cancelStopsTransfer();
    void cancelDuringBridgeWait();
    void singlePacketStopsAfterHundredAttempts();
    void finishFailureReportsCode();
    void finishTimeoutReportsNoResponse();
    void ignoresNonOtaAndJunkBytes();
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
 * 开始升级：写 9 字节进入桥接帧、按钮切换、进度归零，随后发 OTA_START (FB-256、FB-268、FB-270)。
 * 参数：无。返回：无。
 */
void TestUpgradePanel::startWritesBridgeFrameAndDisablesButtons()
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
 * 三次握手都超时后按失败收尾，正好写了三次 OTA_START (FB-270、FB-271)。
 * 参数：无。返回：无。
 */
void TestUpgradePanel::handshakeRetriesThreeTimesThenFails()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    Rig rig;
    QVERIFY(rig.connectPort());
    rig.panel.setTiming({10, 10, 5, 5});
    rig.panel.setFirmwarePath(writeFirmware(dir, 10));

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
}

/*
 * 逐片确认推进度、末尾 DATA_FINISH 成功置 100，退出桥接后切回文本模式 (FB-273、FB-277、FB-280)。
 * 参数：无。返回：无。
 */
void TestUpgradePanel::ackDrivesProgressAndCompletes()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    Rig rig;
    QVERIFY(rig.connectPort());
    rig.panel.setTiming({1000, 1000, 5, 20});
    rig.panel.setFirmwarePath(writeFirmware(dir, 2040));
    QProgressBar *bar = rig.panel.findChild<QProgressBar *>(QStringLiteral("upgradeProgressBar"));
    QVERIFY(bar != nullptr);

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
void TestUpgradePanel::checksumErrorResendsSamePacket()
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
 * 取消：写监视日志、状态行变「已取消」、不再发分片、按钮复位 (FB-261、FB-272)。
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
}

/*
 * 同一片最多发 100 次，然后按「重试 100 次失败」中止 (FB-276)。
 * 参数：无。返回：无。
 */
void TestUpgradePanel::singlePacketStopsAfterHundredAttempts()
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
void TestUpgradePanel::ignoresNonOtaAndJunkBytes()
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
