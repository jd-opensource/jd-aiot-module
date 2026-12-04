#include <QCheckBox>
#include <QColor>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QSignalSpy>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextEdit>
#include <QTextFragment>
#include <QtTest>

#include "model/log_buffer.h"
#include "pages/serial/LogView.h"

/*
 * 日志视图界面单测：定容与单帧上限、六种等级取色、搜索命中与上下一处、暂停不增/恢复补齐、
 * 淘汰标签、滚离底部取消跟随、清屏恢复空提示。
 * 视图只发信号，所以用例按 DebugPanel 的接法把信号落回真实 LogBuffer（LogViewHarness::wire），
 * 不复制一份过滤逻辑；断言全部落在真实实现上。
 */
namespace
{
/* 正文块数上限：与 LogView.cpp 的 kMaxBlocks 是同一条定容契约 */
const int kExpectedMaxBlocks = 100000;
/* 单帧上限：与 LogBuffer::kBatchLines 一致（任务书每帧 ≤200 行） */
const int kExpectedFrameLines = 200;
/* 搜索防抖 200ms，等 260ms 保证已经应用（serial_page.py:110） */
const int kSearchWaitMs = 260;

/* 人肉 DebugPanel：把视图信号按 LogView.h 的数据流落到 LogBuffer 上，再回调 rebuild */
class LogViewHarness
{
public:
    LogViewHarness()
        : view(&buffer)
    {
        wire();
    }

    /* 按对象名取子控件；名字与 LogView.cpp 顶部目录表一致 */
    template <typename T>
    T *child(const char *name) const
    {
        return view.findChild<T *>(QString::fromLatin1(name));
    }

    QPlainTextEdit *text() const
    {
        return child<QPlainTextEdit>("logText");
    }

    /* 灌 count 行日志到缓冲，只进待取队列，不刷屏 */
    void appendRows(joytool::LogLevel level, const QString &prefix, int count)
    {
        for (int index = 0; index < count; ++index)
        {
            buffer.append(level, QStringLiteral("%1 %2").arg(prefix).arg(index + 1));
        }
    }

    /* 反复刷到缓冲没有待取行：每拍只上 200 行，压过上限的用例需要多拍 */
    void flushAll()
    {
        while (buffer.pendingCount() > 0)
        {
            view.refreshFromBuffer();
        }
    }

    /* 灌 count 行并全部刷上屏 */
    void appendAndFlush(joytool::LogLevel level, const QString &prefix, int count)
    {
        appendRows(level, prefix, count);
        flushAll();
    }

    /* 取第 block 行开头字符的前景色，用来核对等级色 */
    QString blockColor(int block) const
    {
        const QTextBlock textBlock = text()->document()->findBlockByNumber(block);
        return textBlock.begin().fragment().charFormat().foreground().color().name();
    }

    joytool::LogBuffer buffer;
    pages::LogView view;

private:
    void wire();
};

/*
 * 把视图信号接到缓冲。
 * 参数：无。返回：无。接法就是 LogView.h 说明里的 DebugPanel 落点，少了它视图只发信号不改状态。
 */
void LogViewHarness::wire()
{
    QObject::connect(&view, &pages::LogView::levelFilterChanged, [this](joytool::LogLevelFilter filter) {
        buffer.setLevelFilter(filter);
        view.rebuildFromBuffer();
    });
    QObject::connect(&view, &pages::LogView::searchChanged, [this](const QString &term, bool onlyMatch) {
        buffer.setSearch(term, onlyMatch);
        view.rebuildFromBuffer();
    });
    QObject::connect(&view, &pages::LogView::searchStepRequested, [this](int direction) {
        buffer.searchNext(direction);
        view.setMatchLabel(buffer.matchPosition(), buffer.matchCount());
    });
    QObject::connect(&view, &pages::LogView::pauseToggled, [this](bool paused) {
        buffer.setPaused(paused);
    });
    QObject::connect(&view, &pages::LogView::autoScrollToggled, [this](bool on) {
        buffer.setAutoScroll(on);
    });
    QObject::connect(&view, &pages::LogView::clearRequested, [this] {
        buffer.clear();
        view.rebuildFromBuffer();
    });
}
} // namespace

