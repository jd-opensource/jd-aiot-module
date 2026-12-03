#include <QtTest>

#include "protocol/fmt.h"

// 回包负载解码单测：覆盖基线表 FB-144。
// 期望文本全部按 serial_page.py 的 fmt_at_payload 分支逐条人工对出来的。

namespace
{
// 把 "00 01 C0 A8" 这种空格分隔十六进制文本转成负载字节。
QByteArray hexBytes(const QString &text)
{
    QString compact = text;
    compact.remove(QLatin1Char(' '));
    return QByteArray::fromHex(compact.toLatin1());
}
}

class TestProtocolFmt : public QObject
{
    Q_OBJECT

private slots:
    // FB-144：status 三个已知码与未知码的显示。
    void statusNames();
    // FB-144：status 负载为空时退回自动规则，得到空串。
    void statusEmptyPayloadFallsBack();
    // FB-144：u8/u16/u32 都按大端无符号十进制显示。
    void unsignedNumbersAreBigEndian();
    // FB-144：负载不够长时退回自动规则。
    void shortPayloadFallsBackToAuto();
    // FB-144：str 带双引号，非 ASCII 字节显示成替换符。
    void stringKindQuotesAscii();
    // FB-144：raw 是空格分隔的大写十六进制。
    void rawKindUsesHexWithSpaces();
    // FB-144：audio_test 只有 8 字节时才按固定布局解。
    void audioTestPayloadLayout();
    // FB-144：8 字节但不是已知结果码时显示 0xHH。
    void audioTestUnknownResult();
    // FB-144：自动规则三种分支：带引号文本、1/2/4 字节数值、其它十六进制。
    void autoRulePicksByPayload();
    // FB-144：认不出的类型名一律走自动规则。
    void unknownKindUsesAutoRule();
    // FB-144：fmt 文本到类型的映射。
    void kindFromNameMapping();
};

void TestProtocolFmt::statusNames()
{
    QCOMPARE(protocol::formatPayload(hexBytes(QStringLiteral("00")), protocol::FmtKind::Status),
        QStringLiteral("OK"));
    QCOMPARE(protocol::formatPayload(hexBytes(QStringLiteral("FF")), protocol::FmtKind::Status),
        QStringLiteral("FAIL"));
    QCOMPARE(protocol::formatPayload(hexBytes(QStringLiteral("01")), protocol::FmtKind::Status),
        QStringLiteral("BAD_ARG"));
    QCOMPARE(protocol::formatPayload(hexBytes(QStringLiteral("07")), protocol::FmtKind::Status),
        QStringLiteral("0x07"));
}

void TestProtocolFmt::statusEmptyPayloadFallsBack()
{
    QCOMPARE(protocol::formatPayload(QByteArray(), protocol::FmtKind::Status), QString());
}

void TestProtocolFmt::unsignedNumbersAreBigEndian()
{
    QCOMPARE(protocol::formatPayload(hexBytes(QStringLiteral("2A")), protocol::FmtKind::U8),
        QStringLiteral("42"));
    QCOMPARE(protocol::formatPayload(hexBytes(QStringLiteral("01 02")), protocol::FmtKind::U16),
        QStringLiteral("258"));
    QCOMPARE(protocol::formatPayload(hexBytes(QStringLiteral("00 01 00 00")), protocol::FmtKind::U32),
        QStringLiteral("65536"));
}

void TestProtocolFmt::shortPayloadFallsBackToAuto()
{
    QCOMPARE(protocol::formatPayload(QByteArray(), protocol::FmtKind::U8), QString());
    QCOMPARE(protocol::formatPayload(hexBytes(QStringLiteral("01")), protocol::FmtKind::U16),
        QStringLiteral("0x01 (1)"));
    QCOMPARE(protocol::formatPayload(hexBytes(QStringLiteral("01 02")), protocol::FmtKind::U32),
        QStringLiteral("0x0102 (258)"));
}

void TestProtocolFmt::stringKindQuotesAscii()
{
    QCOMPARE(protocol::formatPayload(QByteArray("V1.2.3"), protocol::FmtKind::Str),
        QStringLiteral("\"V1.2.3\""));
    QCOMPARE(protocol::formatPayload(hexBytes(QStringLiteral("56 31 2E FF 33")), protocol::FmtKind::Str),
        QStringLiteral("\"V1.\uFFFD3\""));
}

void TestProtocolFmt::rawKindUsesHexWithSpaces()
{
    QCOMPARE(protocol::formatPayload(hexBytes(QStringLiteral("01 02 03")), protocol::FmtKind::Raw),
        QStringLiteral("01 02 03"));
    QCOMPARE(protocol::formatPayload(QByteArray(), protocol::FmtKind::Raw), QString());
}

