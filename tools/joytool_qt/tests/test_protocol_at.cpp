#include <QtTest>

#include "protocol/at.h"

// AT 帧相关单测：覆盖基线表 FB-046、FB-142、FB-143、FB-145、FB-175、FB-201、FB-268。
// 向量说明：FB-142 明确给出组帧 (0x0402, 0x32) 的期望字节；其余向量按同一规则手算校验和。

namespace
{
// 把 "41 54 00 01" 这种空格分隔的十六进制文本转成字节，方便对照基线里的字节串。
QByteArray hexBytes(const QString &text)
{
    QString compact = text;
    compact.remove(QLatin1Char(' '));
    return QByteArray::fromHex(compact.toLatin1());
}
}

class TestProtocolAt : public QObject
{
    Q_OBJECT

private slots:
    // FB-142：组帧 (0x0402, 0x32) 的期望字节 41 54 00 01 04 02 00 01 32 CF。
    void buildFrameUsesSumChecksum();
    // FB-142：空负载时长度字段为 00 00。
    void buildFrameWithEmptyPayload();
    // FB-268：进入透传的 0x0F0B 空负载帧，校验和 0xB0。
    void buildPassthroughFrame();
    // FB-175：PID 干扰帧 aid=0x0105、载荷 06，校验和 0xA3。
    void buildPidFrame();
    // FB-145：合法帧能被找到，长度/下标/完整性正确。
    void findFrameReturnsCompleteFrame();
    // FB-145：校验和错误时不算可信帧。
    void findFrameRejectsBadChecksum();
    // FB-145：只给半帧时报告帧头可信但没到齐。
    void findFrameReportsIncompleteFrame();
    // FB-145：文本里的 "AT" 字样不能被当成帧头。
    void findFrameIgnoresAsciiArtText();
    // FB-145：声明长度超过 512 的候选帧头不可信。
    void findFrameRejectsOversizedPayload();
    // FB-145：帧前残行与帧后文本拼回同一行。
    void splitterRejoinsTextAcrossFrame();
    // FB-201：一帧拆成 1 字节 + 剩余两部分先后喂入仍解出。
    void splitterAcceptsSplitFrameHeader();
    // FB-145：帧间垃圾字节既不当帧，也不丢，留在缓冲里。
    void splitterKeepsGarbageBeforeFrame();
    // FB-145：粘包的两帧一次喂入得到两条帧事件。
    void splitterHandlesStickyFrames();
    // FB-145：声明长度比实际长的帧先挂起，补足字节后才成帧。
    void splitterWaitsForDeclaredLength();
    // FB-145：文本行去行尾 CR、去 ANSI 颜色码、坏字节换替换符。
    void splitterDecodesTextLine();
    // FB-145：连续换行产生的空行也要作为一行切出来。
    void splitterKeepsEmptyLine();
    // FB-175：整帧拆成命令字/负载/原始字节。
    void parseFrameFields();
    // FB-046：三种日志行首格式与无法识别的情况。
    void parseLevelRecognizesPrefixes();
    // FB-143：只有 HEX 且前四字节是 AT 帧头时才取请求命令字。
    void requestAidOfChecksHexAndSignature();
    // 断开串口时清空残余字节与未取走的事件。
    void splitterClearDropsPendingBytes();
};

void TestProtocolAt::buildFrameUsesSumChecksum()
{
    const QByteArray frame = protocol::buildAtFrame(0x0402, QByteArray(1, static_cast<char>(0x32)));
    QCOMPARE(frame, hexBytes(QStringLiteral("41 54 00 01 04 02 00 01 32 CF")));
    QCOMPARE(frame.size(), 10);
}

void TestProtocolAt::buildFrameWithEmptyPayload()
{
    // 0x41+0x54+0x00+0x01+0x04+0x01 = 0x9B。
    const QByteArray frame = protocol::buildAtFrame(0x0401, QByteArray());
    QCOMPARE(frame, hexBytes(QStringLiteral("41 54 00 01 04 01 00 00 9B")));
    QCOMPARE(frame.mid(6, 2), hexBytes(QStringLiteral("00 00")));
}

void TestProtocolAt::buildPassthroughFrame()
{
    // 0x41+0x54+0x00+0x01+0x0F+0x0B = 0xB0。
    const QByteArray frame = protocol::buildAtFrame(0x0F0B, QByteArray());
    QCOMPARE(frame, hexBytes(QStringLiteral("41 54 00 01 0F 0B 00 00 B0")));
}

void TestProtocolAt::buildPidFrame()
{
    // 0x41+0x54+0x00+0x01+0x01+0x05+0x00+0x01+0x06 = 0xA3。
    const QByteArray frame = protocol::buildAtFrame(0x0105, QByteArray(1, static_cast<char>(0x06)));
    QCOMPARE(frame, hexBytes(QStringLiteral("41 54 00 01 01 05 00 01 06 A3")));
}