/* 日志视图用例集合 */
class TestLogView : public QObject
{
    Q_OBJECT

private slots:
    void blockCapAndFrameLimit();
    void levelColorsFollowBuffer();
    void searchShowsMatchCountAndSteps();
    void pauseHoldsRowsThenFlushesInOrder();
    void droppedLabelAppearsOnlyWhenPositive();
    void actionButtonsOnlyEmitSignals();
    void autoScrollUnchecksWhenScrolledAway();
    void clearEmptiesViewAndRestoresHint();
};

/*
 * 追加 300 行后块数正好 300 且不超定容上限；再灌 5000 行时一拍只上 200 行（FB-048/FB-078）。
 * 参数：无。返回：无。
 */
void TestLogView::blockCapAndFrameLimit()
{
    LogViewHarness harness;
    QPlainTextEdit *text = harness.text();
    QVERIFY(text != nullptr);
    QCOMPARE(text->maximumBlockCount(), kExpectedMaxBlocks);

    harness.appendAndFlush(joytool::LogLevel::Info, QStringLiteral("row"), 300);
    QCOMPARE(text->document()->blockCount(), 300);
    QCOMPARE(harness.buffer.visibleCount(), 300);
    QVERIFY(text->document()->blockCount() <= text->maximumBlockCount());

    harness.appendRows(joytool::LogLevel::Info, QStringLiteral("burst"), 5000);
    harness.view.refreshFromBuffer();
    QCOMPARE(text->document()->blockCount(), 300 + kExpectedFrameLines);
    harness.flushAll();
    QCOMPARE(text->document()->blockCount(), 5300);
}

/*
 * 默认只关 VERBOSE；打开它以后六种等级都能上屏，颜色逐行等于 levelColor（FB-047/FB-116）。
 * 参数：无。返回：无。
 */
void TestLogView::levelColorsFollowBuffer()
{
    LogViewHarness harness;
    QCheckBox *verbose = harness.child<QCheckBox>("levelFilterV");
    QVERIFY(verbose != nullptr);
    QVERIFY(!verbose->isChecked());
    QVERIFY(harness.child<QCheckBox>("levelFilterD")->isChecked());
    QVERIFY(harness.child<QCheckBox>("levelFilterW")->isChecked());
    QVERIFY(harness.child<QCheckBox>("levelFilterRAW")->isChecked());
    QVERIFY(harness.child<QCheckBox>("levelFilterMON") == nullptr); /* MON 不参与过滤 */

    verbose->setChecked(true);
    const joytool::LogLevel levels[] = {joytool::LogLevel::Verbose, joytool::LogLevel::Debug,
                                        joytool::LogLevel::Info,    joytool::LogLevel::Warn,
                                        joytool::LogLevel::Error,   joytool::LogLevel::Raw,
                                        joytool::LogLevel::Monitor};
    for (const joytool::LogLevel level : levels)
    {
        harness.buffer.append(level, QStringLiteral("%1 line").arg(joytool::levelLetter(level)));
    }
    harness.flushAll();
    QCOMPARE(harness.text()->document()->blockCount(), 7);
    for (int index = 0; index < 7; ++index)
    {
        const QColor expected(joytool::levelColor(levels[index]));
        QCOMPARE(harness.blockColor(index), expected.name());
    }
}

/*
 * 搜索 200ms 防抖后显示命中总数，上/下一处显示 当前/总数 且跳转停掉跟随，「仅匹配」只留命中行。
 * 参数：无。返回：无。
 */
