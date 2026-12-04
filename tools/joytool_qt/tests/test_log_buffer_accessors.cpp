#include "model/log_buffer.h"

#include <QtTest/QtTest>

/*
 * LogBuffer 只读访问器用例：可见序号 ↔ 全量行号、命中序号 → 全量行号、越界一律 -1/false。
 * 这三个接口是给日志视图定位用的（FB-084/FB-085/FB-086），视图不再自己复算可见性。
 */
namespace
{
/* 造四行：VERBOSE 被默认等级位挡掉，DEBUG/MON/INFO 可见（全量行号 0..3） */
void fillMixedRows(joytool::LogBuffer *buffer)
{
    buffer->append(joytool::LogLevel::Verbose, QStringLiteral("verbose-line"));
    buffer->append(joytool::LogLevel::Debug, QStringLiteral("debug-line"));
    buffer->append(joytool::LogLevel::Monitor, QStringLiteral("monitor-line"));
    buffer->append(joytool::LogLevel::Info, QStringLiteral("info-hit"));
    buffer->takeVisibleBatch();
}
} // namespace

/* 访问器用例集合 */
class TestLogBufferAccessors : public QObject
{
    Q_OBJECT

private slots:
    void visibleRowsMapToFullRows();
    void hiddenAndOutOfRangeRowsAreRejected();
    void matchesMapToFullRows();
    void lastArrivalTracksAnyAppend();
};

/* 可见序号 0/1/2 对应全量行号 1/2/3（FB-089 的可见集合） */
void TestLogBufferAccessors::visibleRowsMapToFullRows()
{
    joytool::LogBuffer buffer;
    fillMixedRows(&buffer);
    QCOMPARE(buffer.totalCount(), 4);
    QCOMPARE(buffer.visibleCount(), 3);
    QCOMPARE(buffer.visibleRowAt(0), 1);
    QCOMPARE(buffer.visibleRowAt(1), 2);
    QCOMPARE(buffer.visibleRowAt(2), 3);
}

/* 被过滤的行判 false；越界行号与可见序号一律返回 false/-1 */
void TestLogBufferAccessors::hiddenAndOutOfRangeRowsAreRejected()
{
    joytool::LogBuffer buffer;
    fillMixedRows(&buffer);
    QVERIFY(!buffer.isRowVisibleAt(0));
    QVERIFY(buffer.isRowVisibleAt(1));
    QVERIFY(buffer.isRowVisibleAt(2));
    QVERIFY(buffer.isRowVisibleAt(3));
    QVERIFY(!buffer.isRowVisibleAt(-1));
    QVERIFY(!buffer.isRowVisibleAt(4));
    QCOMPARE(buffer.visibleRowAt(-1), -1);
    QCOMPARE(buffer.visibleRowAt(3), -1);
}

/* 命中序号 → 全量行号：搜索 hit 只有 info-hit 一行（全量行号 3） */
void TestLogBufferAccessors::matchesMapToFullRows()
{
    joytool::LogBuffer buffer;
    fillMixedRows(&buffer);
    buffer.setSearch(QStringLiteral("hit"));
    QCOMPARE(buffer.matchCount(), 1);
    QCOMPARE(buffer.matchRowAt(0), 3);
    QCOMPARE(buffer.matchRowAt(1), -1);
    QCOMPARE(buffer.matchRowAt(-1), -1);
}

/*
 * 到达时刻：没行时为 0；append / appendMany / 暂停中 append 都会刷新，且单调不减（FB-051/FB-066）。
 * 参数：无。返回：无。
 */
void TestLogBufferAccessors::lastArrivalTracksAnyAppend()
{
    joytool::LogBuffer buffer;
    QCOMPARE(buffer.lastArrivalMs(), qint64(0)); /* 还没有任何行 */

    buffer.append(joytool::LogLevel::Info, QStringLiteral("first"));
    const qint64 first = buffer.lastArrivalMs();
    QVERIFY(first > 0);

    QTest::qWait(5);
    joytool::LogLine line;
    line.level = joytool::LogLevel::Debug;
    line.text = QStringLiteral("second");
    buffer.appendMany(QList<joytool::LogLine>{line});
    const qint64 second = buffer.lastArrivalMs();
    QVERIFY(second > first);

    /* 暂停期间行只进暂停缓冲，也算「有行到达」，不能当成空闲 */
    QTest::qWait(5);
    buffer.setPaused(true);
    buffer.append(joytool::LogLevel::Info, QStringLiteral("paused"));
    QVERIFY(buffer.lastArrivalMs() > second);
}

QTEST_GUILESS_MAIN(TestLogBufferAccessors)
#include "test_log_buffer_accessors.moc"
