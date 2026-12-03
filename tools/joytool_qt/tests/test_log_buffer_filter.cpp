#include "model/log_buffer.h"

#include <QtTest/QtTest>

namespace
{
/* 追加一行指定等级的日志，文本由调用方给 */
void appendRow(joytool::LogBuffer *buffer, joytool::LogLevel level, const QString &text)
{
    buffer->append(level, text);
}

/* 塞 count 行含 hit 的 I 级日志，用来测命中数与跳转 */
void appendHits(joytool::LogBuffer *buffer, int count)
{
    for (int index = 0; index < count; ++index)
    {
        buffer->append(joytool::LogLevel::Info, QStringLiteral("hit %1").arg(index + 1));
    }
}
} // namespace

/* 日志缓冲的过滤用例：等级位、搜索命中（增量与全量两条路径）、跳转、暂停后补入、贴底 */
class TestLogBufferFilter : public QObject
{
    Q_OBJECT

private slots:
    void levelFilterBitsCombination();
    void monitorAlwaysVisible();
    void searchIsCaseInsensitive();
    void searchIncrementalSkipsMonitorMatch();
    void searchRebuildCountsMonitorMatch();
    void searchOnlyMatchHidesOthers();
    void searchNextWrapsAround();
    void searchNextWithoutTermFails();
    void filterRebuildKeepsOrDropsBottom();
    void pausedRowsRespectFilterOnFlush();
};

void TestLogBufferFilter::levelFilterBitsCombination()
{
    joytool::LogBuffer buffer;
    appendRow(&buffer, joytool::LogLevel::Verbose, QStringLiteral("v"));
    appendRow(&buffer, joytool::LogLevel::Debug, QStringLiteral("d"));
    appendRow(&buffer, joytool::LogLevel::Info, QStringLiteral("i"));
    appendRow(&buffer, joytool::LogLevel::Warn, QStringLiteral("w"));
    appendRow(&buffer, joytool::LogLevel::Error, QStringLiteral("e"));
    appendRow(&buffer, joytool::LogLevel::Raw, QStringLiteral("r"));
    buffer.takeVisibleBatch();
    QCOMPARE(buffer.totalCount(), 6);
    QCOMPARE(buffer.visibleCount(), 5);

    buffer.setLevelFilter(joytool::LogLevelFlag::Info | joytool::LogLevelFlag::Warn);
    QCOMPARE(buffer.visibleCount(), 2);
    buffer.setLevelFilter(joytool::LogLevelFilter());
    QCOMPARE(buffer.visibleCount(), 0);
    buffer.setLevelFilter(joytool::LogLevelFlag::Verbose);
    QCOMPARE(buffer.visibleCount(), 1);
    QCOMPARE(buffer.lineAt(0).text, QStringLiteral("v"));
}

void TestLogBufferFilter::monitorAlwaysVisible()
{
    joytool::LogBuffer buffer;
    appendRow(&buffer, joytool::LogLevel::Info, QStringLiteral("hidden"));
    appendRow(&buffer, joytool::LogLevel::Monitor, QStringLiteral("提示"));
    buffer.takeVisibleBatch();
    buffer.setLevelFilter(joytool::LogLevelFilter());
    QCOMPARE(buffer.totalCount(), 2);
    QCOMPARE(buffer.visibleCount(), 1);

    buffer.setSearch(QStringLiteral("提示"));
    QCOMPARE(buffer.visibleCount(), 1);
    QCOMPARE(buffer.matchCount(), 1);
}

void TestLogBufferFilter::searchIsCaseInsensitive()
{
    joytool::LogBuffer buffer;
    appendRow(&buffer, joytool::LogLevel::Info, QStringLiteral("Boot Ready"));
    appendRow(&buffer, joytool::LogLevel::Info, QStringLiteral("idle"));
    appendRow(&buffer, joytool::LogLevel::Info, QStringLiteral("still idle"));
    buffer.takeVisibleBatch();
    buffer.setSearch(QStringLiteral("BOOT"));
    QCOMPARE(buffer.visibleCount(), 3);
    QCOMPARE(buffer.isOnlyMatch(), false);
    QCOMPARE(buffer.matchCount(), 1);
}

void TestLogBufferFilter::searchIncrementalSkipsMonitorMatch()
{
    joytool::LogBuffer buffer;
    buffer.setSearch(QStringLiteral("boot"));
    appendRow(&buffer, joytool::LogLevel::Monitor, QStringLiteral("boot 已连接"));
    appendRow(&buffer, joytool::LogLevel::Info, QStringLiteral("boot start"));
    const QList<joytool::LogLine> rows = buffer.takeVisibleBatch();
    QCOMPARE(rows.size(), 2);
    QCOMPARE(buffer.visibleCount(), 2);
    /* 增量收行路径：MON 先 continue，不计命中（logview.py:485-487） */
    QCOMPARE(buffer.matchCount(), 1);
}

