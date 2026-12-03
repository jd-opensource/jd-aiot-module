#include "model/log_buffer.h"

#include <QtTest/QtTest>

namespace
{
/* 往缓冲里塞 count 行 I 级日志，文本形如 text0、text1，用来测批量与计数 */
void appendInfoLines(joytool::LogBuffer *buffer, int count)
{
    for (int index = 0; index < count; ++index)
    {
        buffer->append(joytool::LogLevel::Info, QStringLiteral("text%1").arg(index));
    }
}
} // namespace

/* 日志缓冲的基础用例：计数、批量边界、容量淘汰、清空、等级解析与默认过滤位 */
class TestLogBufferBasic : public QObject
{
    Q_OBJECT

private slots:
    void emptyBufferState();
    void appendAndTakeVisibleBatch();
    void batchBoundary199_200_201();
    void capacityEvictsOldestRows();
    void clearResetsEverything();
    void parsesThreeLevelMarkers();
    void levelLetterLabelAndColor();
    void defaultLevelFilterOnlyHidesVerbose();
    void pauseBuffersRowsInOrder();
    void autoScrollKeepsBottom();
    void lineAtOutOfRangeIsEmpty();
};

void TestLogBufferBasic::emptyBufferState()
{
    joytool::LogBuffer buffer;
    QCOMPARE(buffer.totalCount(), 0);
    QCOMPARE(buffer.visibleCount(), 0);
    QCOMPARE(buffer.pendingCount(), 0);
    QCOMPARE(buffer.pausedCount(), 0);
    QCOMPARE(buffer.droppedCount(), 0);
    QCOMPARE(buffer.matchCount(), 0);
    QCOMPARE(buffer.matchPosition(), 0);
    QVERIFY(buffer.isAtBottom());
    QVERIFY(buffer.takeVisibleBatch().isEmpty());
}

void TestLogBufferBasic::appendAndTakeVisibleBatch()
{
    joytool::LogBuffer buffer;
    buffer.append(joytool::LogLevel::Info, QStringLiteral("first"));
    buffer.append(joytool::LogLevel::Error, QStringLiteral("second"));
    QCOMPARE(buffer.pendingCount(), 2);
    QCOMPARE(buffer.totalCount(), 0);

    const QList<joytool::LogLine> rows = buffer.takeVisibleBatch();
    QCOMPARE(rows.size(), 2);
    QCOMPARE(rows.at(0).text, QStringLiteral("first"));
    QCOMPARE(rows.at(1).level, joytool::LogLevel::Error);
    QCOMPARE(buffer.pendingCount(), 0);
    QCOMPARE(buffer.totalCount(), 2);
    QCOMPARE(buffer.visibleCount(), 2);
}

void TestLogBufferBasic::batchBoundary199_200_201()
{
    joytool::LogBuffer buffer;
    appendInfoLines(&buffer, 199);
    QCOMPARE(buffer.takeVisibleBatch().size(), 199);

    appendInfoLines(&buffer, 200);
    QCOMPARE(buffer.takeVisibleBatch().size(), joytool::LogBuffer::kBatchLines);

    appendInfoLines(&buffer, 201);
    QCOMPARE(buffer.takeVisibleBatch().size(), joytool::LogBuffer::kBatchLines);
    QCOMPARE(buffer.pendingCount(), 1);
    const QList<joytool::LogLine> rest = buffer.takeVisibleBatch();
    QCOMPARE(rest.size(), 1);
    QCOMPARE(rest.at(0).text, QStringLiteral("text200"));
    QCOMPARE(buffer.visibleCount(), 600);
}

void TestLogBufferBasic::capacityEvictsOldestRows()
{
    joytool::LogBuffer buffer;
    buffer.setCapacity(3);
    appendInfoLines(&buffer, 5);
    for (int index = 0; index < 5; ++index)
    {
        buffer.takeVisibleBatch(1);
    }
    QCOMPARE(buffer.totalCount(), 3);
    QCOMPARE(buffer.droppedCount(), 2);
    QCOMPARE(buffer.lineAt(0).text, QStringLiteral("text2"));
    QCOMPARE(buffer.lineAt(2).text, QStringLiteral("text4"));
    QCOMPARE(buffer.visibleCount(), 3);
}

void TestLogBufferBasic::clearResetsEverything()
{
    joytool::LogBuffer buffer;
    appendInfoLines(&buffer, 10);
    buffer.takeVisibleBatch();
    buffer.setSearch(QStringLiteral("text1"));
    buffer.clear();
    QCOMPARE(buffer.totalCount(), 0);
    QCOMPARE(buffer.visibleCount(), 0);
    QCOMPARE(buffer.pendingCount(), 0);
    QCOMPARE(buffer.matchCount(), 0);
    QCOMPARE(buffer.matchPosition(), 0);
    QCOMPARE(buffer.droppedCount(), 0);
    QVERIFY(buffer.isAtBottom());
}

