#include <QtTest>

#include "protocol/cias.h"

// CIAS 帧单测：覆盖基线表 FB-270、FB-282。
// 向量按源码的 struct.pack("<IHHHHI", magic, sum(payload)&0xFFFF, cmd, len, 0x0001, 0x12345678) 推算：
//   0x5A5AA5A5 小端是 A5 A5 5A 5A；0x12345678 小端是 78 56 34 12；
//   命令 0x0501 + 负载 00 00 02 00(小端 131072) 的校验和 = 0+0+2+0 = 0x0002。

namespace
{
// 把 "A5 A5 5A 5A" 这种空格分隔十六进制文本转成字节。
QByteArray hexBytes(const QString &text)
{
    QString compact = text;
    compact.remove(QLatin1Char(' '));
    return QByteArray::fromHex(compact.toLatin1());
}
}

class TestProtocolCias : public QObject
{
    Q_OBJECT

private slots:
    // FB-270：OTA_START 帧的完整字节与 4 字节小端长度。
    void buildStartFrame();
    // FB-270：空负载帧的校验和为 0，帧长 16 字节。
    void buildFrameWithoutPayload();
    // FB-282：校验和是负载字节求和取低 16 位。
    void checksumSumsPayload();
    // FB-282：帧头校验和与负载重算值一致时才算有效。
    void checksumValidationDetectsTamper();
    // FB-282：magic 前的杂字节丢弃后仍能取到这一帧。
    void splitterDropsBytesBeforeMagic();
    // FB-282：假 magic 且长度 0xFFFF 时不卡死，紧随其后的合法帧照常解析。
    void splitterResyncsAfterFakeMagic();
    // FB-282：半帧先挂起，补足字节后才成帧。
    void splitterWaitsForFullFrame();
    // FB-282：粘包的两帧一次喂入按顺序取到两条。
    void splitterHandlesStickyFrames();
    // FB-282：magic 被读切断时先留在缓冲里等下一段。
    void splitterKeepsSplitMagic();
    // FB-282：没有 magic 时只留末尾 3 字节。
    void splitterKeepsOnlyMagicTail();
    // FB-282：非 OTA 命令帧也照样抽出，由调用方决定用不用。
    void splitterReturnsAnyCommand();
};

void TestProtocolCias::buildStartFrame()
{
    const QByteArray frame = protocol::buildCiasFrame(0x0501, hexBytes(QStringLiteral("00 00 02 00")));
    QCOMPARE(frame, hexBytes(QStringLiteral(
        "A5 A5 5A 5A 02 00 01 05 04 00 01 00 78 56 34 12 00 00 02 00")));
    QCOMPARE(frame.size(), protocol::kCiasHeaderSize + 4);
}

void TestProtocolCias::buildFrameWithoutPayload()
{
    const QByteArray frame = protocol::buildCiasFrame(0x0503, QByteArray());
    QCOMPARE(frame, hexBytes(QStringLiteral("A5 A5 5A 5A 00 00 03 05 00 00 01 00 78 56 34 12")));
    QCOMPARE(frame.size(), protocol::kCiasHeaderSize);
}

void TestProtocolCias::checksumSumsPayload()
{
    // 8 个 0xAA 求和 = 8 * 170 = 1360 = 0x0550。
    QCOMPARE(protocol::ciasChecksumOf(QByteArray(8, static_cast<char>(0xAA))), quint16(0x0550));
    QCOMPARE(protocol::ciasChecksumOf(QByteArray()), quint16(0));
    // 超过 16 位时只留低 16 位。
    QCOMPARE(protocol::ciasChecksumOf(QByteArray(256, static_cast<char>(0xFF))), quint16(0xFF00));
}

void TestProtocolCias::checksumValidationDetectsTamper()
{
    protocol::CiasStreamSplitter splitter;
    splitter.append(protocol::buildCiasFrame(0x0503, hexBytes(QStringLiteral("01 02 03"))));
    QVector<protocol::CiasFrame> frames = splitter.takeFrames();
    QCOMPARE(frames.size(), 1);
    QCOMPARE(protocol::hasValidCiasChecksum(frames.at(0)), true);
    frames[0].payload[0] = static_cast<char>(0x02);
    QCOMPARE(protocol::hasValidCiasChecksum(frames.at(0)), false);
}