void TestLogBufferFilter::searchRebuildCountsMonitorMatch()
{
    joytool::LogBuffer buffer;
    buffer.setSearch(QStringLiteral("boot"));
    appendRow(&buffer, joytool::LogLevel::Monitor, QStringLiteral("boot 已连接"));
    appendRow(&buffer, joytool::LogLevel::Info, QStringLiteral("boot start"));
    buffer.takeVisibleBatch();
    QCOMPARE(buffer.matchCount(), 1);

    /* 同词重设只重扫命中：全量重扫会把 MON 行算进来（logview.py:524-527） */
    buffer.setSearch(QStringLiteral("boot"));
    QCOMPARE(buffer.visibleCount(), 2);
    QCOMPARE(buffer.matchCount(), 2);
}

void TestLogBufferFilter::searchOnlyMatchHidesOthers()
{
    joytool::LogBuffer buffer;
    appendRow(&buffer, joytool::LogLevel::Info, QStringLiteral("err one"));
    appendRow(&buffer, joytool::LogLevel::Info, QStringLiteral("ok"));
    appendRow(&buffer, joytool::LogLevel::Monitor, QStringLiteral("mon err"));
    buffer.takeVisibleBatch();
    QCOMPARE(buffer.visibleCount(), 3);

    buffer.setSearch(QStringLiteral("err"), true);
    QVERIFY(buffer.isOnlyMatch());
    QCOMPARE(buffer.visibleCount(), 2);
    QCOMPARE(buffer.matchCount(), 2);

    buffer.setSearch(QString(), true);
    QVERIFY(!buffer.isOnlyMatch());
    QCOMPARE(buffer.visibleCount(), 3);
    QCOMPARE(buffer.matchCount(), 0);
}

void TestLogBufferFilter::searchNextWrapsAround()
{
    joytool::LogBuffer buffer;
    appendHits(&buffer, 5);
    buffer.takeVisibleBatch();
    buffer.setSearch(QStringLiteral("hit"));
    QCOMPARE(buffer.matchCount(), 5);
    QCOMPARE(buffer.matchPosition(), 0);

    QVERIFY(buffer.searchNext(1));
    QCOMPARE(buffer.matchPosition(), 1);
    QVERIFY(buffer.searchNext(1));
    QCOMPARE(buffer.matchPosition(), 2);
    QVERIFY(buffer.searchNext(-1));
    QCOMPARE(buffer.matchPosition(), 1);
    QVERIFY(buffer.searchNext(-1));
    QCOMPARE(buffer.matchPosition(), 5);
    QVERIFY(buffer.searchNext(1));
    QCOMPARE(buffer.matchPosition(), 1);
    QVERIFY(!buffer.isAtBottom());
}

void TestLogBufferFilter::searchNextWithoutTermFails()
{
    joytool::LogBuffer buffer;
    appendHits(&buffer, 2);
    buffer.takeVisibleBatch();
    QVERIFY(!buffer.searchNext(1));
    QCOMPARE(buffer.matchPosition(), 0);
    QCOMPARE(buffer.matchCount(), 0);
}

void TestLogBufferFilter::filterRebuildKeepsOrDropsBottom()
{
    joytool::LogBuffer buffer;
    appendHits(&buffer, 3);
    appendRow(&buffer, joytool::LogLevel::Debug, QStringLiteral("dbg"));
    buffer.takeVisibleBatch();
    QVERIFY(buffer.isAtBottom());

    buffer.setLevelFilter(joytool::LogLevelFlag::Info);
    QVERIFY(buffer.isAtBottom()); /* 贴底时重建后仍贴底（FB-084） */
    QCOMPARE(buffer.visibleCount(), 3);

    buffer.jumpToTop();
    buffer.setLevelFilter(joytool::LogLevelFlag::Debug);
    QCOMPARE(buffer.visibleCount(), 1);
    QVERIFY(!buffer.isAtBottom());
}

void TestLogBufferFilter::pausedRowsRespectFilterOnFlush()
{
    joytool::LogBuffer buffer;
    buffer.setPaused(true);
    appendRow(&buffer, joytool::LogLevel::Verbose, QStringLiteral("v-line"));
    appendRow(&buffer, joytool::LogLevel::Error, QStringLiteral("e-line"));
    QCOMPARE(buffer.pausedCount(), 2);

    buffer.setPaused(false);
    QCOMPARE(buffer.pendingCount(), 2);
    const QList<joytool::LogLine> rows = buffer.takeVisibleBatch();
    QCOMPARE(rows.size(), 1);
    QCOMPARE(rows.at(0).text, QStringLiteral("e-line"));
    QCOMPARE(buffer.totalCount(), 2);
    QCOMPARE(buffer.visibleCount(), 1);
}

QTEST_GUILESS_MAIN(TestLogBufferFilter)
#include "test_log_buffer_filter.moc"
