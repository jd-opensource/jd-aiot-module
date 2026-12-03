#include "transport/xmodem.h"

#include <QSignalSpy>
#include <QTest>
#include <QtEndian>

#include <memory>

#include "protocol/at.h"
#include "protocol/crc16.h"

namespace
{
// 假通道：收下状态机发出的字节，按假时钟供状态机取回包。
struct FakeChannel
{
    QByteArray sent;        // 状态机发出去的字节
    QByteArray incoming;    // 待被状态机取走的字节
    qint64 nowMs = 0;       // 假时钟，毫秒
};

// 按 XMODEM 格式拼一帧：头 + id + ~id + 块数据 + CRC16 高字节先发。
QByteArray makeDataFrame(quint8 packetId, const QByteArray &payload, bool bigBlock)
{
    const int blockBytes = bigBlock ? 1024 : 128;
    QByteArray body = payload.left(blockBytes);
    while (body.size() < blockBytes)
    {
        body.append(static_cast<char>(0x1A));
    }
    QByteArray frame;
    frame.append(static_cast<char>(bigBlock ? 0x02 : 0x01));
    frame.append(static_cast<char>(packetId));
    frame.append(static_cast<char>(0xFF - packetId));
    frame.append(body);
    const quint16 crc = protocol::crc16Xmodem(body);
    frame.append(static_cast<char>((crc >> 8) & 0xFF));
    frame.append(static_cast<char>(crc & 0xFF));
    return frame;
}

// 拼一帧负载全是固定字节的数据帧，测试内容本身不重要。
QByteArray makeFilledFrame(quint8 packetId, int size, char fill, bool bigBlock = false)
{
    return makeDataFrame(packetId, QByteArray(size, fill), bigBlock);
}
}

// 测试夹具：把假通道、状态机和信号探针捆在一起，测试只描述喂什么、期望什么。
class XmodemHarness
{
public:
    XmodemHarness()
        : receiver(
              [this](const QByteArray &bytes) { channel.sent += bytes; },
              [this]()
              {
                  const QByteArray taken = channel.incoming;
                  channel.incoming.clear();
                  return taken;
              },
              [this]() { return channel.nowMs; })
    {
        milestoneSpy = std::make_unique<QSignalSpy>(&receiver, &transport::XmodemReceiver::milestone);
        logSpy = std::make_unique<QSignalSpy>(&receiver, &transport::XmodemReceiver::logLine);
        faultSpy = std::make_unique<QSignalSpy>(&receiver, &transport::XmodemReceiver::faultButtonsEnabled);
        packetSpy = std::make_unique<QSignalSpy>(&receiver, &transport::XmodemReceiver::packetStored);
        finishedSpy = std::make_unique<QSignalSpy>(&receiver, &transport::XmodemReceiver::finished);
        receiver.start();
    }

    // 推进假时钟并推一轮。
    void advance(qint64 deltaMs)
    {
        channel.nowMs += deltaMs;
        receiver.poll();
    }

    // 喂一段字节并推一轮。
    void feed(const QByteArray &bytes)
    {
        channel.incoming += bytes;
        receiver.poll();
    }

    // 走完握手：0x0801 回 0x8801，0x8802 切 XMODEM。
    void completeHandshake(qint64 firmwareBytes)
    {
        QByteArray sizeBytes(4, '\0');
        qToBigEndian<quint32>(static_cast<quint32>(firmwareBytes), sizeBytes.data());
        feed(protocol::buildAtFrame(0x0801, sizeBytes));
        feed(protocol::buildAtFrame(0x8802, QByteArray(1, '\x01')));
    }

    bool sentContains(const QByteArray &needle) const
    {
        return channel.sent.contains(needle);
    }

    int countInSent(char value) const
    {
        return static_cast<int>(channel.sent.count(value));
    }

    bool milestoneContains(const QString &text) const
    {
        for (const QList<QVariant> &args : *milestoneSpy)
        {
            if (args.at(0).toString().contains(text))
            {
                return true;
            }
        }
        return false;
    }

    bool logContains(const QString &text) const
    {
        for (const QList<QVariant> &args : *logSpy)
        {
            if (args.at(1).toString().contains(text))
            {
                return true;
            }
        }
        return false;
    }