void TestProtocolFmt::audioTestPayloadLayout()
{
    QCOMPARE(protocol::formatPayload(hexBytes(QStringLiteral("00 01 C0 A8 01 0A 1F 90")),
                 protocol::FmtKind::AudioTest),
        QStringLiteral("result=OK, enabled=1, ws=192.168.1.10:8080"));
    QCOMPARE(protocol::formatPayload(hexBytes(QStringLiteral("05 01 C0 A8 01 0A 1F 90")),
                 protocol::FmtKind::AudioTest),
        QStringLiteral("result=CLEANUP_FAIL, enabled=1, ws=192.168.1.10:8080"));
    QCOMPARE(protocol::formatPayload(hexBytes(QStringLiteral("02 00 C0 A8 04 09 1F 90")),
                 protocol::FmtKind::AudioTest),
        QStringLiteral("result=BUSY, enabled=0, ws=192.168.4.9:8080"));
}

void TestProtocolFmt::audioTestUnknownResult()
{
    QCOMPARE(protocol::formatPayload(hexBytes(QStringLiteral("09 01 C0 A8 01 0A 1F 90")),
                 protocol::FmtKind::AudioTest),
        QStringLiteral("result=0x09, enabled=1, ws=192.168.1.10:8080"));
    // 长度不是 8 字节时退回自动规则。
    QCOMPARE(protocol::formatPayload(hexBytes(QStringLiteral("00 01 C0 A8 01 0A 1F")),
                 protocol::FmtKind::AudioTest),
        QStringLiteral("00 01 C0 A8 01 0A 1F"));
}

void TestProtocolFmt::autoRulePicksByPayload()
{
    QCOMPARE(protocol::formatPayload(hexBytes(QStringLiteral("01 02")), protocol::FmtKind::Auto),
        QStringLiteral("0x0102 (258)"));
    QCOMPARE(protocol::formatPayload(QByteArray("abc"), protocol::FmtKind::Auto),
        QStringLiteral("\"abc\""));
    QCOMPARE(protocol::formatPayload(QByteArray(), protocol::FmtKind::Auto), QString());
    QCOMPARE(protocol::formatPayload(hexBytes(QStringLiteral("00 00 00 00 01")), protocol::FmtKind::Auto),
        QStringLiteral("00 00 00 00 01"));
    QCOMPARE(protocol::formatPayload(hexBytes(QStringLiteral("00 01 00 00")), protocol::FmtKind::Auto),
        QStringLiteral("0x00010000 (65536)"));
    QCOMPARE(protocol::formatPayload(hexBytes(QStringLiteral("80")), protocol::FmtKind::Auto),
        QStringLiteral("0x80 (128)"));
}

void TestProtocolFmt::unknownKindUsesAutoRule()
{
    QCOMPARE(protocol::formatPayload(hexBytes(QStringLiteral("01 02 03 04 05")), protocol::FmtKind::Auto),
        QStringLiteral("01 02 03 04 05"));
    QCOMPARE(protocol::formatPayload(QByteArray("AB"), protocol::FmtKind::Auto),
        QStringLiteral("\"AB\""));
}

void TestProtocolFmt::kindFromNameMapping()
{
    QVERIFY(protocol::fmtKindFromName(QStringLiteral("str")) == protocol::FmtKind::Str);
    QVERIFY(protocol::fmtKindFromName(QStringLiteral("u8")) == protocol::FmtKind::U8);
    QVERIFY(protocol::fmtKindFromName(QStringLiteral("u16")) == protocol::FmtKind::U16);
    QVERIFY(protocol::fmtKindFromName(QStringLiteral("u32")) == protocol::FmtKind::U32);
    QVERIFY(protocol::fmtKindFromName(QStringLiteral("status")) == protocol::FmtKind::Status);
    QVERIFY(protocol::fmtKindFromName(QStringLiteral("audio_test")) == protocol::FmtKind::AudioTest);
    QVERIFY(protocol::fmtKindFromName(QStringLiteral("raw")) == protocol::FmtKind::Raw);
    QVERIFY(protocol::fmtKindFromName(QString()) == protocol::FmtKind::Auto);
    QVERIFY(protocol::fmtKindFromName(QStringLiteral("wat")) == protocol::FmtKind::Auto);
}

QTEST_GUILESS_MAIN(TestProtocolFmt)

#include "test_protocol_fmt.moc"