void TestProtocolAt::findFrameReturnsCompleteFrame()
{
    const QByteArray frame = protocol::buildAtFrame(0x8801, QByteArray(1, static_cast<char>(0x00)));
    const protocol::AtFrameSearch search = protocol::findAtFrame(frame);
    QCOMPARE(search.index, 0);
    QCOMPARE(search.totalLength, frame.size());
    QCOMPARE(search.complete, true);
}

void TestProtocolAt::findFrameRejectsBadChecksum()
{
    QByteArray frame = protocol::buildAtFrame(0x0402, QByteArray(1, static_cast<char>(0x32)));
    frame[frame.size() - 1] = static_cast<char>(0xCE);
    const protocol::AtFrameSearch search = protocol::findAtFrame(frame);
    QCOMPARE(search.index, -1);
    QCOMPARE(search.complete, false);
}

void TestProtocolAt::findFrameReportsIncompleteFrame()
{
    const QByteArray frame = protocol::buildAtFrame(0x0801, QByteArray(4, static_cast<char>(0x00)));
    // 帧头 8 字节到齐、负载没到齐: 帧头可信但整帧没凑满。
    const protocol::AtFrameSearch search = protocol::findAtFrame(frame.left(8));
    QCOMPARE(search.index, 0);
    QCOMPARE(search.totalLength, frame.size());
    QCOMPARE(search.complete, false);
    // 连帧头 8 字节都没有时按源码规则不认帧，字节由解复用留在缓冲里等后续拼回。
    QCOMPARE(protocol::findAtFrame(frame.left(6)).index, -1);
}

void TestProtocolAt::findFrameIgnoresAsciiArtText()
{
    QByteArray text = QStringLiteral("AT ready, 41 54 00 01 in text\n").toUtf8();
    QCOMPARE(protocol::findAtFrame(text).index, -1);
    // 帧头上限不足 8 字节时同样不当成帧。
    QCOMPARE(protocol::findAtFrame(hexBytes(QStringLiteral("41 54 00 01 08"))).index, -1);
}

void TestProtocolAt::findFrameRejectsOversizedPayload()
{
    // 声明长度 0x0201 = 513，超过 512 上限，整条候选帧头不可信。
    const QByteArray buffer = hexBytes(QStringLiteral("41 54 00 01 04 02 02 01 00"));
    QCOMPARE(protocol::findAtFrame(buffer).index, -1);
}

void TestProtocolAt::splitterRejoinsTextAcrossFrame()
{
    protocol::AtStreamSplitter splitter;
    const QByteArray frame = protocol::buildAtFrame(0x8401, QByteArray(1, static_cast<char>(0x05)));
    splitter.append(QStringLiteral("boot ok").toUtf8() + frame + QByteArray("tail\n"));
    const QVector<protocol::AtEvent> events = splitter.takeEvents();
    QCOMPARE(events.size(), 2);
    QVERIFY(events.at(0).kind == protocol::AtEventKind::Frame);
    QCOMPARE(events.at(0).frame.commandId, quint16(0x8401));
    QVERIFY(events.at(1).kind == protocol::AtEventKind::TextLine);
    QCOMPARE(events.at(1).text, QStringLiteral("boot oktail"));
    QCOMPARE(splitter.pendingByteCount(), 0);
}

void TestProtocolAt::splitterAcceptsSplitFrameHeader()
{
    const QByteArray frame = protocol::buildAtFrame(0x0801, hexBytes(QStringLiteral("00 02 00 00")));
    protocol::AtStreamSplitter splitter;
    splitter.append(frame.left(1));
    QCOMPARE(splitter.takeEvents().size(), 0);
    splitter.append(frame.mid(1));
    const QVector<protocol::AtEvent> events = splitter.takeEvents();
    QCOMPARE(events.size(), 1);
    QVERIFY(events.at(0).kind == protocol::AtEventKind::Frame);
    QCOMPARE(events.at(0).frame.commandId, quint16(0x0801));
    QCOMPARE(events.at(0).frame.payload, hexBytes(QStringLiteral("00 02 00 00")));
}

void TestProtocolAt::splitterKeepsGarbageBeforeFrame()
{
    protocol::AtStreamSplitter splitter;
    const QByteArray frame = protocol::buildAtFrame(0x8801, QByteArray(1, static_cast<char>(0x00)));
    splitter.append(hexBytes(QStringLiteral("01 02")) + frame);
    const QVector<protocol::AtEvent> events = splitter.takeEvents();
    QCOMPARE(events.size(), 1);
    QVERIFY(events.at(0).kind == protocol::AtEventKind::Frame);
    // 垃圾字节没有换行，按残行留在缓冲里等后续字节拼回。
    QCOMPARE(splitter.pendingByteCount(), 2);
}