    std::unique_ptr<QSignalSpy> milestoneSpy;   // milestone 文本
    std::unique_ptr<QSignalSpy> logSpy;         // 普通日志
    std::unique_ptr<QSignalSpy> faultSpy;       // 故障按钮可用
    std::unique_ptr<QSignalSpy> packetSpy;      // 收到的包
    std::unique_ptr<QSignalSpy> finishedSpy;    // 本轮收尾
    FakeChannel channel;                        // 假通道
    transport::XmodemReceiver receiver;         // 被测状态机
};

class TestXmodemEngine : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void acceptsWriteOtaStartHandshake();
    void warnsUnexpectedHandshakeAid();
    void receivesFirmwareAndCompletesOnEot();
    void reAcksDuplicatePacketWithoutRewriting();
    void failsAfterRepeatedBadCrc();
    void timesOutWhenFirstPacketNeverComes();
    void abortsWhenTransferGoesSilent();
    void cancelsRoundOnce();
    void faultCanAbortSendsDoubleCan();
    void faultDropAckSilencesDataAck();
    void faultPidRebootSendsPidFrames();
    void faultEotNackOnceThenAck();
    void faultEotNoAckDropsAck();
    void faultNackNextRejectsOnePacket();
    void switchesTo1KBlockMode();
    void wrapsSequenceFromFfTo01();
    void truncatesTailByFirmwareSize();
    void losesFrameWhenHeaderArrivesInSixBytes();
};

void TestXmodemEngine::initTestCase()
{
    qRegisterMetaType<transport::XmodemLogLevel>("transport::XmodemLogLevel");
}

// 收到 WRITE_OTA_START：回 0x8801 接受，并按 128 字节估算总包数 (serial_page.py:4562-4574)。
void TestXmodemEngine::acceptsWriteOtaStartHandshake()
{
    XmodemHarness harness;
    QByteArray sizeBytes(4, '\0');
    qToBigEndian<quint32>(131072, sizeBytes.data());
    harness.feed(protocol::buildAtFrame(0x0801, sizeBytes));

    QVERIFY(harness.sentContains(protocol::buildAtFrame(0x8801, QByteArray(1, '\x00'))));
    QVERIFY(harness.milestoneContains(QStringLiteral("收到 WRITE_OTA_START, 固件 131072 字节 (1024 包)")));
    QCOMPARE(harness.receiver.firmwareSize(), qint64(131072));
    QCOMPARE(harness.receiver.totalPackets(), 1024);

    harness.advance(500);
    QVERIFY(harness.sentContains(protocol::buildAtFrame(0x0802)));
}

// 握手阶段收到别的命令字：记一条 warn，不切阶段 (serial_page.py:4585-4586)。
void TestXmodemEngine::warnsUnexpectedHandshakeAid()
{
    XmodemHarness harness;
    harness.feed(protocol::buildAtFrame(0x0105, QByteArray(1, '\x06')));

    QVERIFY(harness.logContains(QStringLiteral("!! 握手阶段收到未预期 aid=0x0105")));
    QVERIFY(!harness.sentContains(protocol::buildAtFrame(0x8801, QByteArray(1, '\x00'))));
    QCOMPARE(harness.receiver.stats().packets, 0);
}

// 正常传输：两块数据各回一个 ACK，EOT 回 ACK 并按成功收尾 (serial_page.py:4595-4611)。
void TestXmodemEngine::receivesFirmwareAndCompletesOnEot()
{
    XmodemHarness harness;
    harness.completeHandshake(300);
    QCOMPARE(harness.faultSpy->count(), 1);

    harness.feed(makeFilledFrame(1, 128, 'A'));
    harness.feed(makeFilledFrame(2, 128, 'B'));
    QCOMPARE(harness.packetSpy->count(), 2);
    QCOMPARE(harness.receiver.stats().bytes, qint64(256));
    QCOMPARE(harness.countInSent(static_cast<char>(0x06)), 2);

    harness.feed(QByteArray(1, static_cast<char>(0x04)));
    QCOMPARE(harness.finishedSpy->count(), 1);
    QCOMPARE(harness.finishedSpy->at(0).at(0).toBool(), true);
    QVERIFY(harness.milestoneContains(QStringLiteral("完成 2 包 / 256 字节")));
    QCOMPARE(harness.receiver.isRunning(), false);
}