void TestLogView::searchShowsMatchCountAndSteps()
{
    LogViewHarness harness;
    harness.appendAndFlush(joytool::LogLevel::Info, QStringLiteral("hit"), 5);
    harness.appendAndFlush(joytool::LogLevel::Info, QStringLiteral("miss"), 2);
    QLineEdit *search = harness.child<QLineEdit>("logSearch");
    QLabel *match = harness.child<QLabel>("logMatchLabel");
    QVERIFY(search != nullptr);
    QVERIFY(match != nullptr);

    search->setText(QStringLiteral("HIT")); /* 大小写不敏感（FB-082） */
    QTest::qWait(kSearchWaitMs);
    QVERIFY(!harness.buffer.isOnlyMatch()); /* 默认只标记不过滤（FB-056） */
    QCOMPARE(match->text(), QStringLiteral("0/5"));
    QCOMPARE(harness.text()->document()->blockCount(), 7);

    harness.child<QPushButton>("logSearchNext")->click();
    QCOMPARE(match->text(), QStringLiteral("1/5"));
    QVERIFY(!harness.child<QCheckBox>("logAutoScroll")->isChecked()); /* 跳转停掉跟随（FB-057） */
    /* 命中行整行铺底色，且铺的是第 1 处命中那一行（FB-117） */
    const QList<QTextEdit::ExtraSelection> selections = harness.text()->extraSelections();
    QCOMPARE(selections.size(), 1);
    QCOMPARE(selections.first().cursor.block().text(), QStringLiteral("hit 1"));
    harness.child<QPushButton>("logSearchNext")->click();
    QCOMPARE(match->text(), QStringLiteral("2/5"));
    QCOMPARE(harness.text()->extraSelections().first().cursor.block().text(), QStringLiteral("hit 2"));
    harness.child<QPushButton>("logSearchPrev")->click();
    QCOMPARE(match->text(), QStringLiteral("1/5"));

    harness.child<QCheckBox>("logOnlyMatch")->setChecked(true);
    QCOMPARE(harness.text()->document()->blockCount(), 5);
    QCOMPARE(match->text(), QStringLiteral("0/5"));
}

/*
 * 暂停期间上屏行数不增、标签显示已攒行数；恢复后按到达顺序补齐，且第一拍只上 200 行（FB-060）。
 * 参数：无。返回：无。
 */
void TestLogView::pauseHoldsRowsThenFlushesInOrder()
{
    LogViewHarness harness;
    harness.appendAndFlush(joytool::LogLevel::Info, QStringLiteral("before"), 3);
    QPushButton *pause = harness.child<QPushButton>("logPause");
    QLabel *paused = harness.child<QLabel>("logPausedLabel");
    QVERIFY(pause != nullptr);
    QVERIFY(paused != nullptr);

    pause->click();
    QVERIFY(pause->isChecked());
    QCOMPARE(pause->text(), QStringLiteral("继续"));
    QVERIFY(harness.buffer.isPaused());

    harness.appendRows(joytool::LogLevel::Info, QStringLiteral("after"), 250);
    harness.view.refreshFromBuffer();
    QCOMPARE(harness.text()->document()->blockCount(), 3);
    QVERIFY(paused->isVisibleTo(&harness.view));
    QCOMPARE(paused->text(), QStringLiteral("⏸ 正在暂停 · 已攒 250 行"));

    pause->click();
    QVERIFY(!pause->isChecked());
    QCOMPARE(pause->text(), QStringLiteral("暂停"));
    QVERIFY(!paused->isVisibleTo(&harness.view));
    QCOMPARE(harness.buffer.pendingCount(), 250);

    harness.view.refreshFromBuffer();
    QCOMPARE(harness.text()->document()->blockCount(), 3 + kExpectedFrameLines);
    harness.flushAll();
    QCOMPARE(harness.text()->document()->blockCount(), 253);
    QCOMPARE(harness.text()->document()->findBlockByNumber(3).text(), QStringLiteral("after 1"));
    QCOMPARE(harness.text()->document()->findBlockByNumber(252).text(), QStringLiteral("after 250"));
}