void TestProtocolAt::splitterHandlesStickyFrames()
{
    protocol::AtStreamSplitter splitter;
    splitter.append(protocol::buildAtFrame(0x8801, QByteArray(1, static_cast<char>(0x00)))
        + protocol::buildAtFrame(0x8802, QByteArray()));
    const QVector<protocol::AtEvent> events = splitter.takeEvents();
    QCOMPARE(events.size(), 2);
    QCOMPARE(events.at(0).frame.commandId, quint16(0x8801));
    QCOMPARE(events.at(1).frame.commandId, quint16(0x8802));
    QCOMPARE(events.at(1).frame.payload.size(), 0);
}

void TestProtocolAt::splitterWaitsForDeclaredLength()
{
    // 声明负载 5 字节，实际只给了 1 字节加校验和，整帧还没到齐。
    protocol::AtStreamSplitter splitter;
    splitter.append(hexBytes(QStringLiteral("41 54 00 01 01 05 00 05 06")));
    QCOMPARE(splitter.takeEvents().size(), 0);
    QCOMPARE(splitter.pendingByteCount(), 9);
}

void TestProtocolAt::splitterDecodesTextLine()
{
    protocol::AtStreamSplitter splitter;
    splitter.append(QByteArray("x \x1b[31mred\x1b[0m\r\n"));
    splitter.append(QByteArray("bad \xff tail\n"));
    const QVector<protocol::AtEvent> events = splitter.takeEvents();
    QCOMPARE(events.size(), 2);
    QCOMPARE(events.at(0).text, QStringLiteral("x red"));
    QCOMPARE(events.at(1).text, QStringLiteral("bad \uFFFD tail"));
}

void TestProtocolAt::splitterKeepsEmptyLine()
{
    protocol::AtStreamSplitter splitter;
    splitter.append(QByteArray("first\n\nrest"));
    const QVector<protocol::AtEvent> events = splitter.takeEvents();
    QCOMPARE(events.size(), 2);
    QCOMPARE(events.at(0).text, QStringLiteral("first"));
    QCOMPARE(events.at(1).text, QString());
    QCOMPARE(splitter.pendingByteCount(), 4);
}

void TestProtocolAt::parseFrameFields()
{
    const QByteArray frame = protocol::buildAtFrame(0x0105, QByteArray(1, static_cast<char>(0x06)));
    const protocol::AtFrame parsed = protocol::parseAtFrame(frame);
    QCOMPARE(parsed.commandId, quint16(0x0105));
    QCOMPARE(parsed.payload, QByteArray(1, static_cast<char>(0x06)));
    QCOMPARE(parsed.raw, frame);
}

void TestProtocolAt::parseLevelRecognizesPrefixes()
{
    QCOMPARE(protocol::parseLevel(QStringLiteral("[W][x")), QStringLiteral("W"));
    QCOMPARE(protocol::parseLevel(QStringLiteral("E [07-28 01:54:26.338] tag:")), QStringLiteral("E"));
    QCOMPARE(protocol::parseLevel(QStringLiteral("D (123) tag:")), QStringLiteral("D"));
    QCOMPARE(protocol::parseLevel(QStringLiteral("hello")), QStringLiteral("RAW"));
    QCOMPARE(protocol::parseLevel(QStringLiteral("i [x")), QStringLiteral("RAW"));
    QCOMPARE(protocol::parseLevel(QString()), QStringLiteral("RAW"));
}

void TestProtocolAt::requestAidOfChecksHexAndSignature()
{
    const QString pidFrame = QStringLiteral("41 54 00 01 04 1E 00 02 00 19");
    QCOMPARE(protocol::requestAidOf(pidFrame, true).value_or(0), quint16(0x041E));
    QCOMPARE(protocol::requestAidOf(pidFrame, false).has_value(), false);
    // 逗号与换行也当分隔符。
    QCOMPARE(protocol::requestAidOf(QStringLiteral("41,54,00,01,04,1e,00,02,00,19"), true).value_or(0),
        quint16(0x041E));
    QCOMPARE(protocol::requestAidOf(QStringLiteral("41 55 00 01 AA BB 00 00 00"), true).has_value(),
        false);
    QCOMPARE(protocol::requestAidOf(QStringLiteral("41 54"), true).has_value(), false);
    QCOMPARE(protocol::requestAidOf(QStringLiteral("41 54 00 01 0"), true).has_value(), false);
    QCOMPARE(protocol::requestAidOf(QStringLiteral("zz"), true).has_value(), false);
    QCOMPARE(protocol::requestAidOf(QString(), true).has_value(), false);
}

void TestProtocolAt::splitterClearDropsPendingBytes()
{
    protocol::AtStreamSplitter splitter;
    splitter.append(QByteArray("half"));
    QCOMPARE(splitter.pendingByteCount(), 4);
    splitter.clear();
    QCOMPARE(splitter.pendingByteCount(), 0);
    QCOMPARE(splitter.takeEvents().size(), 0);
}

QTEST_GUILESS_MAIN(TestProtocolAt)

#include "test_protocol_at.moc"