// 对端没收到 ACK 会重发同一包：只回 ACK，不重复写盘 (serial_page.py:4681-4683)。
void TestXmodemEngine::reAcksDuplicatePacketWithoutRewriting()
{
    XmodemHarness harness;
    harness.completeHandshake(256);
    harness.feed(makeFilledFrame(1, 128, 'A'));
    const QByteArray firstFrame = makeFilledFrame(1, 128, 'A');
    harness.feed(firstFrame);

    QCOMPARE(harness.packetSpy->count(), 1);
    QCOMPARE(harness.receiver.stats().bytes, qint64(128));
    QCOMPARE(harness.countInSent(static_cast<char>(0x06)), 2);
    QCOMPARE(harness.receiver.stats().badPackets, 0);
}

// 同一个包连续两次 CRC 错：各回一个 NACK，坏包计数累加，对端 CAN 后按失败收尾。
void TestXmodemEngine::failsAfterRepeatedBadCrc()
{
    XmodemHarness harness;
    harness.completeHandshake(300);
    QByteArray broken = makeFilledFrame(1, 128, 'A');
    broken[broken.size() - 1] = static_cast<char>(0x00);
    broken[broken.size() - 2] = static_cast<char>(0x00);

    harness.feed(broken);
    harness.feed(broken);
    QCOMPARE(harness.receiver.stats().badPackets, 2);
    QCOMPARE(harness.countInSent(static_cast<char>(0x15)), 2);
    QCOMPARE(harness.packetSpy->count(), 0);
    QVERIFY(harness.logContains(QStringLiteral("!! 包 1: CRC 错 (收")));

    harness.feed(QByteArray(1, static_cast<char>(0x18)));
    QCOMPARE(harness.finishedSpy->count(), 1);
    QCOMPARE(harness.finishedSpy->at(0).at(0).toBool(), false);
    QVERIFY(harness.logContains(QStringLiteral("!! 对端 CAN 中止")));
}

// 切到 XMODEM 后等不到首包：每 1 秒发 C，60 秒后按失败收尾 (serial_page.py:4476-4483)。
void TestXmodemEngine::timesOutWhenFirstPacketNeverComes()
{
    XmodemHarness harness;
    harness.completeHandshake(300);
    for (int tick = 0; tick < 3; ++tick)
    {
        harness.advance(1000);
    }
    QVERIFY(harness.countInSent(static_cast<char>(0x43)) >= 2);

    harness.advance(58000);
    QCOMPARE(harness.finishedSpy->count(), 1);
    QCOMPARE(harness.finishedSpy->at(0).at(0).toBool(), false);
    QVERIFY(harness.logContains(QStringLiteral("!! 等待 ESP32 超时 (未收到 XMODEM 首包)")));
}

// 传输开始后 120 秒收不到任何字节判中断 (serial_page.py:4500-4506)。
void TestXmodemEngine::abortsWhenTransferGoesSilent()
{
    XmodemHarness harness;
    harness.completeHandshake(300);
    harness.feed(makeFilledFrame(1, 128, 'A'));
    harness.advance(119000);
    QCOMPARE(harness.finishedSpy->count(), 0);

    harness.advance(2000);
    QCOMPARE(harness.finishedSpy->count(), 1);
    QCOMPARE(harness.finishedSpy->at(0).at(0).toBool(), false);
    QVERIFY(harness.logContains(QStringLiteral("!! 传输中断 (120s 无数据)")));
}

// 用户取消：立即按失败收尾，且只收尾一次。
void TestXmodemEngine::cancelsRoundOnce()
{
    XmodemHarness harness;
    harness.receiver.cancel();
    QCOMPARE(harness.finishedSpy->count(), 1);
    QCOMPARE(harness.finishedSpy->at(0).at(0).toBool(), false);
    harness.receiver.cancel();
    QCOMPARE(harness.finishedSpy->count(), 1);
    QCOMPARE(harness.receiver.isRunning(), false);
}