/*
 * 淘汰计数只有真的淘汰过才显示，文案带行数且用红色（FB-089 的容量淘汰）。
 * 参数：无。返回：无。
 */
void TestLogView::droppedLabelAppearsOnlyWhenPositive()
{
    LogViewHarness harness;
    QLabel *dropped = harness.child<QLabel>("logDroppedLabel");
    QVERIFY(dropped != nullptr);
    QVERIFY(!dropped->isVisibleTo(&harness.view));
    QVERIFY(dropped->styleSheet().contains(QStringLiteral("#ff8585")));

    harness.buffer.setCapacity(4);
    harness.appendAndFlush(joytool::LogLevel::Info, QStringLiteral("trim"), 10);
    QCOMPARE(harness.buffer.droppedCount(), 6);
    QVERIFY(dropped->isVisibleTo(&harness.view));
    QCOMPARE(dropped->text(), QStringLiteral("已淘汰 6 行"));
}

/*
 * 保存日志/打开日志/复制路径三个按钮只发信号，本文件不碰文件也不碰剪贴板（FB-054/FB-058）。
 * 参数：无。返回：无。
 */
void TestLogView::actionButtonsOnlyEmitSignals()
{
    LogViewHarness harness;
    QSignalSpy save(&harness.view, &pages::LogView::saveRequested);
    QSignalSpy openFile(&harness.view, &pages::LogView::openFileRequested);
    QSignalSpy copyPath(&harness.view, &pages::LogView::copyPathRequested);

    harness.child<QPushButton>("logSave")->click();
    harness.child<QPushButton>("logOpen")->click();
    harness.child<QPushButton>("logCopyPath")->click();
    QCOMPARE(save.count(), 1);
    QCOMPARE(openFile.count(), 1);
    QCOMPARE(copyPath.count(), 1);
    QCOMPARE(harness.buffer.totalCount(), 0); /* 三个按钮都没有副作用 */
}

/*
 * 用户滚离底部时自动跟随复选框自动取消勾选并发出 scrollAwayChanged(true)（FB-049/FB-061）。
 * 参数：无。返回：无。
 */
void TestLogView::autoScrollUnchecksWhenScrolledAway()
{
    LogViewHarness harness;
    harness.view.resize(480, 240);
    harness.view.show();
    QTest::qWait(30);

    QCheckBox *follow = harness.child<QCheckBox>("logAutoScroll");
    QVERIFY(follow != nullptr);
    QVERIFY(follow->isChecked());
    QSignalSpy away(&harness.view, &pages::LogView::scrollAwayChanged);

    harness.appendAndFlush(joytool::LogLevel::Info, QStringLiteral("line"), 300);
    QScrollBar *bar = harness.text()->verticalScrollBar();
    QVERIFY(bar->maximum() > 0);
    QCOMPARE(bar->value(), bar->maximum());

    bar->setValue(0);
    QVERIFY(!follow->isChecked());
    QCOMPARE(away.count(), 1);
    QCOMPARE(away.at(0).at(0).toBool(), true);
}

/*
 * 清屏后正文清空、命中标签回 0/0、空状态提示重新出现（FB-059/FB-063/FB-080）。
 * 参数：无。返回：无。
 */
void TestLogView::clearEmptiesViewAndRestoresHint()
{
    LogViewHarness harness;
    QLabel *hint = harness.child<QLabel>("logEmptyHint");
    QVERIFY(hint != nullptr);
    QVERIFY(hint->isVisibleTo(&harness.view));

    harness.appendAndFlush(joytool::LogLevel::Info, QStringLiteral("line"), 10);
    QVERIFY(!hint->isVisibleTo(&harness.view));

    harness.child<QPushButton>("logClear")->click();
    QVERIFY(harness.text()->document()->isEmpty());
    QVERIFY(hint->isVisibleTo(&harness.view));
    QCOMPARE(harness.child<QLabel>("logMatchLabel")->text(), QStringLiteral("0/0"));
}

QTEST_MAIN(TestLogView)
#include "test_log_view.moc"
