#include <QApplication>
#include <QCheckBox>
#include <QColor>
#include <QFontMetricsF>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QSignalSpy>
#include <QTextBlock>
#include <QTextBlockFormat>
#include <QTextDocument>
#include <QTextEdit>
#include <QTextFragment>
#include <QtMath>
#include <QtTest>

#include "model/log_buffer.h"
#include "pages/serial/LogView.h"
#include "widgets/theme.h"

/*
 * 日志视图界面单测：定容与单帧上限、六种等级取色、搜索命中与上下一处、暂停不增/恢复补齐、
 * 淘汰标签、滚离底部取消跟随、清屏恢复空提示，以及数字键高亮槽（开关/九色/跨行/反色/清空）。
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

/* 选中某块的字符区间：块号 + 块内 0 起起止，用来喂给高亮槽 */
void selectBlockRange(QPlainTextEdit *text, int block, int from, int to)
{
    QTextCursor cursor(text->document()->findBlockByNumber(block));
    cursor.setPosition(cursor.position() + from);
    cursor.setPosition(cursor.position() + (to - from), QTextCursor::KeepAnchor);
    text->setTextCursor(cursor);
}

/* 给正文发一个数字键：模拟焦点在日志框里按键，事件走 LogView 的 eventFilter */
void sendDigit(QPlainTextEdit *text, int key, Qt::KeyboardModifiers modifiers = Qt::NoModifier)
{
    QKeyEvent event(QEvent::KeyPress, key, modifiers);
    QApplication::sendEvent(text, &event);
}

/* 找有没有一段「选中文字等于 term、底色等于 color」的高亮 */
bool hasHighlight(const QPlainTextEdit *text, const QString &term, const QString &color)
{
    const QList<QTextEdit::ExtraSelection> selections = text->extraSelections();
    for (const QTextEdit::ExtraSelection &selection : selections)
    {
        if (selection.cursor.selectedText() == term
            && selection.format.background().color().name() == color)
        {
            return true;
        }
    }
    return false;
}