// 故障 1：CAN 中止 → 串口收到两个 0x18，本轮按失败收尾 (serial_page.py:4458-4465)。
void TestXmodemEngine::faultCanAbortSendsDoubleCan()
{
    XmodemHarness harness;
    transport::XmodemFaults faults;
    faults.canAbort = true;
    harness.receiver.setFaults(faults);
    harness.advance(10);

    QCOMPARE(harness.channel.sent, QByteArray("\x18\x18", 2));
    QVERIFY(harness.logContains(QStringLiteral("故障注入：已发送双 CAN")));
    QCOMPARE(harness.finishedSpy->count(), 1);
    QCOMPARE(harness.finishedSpy->at(0).at(0).toBool(), false);
}

// 故障 2：丢 ACK → 数据包不再回 0x06，只记一条丢弃日志 (serial_page.py:4444-4452)。
void TestXmodemEngine::faultDropAckSilencesDataAck()
{
    XmodemHarness harness;
    harness.completeHandshake(300);
    transport::XmodemFaults faults;
    faults.dropAck = true;
    harness.receiver.setFaults(faults);

    harness.feed(makeFilledFrame(1, 128, 'A'));
    QCOMPARE(harness.countInSent(static_cast<char>(0x06)), 0);
    QVERIFY(harness.logContains(QStringLiteral("故障注入：已丢弃数据 ACK")));
    QCOMPARE(harness.receiver.stats().packets, 1);
}

// 故障 3：MCU 重启/PID 干扰 → 每 0.5 秒发一帧 READ_PID，收到的数据丢弃 (serial_page.py:4466-4478)。
void TestXmodemEngine::faultPidRebootSendsPidFrames()
{
    XmodemHarness harness;
    harness.completeHandshake(300);
    transport::XmodemFaults faults;
    faults.pidReboot = true;
    harness.receiver.setFaults(faults);
    harness.advance(10);
    QVERIFY(harness.logContains(QStringLiteral("故障注入：MCU 重启，开始发送 PID 干扰帧")));
    QVERIFY(harness.channel.sent.contains(protocol::buildAtFrame(0x0105, QByteArray(1, '\x06'))));

    harness.feed(makeFilledFrame(1, 128, 'A'));
    QCOMPARE(harness.packetSpy->count(), 0);
    const int sentBefore = harness.channel.sent.size();
    harness.advance(500);
    QVERIFY(harness.channel.sent.size() > sentBefore);
}

// 故障 4：EOT 首次 NACK → 第一次回 0x15，第二次正常回 ACK 并完成 (serial_page.py:4597-4601)。
void TestXmodemEngine::faultEotNackOnceThenAck()
{
    XmodemHarness harness;
    harness.completeHandshake(300);
    harness.feed(makeFilledFrame(1, 128, 'A'));
    transport::XmodemFaults faults;
    faults.eotNackOnce = true;
    harness.receiver.setFaults(faults);

    harness.feed(QByteArray(1, static_cast<char>(0x04)));
    QCOMPARE(harness.finishedSpy->count(), 0);
    QVERIFY(harness.logContains(QStringLiteral("故障注入：首次 EOT 已回复 NACK")));

    harness.feed(QByteArray(1, static_cast<char>(0x04)));
    QCOMPARE(harness.finishedSpy->count(), 1);
    QCOMPARE(harness.finishedSpy->at(0).at(0).toBool(), true);
}

// 故障 5：EOT 不 ACK → 一直不回 ACK，直到对端 CAN 中止 (serial_page.py:4602-4604)。
void TestXmodemEngine::faultEotNoAckDropsAck()
{
    XmodemHarness harness;
    harness.completeHandshake(300);
    harness.feed(makeFilledFrame(1, 128, 'A'));
    const int ackBefore = harness.countInSent(static_cast<char>(0x06));
    transport::XmodemFaults faults;
    faults.eotNoAck = true;
    harness.receiver.setFaults(faults);

    harness.feed(QByteArray(1, static_cast<char>(0x04)));
    harness.feed(QByteArray(1, static_cast<char>(0x04)));
    QCOMPARE(harness.countInSent(static_cast<char>(0x06)), ackBefore);
    QCOMPARE(harness.finishedSpy->count(), 0);
    QVERIFY(harness.logContains(QStringLiteral("故障注入：已丢弃 EOT ACK")));

    harness.feed(QByteArray(1, static_cast<char>(0x18)));
    QCOMPARE(harness.finishedSpy->count(), 1);
}

