#include "model/log_buffer.h"

#include <QtTest/QtTest>

/*
 * LogBuffer::appendMany 用例：一次批量入队的结果必须与逐条 append 完全一致
 * （FB-079：行数、可见数、命中数、淘汰数、暂停缓冲都相同）。
 */
namespace
{
/* 造 count 行，其中每 10 行一条 WARN、每 7 行带一个 hit 供命中统计 */
QList<joytool::LogLine> buildLines(int count)
{
    QList<joytool::LogLine> lines;
    for (int index = 0; index < count; ++index)
    {
        joytool::LogLine line;
        line.level = (index % 10 == 0) ? joytool::LogLevel::Warn : joytool::LogLevel::Info;
        line.text = QStringLiteral("row %1%2")
                        .arg(index)
                        .arg(index % 7 == 0 ? QStringLiteral(" hit") : QString());
        lines.append(line);
    }
    return lines;
}

/* 把待取行全部搬进存储：每拍最多 200 行，循环到取空（顺带触发容量淘汰与命中统计） */
void drain(joytool::LogBuffer *buffer)
{
    while (buffer->pendingCount() > 0)
    {
        buffer->takeVisibleBatch();
    }
}

/* 一次性灌入：先设好条件，再 appendMany 并搬空 */
void feedMany(joytool::LogBuffer *buffer, int count)
{
    buffer->appendMany(buildLines(count));
    drain(buffer);
}

/* 逐条灌入：条件与顺序和 feedMany 相同 */
void feedOneByOne(joytool::LogBuffer *buffer, int count)
{
    const QList<joytool::LogLine> lines = buildLines(count);
    for (const joytool::LogLine &line : lines)
    {
        buffer->append(line.level, line.text);
    }
    drain(buffer);
}
} // namespace

/* appendMany 用例集合 */
class TestLogBufferBatch : public QObject
{
    Q_OBJECT

private slots:
    void batchMatchesSingleAppend();
    void batchRespectsPauseBuffer();
};

/*
 * 1000 行批量入队与 1000 次 append：行数/可见数/命中数/淘汰数必须逐项相同。
 * 参数：无。返回：无。
 */
void TestLogBufferBatch::batchMatchesSingleAppend()
{
    joytool::LogBuffer batch;
    batch.setCapacity(500);
    batch.setSearch(QStringLiteral("hit"));
    feedMany(&batch, 1000);

    joytool::LogBuffer single;
    single.setCapacity(500);
    single.setSearch(QStringLiteral("hit"));
    feedOneByOne(&single, 1000);

    QCOMPARE(batch.totalCount(), 500);
    QCOMPARE(batch.totalCount(), single.totalCount());
    QCOMPARE(batch.visibleCount(), single.visibleCount());
    QCOMPARE(batch.matchCount(), single.matchCount());
    QVERIFY(batch.matchCount() > 0); /* 灌入前就设了搜索词，增量路径会记命中 */
    QCOMPARE(batch.droppedCount(), single.droppedCount());
    QCOMPARE(batch.droppedCount(), 500);

    batch.setSearch(QStringLiteral("hit")); /* 重设同词触发全量重扫，两边命中数仍要一致 */
    single.setSearch(QStringLiteral("hit"));
    QCOMPARE(batch.matchCount(), single.matchCount());
    QVERIFY(batch.matchCount() > 0);
}

/*
 * 暂停期间批量入队与逐条 append 一样进暂停缓冲，恢复后行数一致。
 * 参数：无。返回：无。
 */
void TestLogBufferBatch::batchRespectsPauseBuffer()
{
    joytool::LogBuffer batch;
    batch.setPaused(true);
    batch.appendMany(buildLines(40));
    QCOMPARE(batch.pausedCount(), 40);

    joytool::LogBuffer single;
    single.setPaused(true);
    const QList<joytool::LogLine> lines = buildLines(40);
    for (const joytool::LogLine &line : lines)
    {
        single.append(line.level, line.text);
    }
    QCOMPARE(single.pausedCount(), batch.pausedCount());

    batch.setPaused(false);
    single.setPaused(false);
    QCOMPARE(batch.pendingCount(), single.pendingCount());
    drain(&batch);
    drain(&single);
    QCOMPARE(batch.totalCount(), single.totalCount());
    QCOMPARE(batch.visibleCount(), single.visibleCount());
}

QTEST_GUILESS_MAIN(TestLogBufferBatch)
#include "test_log_buffer_batch.moc"