/* 取第一段选中文字等于 term 的高亮文字色；没有这段返回空串 */
QString highlightForeground(const QPlainTextEdit *text, const QString &term)
{
    const QList<QTextEdit::ExtraSelection> selections = text->extraSelections();
    for (const QTextEdit::ExtraSelection &selection : selections)
    {
        if (selection.cursor.selectedText() == term)
        {
            return selection.format.foreground().color().name();
        }
    }
    return QString();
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
    void highlightSlotsToggleAndClear();
    void highlightNineDefaultColors();
    void crossLineHighlightSpansEachLine();
    void statusBarShowsFourSegments();
    void idleNoticeShowsAfterTimeoutAndClears();
    void idleIgnoresFilteredRows();
    void rowHeightMatchesFontOr18();
    void themeSwitchReColorsLevelLines();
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
    const QString letters[] = {QStringLiteral("V"), QStringLiteral("D"), QStringLiteral("I"),
                               QStringLiteral("W"), QStringLiteral("E"), QStringLiteral("RAW")};
    for (int index = 0; index < 7; ++index)
    {
        /* 等级色取当前主题（浅色配色下是另一套可读色），MON 用工具提示色 */
        const QString expected = index == 6 ? widgets::theme::monColor()
                                            : widgets::theme::levelColor(letters[index]);
        QCOMPARE(harness.blockColor(index), QColor(expected).name());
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
    QCOMPARE(paused->text(), QStringLiteral("⏸ 已暂停 · 已攒 250 行"));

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
    /* 红色走主题 danger token，不再写死字面量（theme-audit 条目 14） */
    QVERIFY(harness.view.styleSheet().contains(widgets::theme::getColor(QStringLiteral("danger"))));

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

/*
 * 数字键 1~9 入槽、同词再按取消、无选区按数字清槽、数字 0 清全部；highlightTerms() 返回副本（FB-108/109/110）。
 * 参数：无。返回：无。
 */
void TestLogView::highlightSlotsToggleAndClear()
{
    LogViewHarness harness;
    harness.appendAndFlush(joytool::LogLevel::Info, QStringLiteral("boot start"), 1);
    harness.appendAndFlush(joytool::LogLevel::Info, QStringLiteral("wifi ready"), 1);

    selectBlockRange(harness.text(), 0, 0, 4); /* boot */
    sendDigit(harness.text(), Qt::Key_1);
    QCOMPARE(harness.view.highlightTerms().value(1), QStringLiteral("boot"));
    QVERIFY(hasHighlight(harness.text(), QStringLiteral("boot"), widgets::theme::highlightColor(1)));

    /* 副本改动不影响内部状态（FB-110） */
    QMap<int, QString> copy = harness.view.highlightTerms();
    copy.insert(9, QStringLiteral("junk"));
    QCOMPARE(harness.view.highlightTerms().size(), 1);

    sendDigit(harness.text(), Qt::Key_1); /* 同词再按 → 取消该槽 */
    QVERIFY(!harness.view.highlightTerms().contains(1));
    QVERIFY(harness.text()->extraSelections().isEmpty());

    selectBlockRange(harness.text(), 1, 0, 4); /* wifi，走小键盘 */
    sendDigit(harness.text(), Qt::Key_2, Qt::KeypadModifier);
    QCOMPARE(harness.view.highlightTerms().value(2), QStringLiteral("wifi"));

    /* 无选区按同一个数字 → 清掉该槽 */
    QTextCursor cleared = harness.text()->textCursor();
    cleared.clearSelection();
    harness.text()->setTextCursor(cleared);
    sendDigit(harness.text(), Qt::Key_2);
    QVERIFY(harness.view.highlightTerms().isEmpty());

    /* 数字 0 清全部 */
    selectBlockRange(harness.text(), 0, 0, 4);
    sendDigit(harness.text(), Qt::Key_1);
    selectBlockRange(harness.text(), 1, 0, 4);
    sendDigit(harness.text(), Qt::Key_2);
    QCOMPARE(harness.view.highlightTerms().size(), 2);
    sendDigit(harness.text(), Qt::Key_0);
    QVERIFY(harness.view.highlightTerms().isEmpty());
    QVERIFY(harness.text()->extraSelections().isEmpty());
}

/*
 * 九个槽的底色逐槽核对（取当前主题的两套色表），高亮区文字统一反色成 #000000（FB-111/FB-119）。
 * 参数：无。返回：无。
 */
void TestLogView::highlightNineDefaultColors()
{
    LogViewHarness harness;
    for (int slot = 1; slot <= 9; ++slot)
    {
        harness.appendAndFlush(joytool::LogLevel::Info, QStringLiteral("tok%1").arg(slot), 1);
    }

    for (int slot = 1; slot <= 9; ++slot)
    {
        const QString token = QStringLiteral("tok%1").arg(slot);
        selectBlockRange(harness.text(), slot - 1, 0, 4);
        sendDigit(harness.text(), Qt::Key_0 + slot);
        QVERIFY(hasHighlight(harness.text(), token, widgets::theme::highlightColor(slot)));
        QCOMPARE(highlightForeground(harness.text(), token), QStringLiteral("#000000"));
    }
}

/*
 * 跨行选区逐行着色：首行取尾部、末行取头部；两行都铺槽色并反色（FB-112）。
 * 参数：无。返回：无。
 */
void TestLogView::crossLineHighlightSpansEachLine()
{
    LogViewHarness harness;
    harness.buffer.append(joytool::LogLevel::Info, QStringLiteral("aa"));
    harness.buffer.append(joytool::LogLevel::Info, QStringLiteral("bb"));
    harness.flushAll();

    QTextCursor cursor(harness.text()->document()->findBlockByNumber(0));
    cursor.setPosition(harness.text()->document()->findBlockByNumber(1).position() + 2,
                       QTextCursor::KeepAnchor);
    harness.text()->setTextCursor(cursor);
    sendDigit(harness.text(), Qt::Key_1);

    QCOMPARE(harness.view.highlightTerms().value(1), QStringLiteral("aa\nbb"));
    const QString slotColor = widgets::theme::highlightColor(1);
    QVERIFY(hasHighlight(harness.text(), QStringLiteral("aa"), slotColor));
    QVERIFY(hasHighlight(harness.text(), QStringLiteral("bb"), slotColor));
    QCOMPARE(highlightForeground(harness.text(), QStringLiteral("aa")), QStringLiteral("#000000"));

    sendDigit(harness.text(), Qt::Key_1); /* 同词再按取消 */
    QVERIFY(harness.view.highlightTerms().isEmpty());
    QVERIFY(harness.text()->extraSelections().isEmpty());
}

/*
 * 四段状态栏：连接态 / 显示·总行数 / 日志文件大小 / 暂停状态，文案与源码口径一致（FB-050）。
 * 参数：无。返回：无。
 */
void TestLogView::statusBarShowsFourSegments()
{
    LogViewHarness harness;
    QLabel *conn = harness.child<QLabel>("logConnectionLabel");
    QLabel *count = harness.child<QLabel>("logCountLabel");
    QLabel *file = harness.child<QLabel>("logFileLabel");
    QLabel *paused = harness.child<QLabel>("logPausedLabel");
    QVERIFY(conn != nullptr);
    QVERIFY(count != nullptr);
    QVERIFY(file != nullptr);
    QVERIFY(paused != nullptr);
    QCOMPARE(conn->text(), QStringLiteral("未连接"));

    harness.view.setConnectionStatus(true, QStringLiteral("● 已连接 COM44@115200"));
    harness.view.setLogFileInfo(QStringLiteral("D:/tmp/logs/serial-20261204-120000.log"), 12 * 1024);
    harness.appendAndFlush(joytool::LogLevel::Info, QStringLiteral("row"), 3);

    QCOMPARE(conn->text(), QStringLiteral("● 已连接 COM44@115200"));
    QCOMPARE(count->text(), QStringLiteral("显示 3 / 共 3 行"));
    QCOMPARE(file->text(), QStringLiteral("▤ serial-20261204-120000.log (12KB)"));
    QVERIFY(file->isVisibleTo(&harness.view));
    QVERIFY(!paused->isVisibleTo(&harness.view));

    harness.child<QPushButton>("logPause")->click();
    QVERIFY(paused->isVisibleTo(&harness.view));
    QCOMPARE(paused->text(), QStringLiteral("⏸ 已暂停"));

    harness.child<QPushButton>("logPause")->click();
    QVERIFY(!paused->isVisibleTo(&harness.view));
}

/*
 * 已连接但久无输出时空闲提示出现，来新行立刻撤掉，断开连接不提示（FB-051/FB-066）。
 * 参数：无。返回：无。
 */
void TestLogView::idleNoticeShowsAfterTimeoutAndClears()
{
    LogViewHarness harness;
    harness.view.setIdleTimeoutSeconds(1);
    QLabel *idle = harness.child<QLabel>("logIdleLabel");
    QVERIFY(idle != nullptr);
    QVERIFY(!idle->isVisibleTo(&harness.view)); /* 未连接不提示 */

    harness.view.setConnectionStatus(true, QStringLiteral("● 已连接 COM44@115200"));
    QTest::qWait(1100);
    harness.view.refreshFromBuffer();
    QVERIFY(idle->isVisibleTo(&harness.view));
    QCOMPARE(idle->text(), QStringLiteral("… 等待日志打印 (设备已连接, 暂无输出)"));

    harness.appendAndFlush(joytool::LogLevel::Info, QStringLiteral("row"), 1);
    QVERIFY(!idle->isVisibleTo(&harness.view)); /* 来新行立刻撤掉 */

    harness.view.setConnectionStatus(false, QStringLiteral("未连接"));
    QTest::qWait(1100);
    harness.view.refreshFromBuffer();
    QVERIFY(!idle->isVisibleTo(&harness.view)); /* 断开后不提示 */
}

/*
 * 行高取 18px 与字体行距的较大值，块格式是固定高度（FB-115）。可视行数由 Qt 保证至少 1 行。
 * 参数：无。返回：无。
 */
void TestLogView::rowHeightMatchesFontOr18()
{
    LogViewHarness harness;
    harness.appendAndFlush(joytool::LogLevel::Info, QStringLiteral("row"), 1);
    const QTextBlock block = harness.text()->document()->findBlockByNumber(0);
    const QTextBlockFormat format = block.blockFormat();
    QVERIFY(format.lineHeightType() == QTextBlockFormat::FixedHeight);
    const int expected = qMax(18, qCeil(QFontMetricsF(harness.text()->font()).height()));
    QCOMPARE(qRound(format.lineHeight()), expected);
    QVERIFY(format.lineHeight() >= 18.0);
}

/*
 * 切主题后正文等级色重取（深色 graphite → 浅色 ivory 换成可读色），样式表也换成新 token。
 * 参数：无。返回：无。
 */
void TestLogView::themeSwitchReColorsLevelLines()
{
    LogViewHarness harness;
    harness.appendAndFlush(joytool::LogLevel::Info, QStringLiteral("row"), 1);
    const QString original = widgets::theme::Theme::instance()->palette();
    QCOMPARE(harness.blockColor(0),
             QColor(widgets::theme::levelColor(QStringLiteral("I"))).name());

    QVERIFY(widgets::theme::Theme::instance()->setPalette(QStringLiteral("ivory")));
    QCOMPARE(harness.blockColor(0),
             QColor(widgets::theme::levelColor(QStringLiteral("I"))).name());
    QCOMPARE(harness.blockColor(0), QStringLiteral("#2f7d51")); /* ivory 下 INFO 的可读绿 */
    QVERIFY(harness.view.styleSheet().contains(
        widgets::theme::getColor(QStringLiteral("terminal_bg"))));

    widgets::theme::Theme::instance()->setPalette(original);
}

/*
 * 只喂被过滤掉的行（只勾 INFO 却一直来 DEBUG）不得误报空闲提示；来一条可见行计时归零（FB-051/FB-066）。
 * 参数：无。返回：无。
 */
void TestLogView::idleIgnoresFilteredRows()
{
    LogViewHarness harness;
    harness.view.setIdleTimeoutSeconds(1);
    harness.view.setConnectionStatus(true, QStringLiteral("● 已连接 COM44@115200"));
    QLabel *idle = harness.child<QLabel>("logIdleLabel");
    QCheckBox *debugBox = harness.child<QCheckBox>("levelFilterD");
    QVERIFY(idle != nullptr);
    QVERIFY(debugBox != nullptr);
    debugBox->setChecked(false); /* 只显示 INFO，DEBUG 行走过滤路径 */

    /* 每 300ms 一条被过滤的 DEBUG 行：跨过 1 秒阈值也不该出现空闲提示 */
    for (int index = 0; index < 4; ++index)
    {
        harness.buffer.append(joytool::LogLevel::Debug, QStringLiteral("hidden %1").arg(index));
        harness.view.refreshFromBuffer();
        QTest::qWait(300);
        QVERIFY(!idle->isVisibleTo(&harness.view));
    }
    QCOMPARE(harness.text()->document()->blockCount(), 1); /* 一行都没上屏，只有空块 */

    /* 停喂后过了阈值才提示，说明计时确实在走 */
    QTest::qWait(1100);
    harness.view.refreshFromBuffer();
    QVERIFY(idle->isVisibleTo(&harness.view));

    /* 来一条可见行：计时归零，提示立刻撤掉 */
    harness.appendAndFlush(joytool::LogLevel::Info, QStringLiteral("visible"), 1);
    QVERIFY(!idle->isVisibleTo(&harness.view));
}

QTEST_MAIN(TestLogView)
#include "test_log_view.moc"