// 故障 6：下一包 NACK → 校验通过也回 NACK 并记坏包，重发后正常收下 (serial_page.py:4663-4668)。
void TestXmodemEngine::faultNackNextRejectsOnePacket()
{
    XmodemHarness harness;
    harness.completeHandshake(300);
    transport::XmodemFaults faults;
    faults.nackNext = true;
    harness.receiver.setFaults(faults);

    harness.feed(makeFilledFrame(1, 128, 'A'));
    QVERIFY(harness.logContains(QStringLiteral("故障注入：包 1 已回复 NACK")));
    QCOMPARE(harness.receiver.stats().badPackets, 1);
    QCOMPARE(harness.packetSpy->count(), 0);

    harness.feed(makeFilledFrame(1, 128, 'A'));
    QCOMPARE(harness.packetSpy->count(), 1);
    QVERIFY(harness.sentContains(QByteArray(1, static_cast<char>(0x06))));
}

// 首包是 STX 时切 XMODEM-1K，并按 1024 字节重算总包数 (serial_page.py:4633-4640)。
void TestXmodemEngine::switchesTo1KBlockMode()
{
    XmodemHarness harness;
    harness.completeHandshake(3072);
    QCOMPARE(harness.receiver.totalPackets(), 24);

    harness.feed(makeFilledFrame(1, 1024, 'A', true));
    QVERIFY(harness.logContains(QStringLiteral("XMODEM-1K 模式 (块 1024B, 共 3 包)")));
    QCOMPARE(harness.receiver.stats().blockSize, 1024);
    QCOMPARE(harness.receiver.totalPackets(), 3);
}

// 序号回绕：0xFF 的下一个是 0x01，不经过 0x00 (serial_page.py:4684)。
void TestXmodemEngine::wrapsSequenceFromFfTo01()
{
    XmodemHarness harness;
    harness.completeHandshake(400);
    harness.feed(makeFilledFrame(0xFF, 128, 'A'));
    QVERIFY(harness.logContains(QStringLiteral("!! 首包 id=255 (期望 1), 仍以其为基准")));
    harness.feed(makeFilledFrame(0x01, 128, 'B'));

    QCOMPARE(harness.receiver.stats().packets, 2);
    QCOMPARE(harness.receiver.stats().badPackets, 0);
    QCOMPARE(harness.packetSpy->count(), 2);
}

// 末包按固件实际大小截断，不把 0x1A 填充写进文件 (serial_page.py:4695-4708)。
void TestXmodemEngine::truncatesTailByFirmwareSize()
{
    XmodemHarness harness;
    harness.completeHandshake(200);
    harness.feed(makeFilledFrame(1, 128, 'A'));
    harness.feed(makeFilledFrame(2, 128, 'B'));

    QCOMPARE(harness.packetSpy->count(), 2);
    QCOMPARE(harness.packetSpy->at(0).at(1).toByteArray().size(), 128);
    QCOMPARE(harness.receiver.stats().bytes, qint64(200));
    const QByteArray tail = harness.packetSpy->at(1).at(1).toByteArray();
    QCOMPARE(tail.size(), 72);
    QVERIFY(!tail.contains(static_cast<char>(0x1A)));
}

// 疑似缺陷复刻：AT 帧头分 6 字节到达时，源码只留末尾 4 字节会把 0x41 裁掉，
// 之后补齐也拼不回整帧 (serial_page.py:4552-4553)，这里断言该行为被原样保留。
void TestXmodemEngine::losesFrameWhenHeaderArrivesInSixBytes()
{
    XmodemHarness harness;
    QByteArray sizeBytes(4, '\0');
    qToBigEndian<quint32>(300, sizeBytes.data());
    const QByteArray frame = protocol::buildAtFrame(0x0801, sizeBytes);

    harness.feed(frame.left(6));
    harness.feed(frame.mid(6));
    QCOMPARE(harness.milestoneSpy->count(), 0);
    QVERIFY(!harness.sentContains(protocol::buildAtFrame(0x8801, QByteArray(1, '\x00'))));
    QCOMPARE(harness.receiver.firmwareSize(), qint64(0));
}

QTEST_GUILESS_MAIN(TestXmodemEngine)
#include "test_xmodem_engine.moc"