void TestProtocolCias::splitterDropsBytesBeforeMagic()
{
    protocol::CiasStreamSplitter splitter;
    splitter.append(hexBytes(QStringLiteral("11 22 33"))
        + protocol::buildCiasFrame(0x0503, QByteArray()));
    const QVector<protocol::CiasFrame> frames = splitter.takeFrames();
    QCOMPARE(frames.size(), 1);
    QCOMPARE(frames.at(0).commandId, quint16(0x0503));
    QCOMPARE(splitter.pendingByteCount(), 0);
}

void TestProtocolCias::splitterResyncsAfterFakeMagic()
{
    // 假帧头: magic 对但声明负载 0xFFFF，超过 2048 上限，必须前移一字节重找。
    const QByteArray fakeHeader = hexBytes(QStringLiteral(
        "A5 A5 5A 5A 00 00 03 05 FF FF 01 00 78 56 34 12"));
    protocol::CiasStreamSplitter splitter;
    splitter.append(fakeHeader + protocol::buildCiasFrame(0x0515, QByteArray()));
    const QVector<protocol::CiasFrame> frames = splitter.takeFrames();
    QCOMPARE(frames.size(), 1);
    QCOMPARE(frames.at(0).commandId, quint16(0x0515));
}

void TestProtocolCias::splitterWaitsForFullFrame()
{
    const QByteArray frame = protocol::buildCiasFrame(0x0514, hexBytes(QStringLiteral("07 00 00 00")));
    protocol::CiasStreamSplitter splitter;
    splitter.append(frame.left(10));
    QCOMPARE(splitter.takeFrames().size(), 0);
    QCOMPARE(splitter.pendingByteCount(), 10);
    splitter.append(frame.mid(10));
    const QVector<protocol::CiasFrame> frames = splitter.takeFrames();
    QCOMPARE(frames.size(), 1);
    QCOMPARE(frames.at(0).payload, hexBytes(QStringLiteral("07 00 00 00")));
}

void TestProtocolCias::splitterHandlesStickyFrames()
{
    protocol::CiasStreamSplitter splitter;
    splitter.append(protocol::buildCiasFrame(0x0502, hexBytes(QStringLiteral("01 00")))
        + protocol::buildCiasFrame(0x050F, QByteArray()));
    const QVector<protocol::CiasFrame> frames = splitter.takeFrames();
    QCOMPARE(frames.size(), 2);
    QCOMPARE(frames.at(0).commandId, quint16(0x0502));
    QCOMPARE(frames.at(1).commandId, quint16(0x050F));
}

void TestProtocolCias::splitterKeepsSplitMagic()
{
    const QByteArray frame = protocol::buildCiasFrame(0x0503, QByteArray());
    protocol::CiasStreamSplitter splitter;
    splitter.append(frame.left(2));
    QCOMPARE(splitter.takeFrames().size(), 0);
    QCOMPARE(splitter.pendingByteCount(), 2);
    splitter.append(frame.mid(2));
    QCOMPARE(splitter.takeFrames().size(), 1);
}

void TestProtocolCias::splitterKeepsOnlyMagicTail()
{
    protocol::CiasStreamSplitter splitter;
    splitter.append(QByteArray(10, static_cast<char>(0x00)));
    QCOMPARE(splitter.takeFrames().size(), 0);
    QCOMPARE(splitter.pendingByteCount(), 3);
    splitter.clear();
    QCOMPARE(splitter.pendingByteCount(), 0);
}

void TestProtocolCias::splitterReturnsAnyCommand()
{
    protocol::CiasStreamSplitter splitter;
    splitter.append(protocol::buildCiasFrame(0x0102, hexBytes(QStringLiteral("AA"))));
    const QVector<protocol::CiasFrame> frames = splitter.takeFrames();
    QCOMPARE(frames.size(), 1);
    QCOMPARE(frames.at(0).commandId, quint16(0x0102));
}

QTEST_GUILESS_MAIN(TestProtocolCias)

#include "test_protocol_cias.moc"