void TestLogBufferBasic::parsesThreeLevelMarkers()
{
    QCOMPARE(joytool::parseLogLevel(QStringLiteral("[W][x")), joytool::LogLevel::Warn);
    QCOMPARE(joytool::parseLogLevel(QStringLiteral("[V][x")), joytool::LogLevel::Verbose);
    QCOMPARE(joytool::parseLogLevel(QStringLiteral("E [07-28 01:54:26.338] tag:")),
             joytool::LogLevel::Error);
    QCOMPARE(joytool::parseLogLevel(QStringLiteral("D (123) tag:")), joytool::LogLevel::Debug);
    QCOMPARE(joytool::parseLogLevel(QStringLiteral("hello")), joytool::LogLevel::Raw);
    QCOMPARE(joytool::parseLogLevel(QStringLiteral("i [x")), joytool::LogLevel::Raw);
    QCOMPARE(joytool::parseLogLevel(QStringLiteral("D [x")), joytool::LogLevel::Debug);
}

void TestLogBufferBasic::levelLetterLabelAndColor()
{
    QCOMPARE(joytool::levelLetter(joytool::LogLevel::Verbose), QStringLiteral("V"));
    QCOMPARE(joytool::levelLetter(joytool::LogLevel::Raw), QStringLiteral("RAW"));
    QCOMPARE(joytool::levelLetter(joytool::LogLevel::Monitor), QStringLiteral("MON"));
    QCOMPARE(joytool::levelLabel(joytool::LogLevel::Verbose), QStringLiteral("VERBOSE"));
    QCOMPARE(joytool::levelLabel(joytool::LogLevel::Warn), QStringLiteral("WARN"));
    QCOMPARE(joytool::levelColor(joytool::LogLevel::Info), QStringLiteral("#8ae68a"));
    QCOMPARE(joytool::levelColor(joytool::LogLevel::Monitor), QStringLiteral("#f6e27a"));
    QCOMPARE(joytool::levelColor(joytool::LogLevel::Error), QStringLiteral("#ff8585"));
}

void TestLogBufferBasic::defaultLevelFilterOnlyHidesVerbose()
{
    joytool::LogBuffer buffer;
    const joytool::LogLevelFilter filter = buffer.levelFilter();
    QVERIFY(!filter.testFlag(joytool::LogLevelFlag::Verbose));
    QVERIFY(filter.testFlag(joytool::LogLevelFlag::Debug));
    QVERIFY(filter.testFlag(joytool::LogLevelFlag::Info));
    QVERIFY(filter.testFlag(joytool::LogLevelFlag::Warn));
    QVERIFY(filter.testFlag(joytool::LogLevelFlag::Error));
    QVERIFY(filter.testFlag(joytool::LogLevelFlag::Raw));
}

void TestLogBufferBasic::pauseBuffersRowsInOrder()
{
    joytool::LogBuffer buffer;
    appendInfoLines(&buffer, 2);
    buffer.takeVisibleBatch();

    buffer.setPaused(true);
    QVERIFY(buffer.isPaused());
    buffer.append(joytool::LogLevel::Info, QStringLiteral("paused-a"));
    buffer.append(joytool::LogLevel::Info, QStringLiteral("paused-b"));
    buffer.append(joytool::LogLevel::Info, QStringLiteral("paused-c"));
    QCOMPARE(buffer.pausedCount(), 3);
    QCOMPARE(buffer.visibleCount(), 2);
    QVERIFY(buffer.takeVisibleBatch().isEmpty());

    buffer.setPaused(false);
    QCOMPARE(buffer.pausedCount(), 0);
    QCOMPARE(buffer.pendingCount(), 3);
    const QList<joytool::LogLine> rows = buffer.takeVisibleBatch();
    QCOMPARE(rows.size(), 3);
    QCOMPARE(rows.at(0).text, QStringLiteral("paused-a"));
    QCOMPARE(rows.at(2).text, QStringLiteral("paused-c"));
}

void TestLogBufferBasic::autoScrollKeepsBottom()
{
    joytool::LogBuffer buffer;
    appendInfoLines(&buffer, 3);
    buffer.takeVisibleBatch();
    QVERIFY(buffer.isAtBottom());

    buffer.jumpToTop();
    QVERIFY(!buffer.isAtBottom());

    buffer.setAutoScroll(true);
    QVERIFY(buffer.isAutoScrollOn());
    QVERIFY(buffer.isAtBottom());

    buffer.setAutoScroll(false);
    buffer.jumpToTop();
    appendInfoLines(&buffer, 1);
    buffer.takeVisibleBatch();
    QVERIFY(!buffer.isAtBottom());
    QVERIFY(buffer.isAutoScrollOn() == false);
}

void TestLogBufferBasic::lineAtOutOfRangeIsEmpty()
{
    joytool::LogBuffer buffer;
    buffer.append(joytool::LogLevel::Info, QStringLiteral("only"));
    buffer.takeVisibleBatch();
    QCOMPARE(buffer.lineAt(0).text, QStringLiteral("only"));
    QVERIFY(buffer.lineAt(-1).text.isEmpty());
    QVERIFY(buffer.lineAt(9).text.isEmpty());
}

QTEST_GUILESS_MAIN(TestLogBufferBasic)
#include "test_log_buffer_basic.moc"
