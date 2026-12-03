#include <QtTest>

#include "protocol/resp_spec.h"

// 回包对照表单测：覆盖基线表 FB-140、FB-147。
// 规则来自 serial_page.py 的 _build_rsp_spec：
//   只有带 fmt 的命令参与；回包命令字 = 请求命令字 | 0x8000；
//   同一回包命令字被多条不同名命令占用时名称置空，且之后同名命令也不能把名字改回来。

namespace
{
// 造一条命令表项：数据、是否 HEX、fmt、回包名，四项与命令表字段一一对应。
protocol::RespSpecSource makeSource(const QString &data, bool isHex, const QString &formatName,
    const QString &name)
{
    protocol::RespSpecSource source;
    source.data = data;
    source.isHex = isHex;
    source.formatName = formatName;
    source.name = name;
    return source;
}
}

class TestProtocolRespSpec : public QObject
{
    Q_OBJECT

private slots:
    // FB-140：fmt=u8、请求 0x0401 时对照表键为 0x8401、名称与解码类型对得上。
    void buildsEntryFromRequestAid();
    // FB-147：0x041E 与 0x841E 两个请求字解析出同一回包字，同名时名称保留。
    void keepsNameWhenNamesAgree();
    // FB-147：同回包字的两条命令名字不同时名称置空。
    void clearsNameOnConflict();
    // FB-147：冲突之后再来同名命令也不把名字改回来。
    void conflictNameStaysCleared();
    // FB-140：没有 fmt 的命令不进入对照表。
    void skipsCommandWithoutFormat();
    // FB-143/FB-147：数据不是 AT 帧、或按文本发送时也取不到请求命令字，跳过。
    void skipsCommandWithoutAtFrame();
    // FB-144：认不出的 fmt 归自动规则。
    void unknownFormatFallsBackToAuto();
};

void TestProtocolRespSpec::buildsEntryFromRequestAid()
{
    const QVector<protocol::RespSpecSource> sources = {
        makeSource(QStringLiteral("41 54 00 01 04 01 00 01 05 A1"), true, QStringLiteral("u8"),
            QStringLiteral("音量")),
    };
    const QHash<quint16, protocol::RespSpecEntry> spec = protocol::buildResponseSpec(sources);
    QCOMPARE(spec.size(), 1);
    QVERIFY(spec.contains(quint16(0x8401)));
    QCOMPARE(spec.value(quint16(0x8401)).name, QStringLiteral("音量"));
    QVERIFY(spec.value(quint16(0x8401)).kind == protocol::FmtKind::U8);
    QCOMPARE(spec.value(quint16(0x8401)).commandId, quint16(0x8401));
}

void TestProtocolRespSpec::keepsNameWhenNamesAgree()
{
    const QVector<protocol::RespSpecSource> sources = {
        makeSource(QStringLiteral("41 54 00 01 04 1E 00 01 00 B5"), true, QStringLiteral("u8"),
            QStringLiteral("灵敏度偏移")),
        makeSource(QStringLiteral("41 54 00 01 84 1E 00 01 00 39"), true, QStringLiteral("u8"),
            QStringLiteral("灵敏度偏移")),
    };
    const QHash<quint16, protocol::RespSpecEntry> spec = protocol::buildResponseSpec(sources);
    QCOMPARE(spec.size(), 1);
    QCOMPARE(spec.value(quint16(0x841E)).name, QStringLiteral("灵敏度偏移"));
}

void TestProtocolRespSpec::clearsNameOnConflict()
{
    const QVector<protocol::RespSpecSource> sources = {
        makeSource(QStringLiteral("41 54 00 01 04 1E 00 01 00 B5"), true, QStringLiteral("u8"),
            QStringLiteral("唤醒阈值")),
        makeSource(QStringLiteral("41 54 00 01 84 1E 00 01 00 39"), true, QStringLiteral("u16"),
            QStringLiteral("命令词阈值")),
    };
    const QHash<quint16, protocol::RespSpecEntry> spec = protocol::buildResponseSpec(sources);
    QCOMPARE(spec.size(), 1);
    QVERIFY(spec.value(quint16(0x841E)).name.isEmpty());
    // 后一条命令的 fmt 覆盖前一条，与 Python 逐条覆盖字典的写法一致。
    QVERIFY(spec.value(quint16(0x841E)).kind == protocol::FmtKind::U16);
}

void TestProtocolRespSpec::conflictNameStaysCleared()
{
    const QVector<protocol::RespSpecSource> sources = {
        makeSource(QStringLiteral("41 54 00 01 04 1E 00 01 00 B5"), true, QStringLiteral("u8"),
            QStringLiteral("唤醒阈值")),
        makeSource(QStringLiteral("41 54 00 01 04 1E 00 01 00 B5"), true, QStringLiteral("u8"),
            QStringLiteral("命令词阈值")),
        makeSource(QStringLiteral("41 54 00 01 04 1E 00 01 00 B5"), true, QStringLiteral("u8"),
            QStringLiteral("唤醒阈值")),
    };
    const QHash<quint16, protocol::RespSpecEntry> spec = protocol::buildResponseSpec(sources);
    QVERIFY(spec.value(quint16(0x841E)).name.isEmpty());
}

void TestProtocolRespSpec::skipsCommandWithoutFormat()
{
    const QVector<protocol::RespSpecSource> sources = {
        makeSource(QStringLiteral("41 54 00 01 01 05 00 01 06"), true, QString(),
            QStringLiteral("读 PID")),
        makeSource(QStringLiteral("41 54 00 01 0F 01 00 00 A6"), true, QStringLiteral("status"),
            QStringLiteral("进入产测")),
    };
    const QHash<quint16, protocol::RespSpecEntry> spec = protocol::buildResponseSpec(sources);
    QCOMPARE(spec.size(), 1);
    QVERIFY(!spec.contains(quint16(0x8105)));
    QCOMPARE(spec.value(quint16(0x8F01)).name, QStringLiteral("进入产测"));
}

void TestProtocolRespSpec::skipsCommandWithoutAtFrame()
{
    const QVector<protocol::RespSpecSource> sources = {
        makeSource(QStringLiteral("hello"), true, QStringLiteral("u8"), QStringLiteral("文本命令")),
        makeSource(QStringLiteral("41 54 00 01 04 01 00 01 05 A1"), false, QStringLiteral("u8"),
            QStringLiteral("按文本发送")),
        makeSource(QStringLiteral("41 55 00 01 04 01 00 01 05"), true, QStringLiteral("u8"),
            QStringLiteral("帧头不对")),
    };
    QCOMPARE(protocol::buildResponseSpec(sources).size(), 0);
}

void TestProtocolRespSpec::unknownFormatFallsBackToAuto()
{
    const QVector<protocol::RespSpecSource> sources = {
        makeSource(QStringLiteral("41 54 00 01 0F 03 00 00 A8"), true, QStringLiteral("wat"),
            QStringLiteral("查版本")),
    };
    const QHash<quint16, protocol::RespSpecEntry> spec = protocol::buildResponseSpec(sources);
    QVERIFY(spec.value(quint16(0x8F03)).kind == protocol::FmtKind::Auto);
}

QTEST_GUILESS_MAIN(TestProtocolRespSpec)

#include "test_protocol_resp_spec.moc"
