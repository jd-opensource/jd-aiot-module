#include "pages/serial/LogView.h"

#include <QCheckBox>
#include <QColor>
#include <QFontMetricsF>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QTextBlock>
#include <QTextBlockFormat>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextEdit>
#include <QTextOption>
#include <QTimer>
#include <QVBoxLayout>

#include "pages/serial/LogViewImpl.h"
#include "widgets/theme.h"

/*
 * 日志视图主实现：把 LogBuffer 的可见行搬到 QPlainTextEdit 上，管过滤/搜索/暂停/跟随/清屏。
 * 职责：正文渲染与缓冲交互；高亮槽在 LogViewHighlights.cpp，四段状态栏与主题取色在
 *       LogViewStatusBar.cpp，私有实现声明在 LogViewImpl.h。
 * 数据流（箭头向右是调用或数据方向）：
 *   串口行 ─► LogBuffer::append ─► 20ms 拍 ─► refreshFromBuffer ─► takeVisibleBatch(≤200 行) ─► logText
 *   用户改等级/搜索 ─► 信号 ─► DebugPanel ─► LogBuffer 改条件 ─► rebuildFromBuffer ─► 整屏重画
 *   用户点保存/打开/复制 ─► 信号 ─► DebugPanel（本文件不碰文件与剪贴板）
 * 入口：refreshFromBuffer（每拍）、rebuildFromBuffer（条件变了）、setDroppedCount/setMatchLabel。
 * 出口：11 个信号（见 LogView.h）。
 * 行格式：块文本就是原始行，不加时间戳也不加等级字母（时间戳只写日志文件，serial_page.py:2755-2761）；
 *         颜色按主题等级色取，制表符按 4 个空格宽显示（logview.py:557）。
 * 行高：18px 与字体行距取大（FB-115），用 QTextBlockFormat 固定高度，可视行数由 Qt 保证至少 1 行。
 * 依据：serial_page.py:2258-2315、2882-2960；logview.py:30-32、306-327、415。
 */
namespace pages
{
namespace
{
/* 单帧上屏行数上限：任务书要求每帧 ≤200 行，直接取缓冲的约定值 */
const int kFrameLines = joytool::LogBuffer::kBatchLines;
/* 正文定容块数：超出后 QPlainTextEdit 自动丢最旧块，挂机再久内存也不涨 */
const int kMaxBlocks = 100000;
/* 上屏节拍：serial_page.py:56 REFRESH_MS=20，落在任务书 16..33 毫秒区间内 */
const int kRefreshMs = 20;
/* 搜索输入防抖：serial_page.py:110 SEARCH_DEBOUNCE_MS，避免逐键重建整屏 */
const int kSearchDebounceMs = 200;
/* 最小行高：logview.py:32 ROW_HEIGHT=18，字体行距更大时取字体行距（FB-115） */
const int kMinRowHeight = 18;

/* 等级换成过滤位；MON 没有对应位，永远不参与过滤（FB-081） */
joytool::LogLevelFlag levelFlagOf(joytool::LogLevel level)
{
    switch (level)
    {
    case joytool::LogLevel::Verbose:
        return joytool::LogLevelFlag::Verbose;
    case joytool::LogLevel::Debug:
        return joytool::LogLevelFlag::Debug;
    case joytool::LogLevel::Info:
        return joytool::LogLevelFlag::Info;
    case joytool::LogLevel::Warn:
        return joytool::LogLevelFlag::Warn;
    case joytool::LogLevel::Error:
        return joytool::LogLevelFlag::Error;
    case joytool::LogLevel::Raw:
        return joytool::LogLevelFlag::Raw;
    default:
        return joytool::LogLevelFlag(0);
    }
}

/* 建一个等级复选框：全称文案（FB-047），文字用主题等级色，只有 VERBOSE 默认不勾（FB-047） */
QCheckBox *makeLevelBox(joytool::LogLevel level, QWidget *parent)
{
    QCheckBox *box = new QCheckBox(joytool::levelLabel(level), parent);
    box->setObjectName(QStringLiteral("levelFilter%1").arg(joytool::levelLetter(level)));
    box->setStyleSheet(QStringLiteral("color: %1;")
                           .arg(widgets::theme::levelColor(joytool::levelLetter(level))));
    box->setChecked(level != joytool::LogLevel::Verbose);
    return box;
}
} // namespace

/*
 * 构造私有实现。
 * 参数：owner 是外层 LogView（发信号和回收都靠它），buffer 是日志缓冲。
 * 返回：无。
 */
LogView::Impl::Impl(LogView *owner, joytool::LogBuffer *buffer)
    : QObject(owner)
    , view(owner)
    , buffer(buffer)
{
    activityClock.start();
}

/*
 * 搭整块界面。
 * 参数：无。返回：无。顺序：等级行、搜索行、标题按钮行、正文、四段状态栏。
 */
void LogView::Impl::buildUi()
{
    QVBoxLayout *layout = new QVBoxLayout(view);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);

    QHBoxLayout *levelRow = new QHBoxLayout;
    buildLevelRow(levelRow);
    layout->addLayout(levelRow);

    QHBoxLayout *searchRow = new QHBoxLayout;
    buildSearchRow(searchRow);
    layout->addLayout(searchRow);

    QHBoxLayout *header = new QHBoxLayout;
    buildHeader(header);
    layout->addLayout(header);

    buildLogArea(layout);
    buildStatusBar(layout);

    wireSignals();
    applyFonts();
    applyTheme();
    refreshLabels();
}

/* 第一行：显示等级 + 六个复选框；MON 不参与过滤，所以没有它的框（FB-047/FB-081） */
void LogView::Impl::buildLevelRow(QHBoxLayout *row)
{
    QLabel *caption = new QLabel(QStringLiteral("显示等级"), view);
    caption->setObjectName(QStringLiteral("logLevelCaption"));
    row->addWidget(caption);

    const joytool::LogLevel levels[] = {joytool::LogLevel::Verbose, joytool::LogLevel::Debug,
                                        joytool::LogLevel::Info, joytool::LogLevel::Warn,
                                        joytool::LogLevel::Error, joytool::LogLevel::Raw};
    for (const joytool::LogLevel level : levels)
    {
        QCheckBox *box = makeLevelBox(level, view);
        levelBoxes.append(qMakePair(box, level));
        row->addWidget(box);
        connect(box, &QCheckBox::toggled, this, [this] { onLevelChanged(); });
    }
    row->addStretch(1);
}

/* 第二行：搜索框 + 上/下一处 + 命中标签 + 仅匹配（FB-056/FB-057/FB-062） */
void LogView::Impl::buildSearchRow(QHBoxLayout *row)
{
    QLabel *caption = new QLabel(QStringLiteral("搜索"), view);
    row->addWidget(caption);

    search = new QLineEdit(view);
    search->setObjectName(QStringLiteral("logSearch"));
    search->setPlaceholderText(QStringLiteral("输入关键字（大小写不敏感）"));
    search->setClearButtonEnabled(true);
    search->setMaximumWidth(240);
    row->addWidget(search);

    searchPrev = new QPushButton(QStringLiteral("上"), view);
    searchPrev->setObjectName(QStringLiteral("logSearchPrev"));
    row->addWidget(searchPrev);

    searchNext = new QPushButton(QStringLiteral("下"), view);
    searchNext->setObjectName(QStringLiteral("logSearchNext"));
    row->addWidget(searchNext);

    matchLabel = new QLabel(QStringLiteral("0/0"), view);
    matchLabel->setObjectName(QStringLiteral("logMatchLabel"));
    row->addWidget(matchLabel);

    onlyMatch = new QCheckBox(QStringLiteral("仅匹配"), view);
    onlyMatch->setObjectName(QStringLiteral("logOnlyMatch"));
    onlyMatch->setToolTip(QStringLiteral("只显示含搜索词的行；MON 提示行始终显示"));
    row->addWidget(onlyMatch);
    row->addStretch(1);
}

/* 标题按钮行：日志输出 + 自动跟随/暂停/清屏/保存/打开/复制路径（FB-054/058/059/060/061） */
void LogView::Impl::buildHeader(QHBoxLayout *row)
{
    QLabel *title = new QLabel(QStringLiteral("日志输出"), view);
    title->setObjectName(QStringLiteral("logCardTitle"));
    row->addWidget(title);
    row->addStretch(1);

    autoScroll = new QCheckBox(QStringLiteral("自动滚动"), view);
    autoScroll->setObjectName(QStringLiteral("logAutoScroll"));
    autoScroll->setChecked(true);
    row->addWidget(autoScroll);

    pause = new QPushButton(QStringLiteral("暂停"), view);
    pause->setObjectName(QStringLiteral("logPause"));
    pause->setCheckable(true);
    row->addWidget(pause);

    clear = new QPushButton(QStringLiteral("清屏"), view);
    clear->setObjectName(QStringLiteral("logClear"));
    row->addWidget(clear);

    save = new QPushButton(QStringLiteral("保存日志"), view);
    save->setObjectName(QStringLiteral("logSave"));
    row->addWidget(save);

    openFile = new QPushButton(QStringLiteral("打开日志"), view);
    openFile->setObjectName(QStringLiteral("logOpen"));
    row->addWidget(openFile);

    copyPath = new QPushButton(QStringLiteral("复制路径"), view);
    copyPath->setObjectName(QStringLiteral("logCopyPath"));
    row->addWidget(copyPath);
}

/* 正文区：QPlainTextEdit 定容块数，空状态提示浮在中间（FB-063/FB-078） */
void LogView::Impl::buildLogArea(QVBoxLayout *layout)
{
    QGridLayout *area = new QGridLayout;
    area->setContentsMargins(0, 0, 0, 0);

    text = new QPlainTextEdit(view);
    text->setObjectName(QStringLiteral("logText"));
    text->setReadOnly(true);
    text->setFocusPolicy(Qt::StrongFocus); /* 数字键高亮要求正文能拿焦点（FB-108） */
    text->setMaximumBlockCount(kMaxBlocks);
    text->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    text->setWordWrapMode(QTextOption::WrapAnywhere); /* 源码按字符宽度折行（logview.py:306-327） */
    text->setUndoRedoEnabled(false);
    area->addWidget(text, 0, 0);

    hint = new QLabel(QStringLiteral("尚未连接设备 · 连接后这里显示串口日志"), view);
    hint->setObjectName(QStringLiteral("logEmptyHint"));
    hint->setAttribute(Qt::WA_TransparentForMouseEvents); /* 提示浮层不能挡住滚轮与选中 */
    area->addWidget(hint, 0, 0, Qt::AlignCenter);
    layout->addLayout(area, 1);
}

/* 接本控件内部的输入：所有跨文件语义只发信号（见 LogView.h 数据流） */
void LogView::Impl::wireSignals()
{
    tick = new QTimer(view);
    tick->setInterval(kRefreshMs);
    connect(tick, &QTimer::timeout, view, &LogView::refreshFromBuffer);
    tick->start();

    searchDebounce = new QTimer(view);
    searchDebounce->setSingleShot(true);
    searchDebounce->setInterval(kSearchDebounceMs);

    connect(search, &QLineEdit::textChanged, this, [this] { searchDebounce->start(); });
    connect(searchDebounce, &QTimer::timeout, this, [this] {
        emit view->searchChanged(search->text(), onlyMatch->isChecked());
    });
    connect(search, &QLineEdit::returnPressed, this, [this] { emit view->searchStepRequested(1); });
    connect(onlyMatch, &QCheckBox::toggled, this, [this] { onOnlyMatchChanged(); });
    connect(searchPrev, &QPushButton::clicked, this, [this] { emit view->searchStepRequested(-1); });
    connect(searchNext, &QPushButton::clicked, this, [this] { emit view->searchStepRequested(1); });
    connect(pause, &QPushButton::toggled, this, [this](bool paused) { onPauseChanged(paused); });
    connect(autoScroll, &QCheckBox::toggled, this, [this](bool on) {
        if (on)
        {
            scrollToBottom();
        }
        emit view->autoScrollToggled(on);
    });
    connect(clear, &QPushButton::clicked, this, [this] { emit view->clearRequested(); });
    connect(save, &QPushButton::clicked, this, [this] { emit view->saveRequested(); });
    connect(openFile, &QPushButton::clicked, this, [this] { emit view->openFileRequested(); });
    connect(copyPath, &QPushButton::clicked, this, [this] { emit view->copyPathRequested(); });
    connect(text->verticalScrollBar(), &QScrollBar::valueChanged, this, [this] { onScrollChanged(); });
    connect(text, &QPlainTextEdit::textChanged, this, [this] { updateEmptyHint(); });

    /* 数字键高亮要求焦点在正文里也能收到：过滤器装在正文和外层控件上（FB-108/FB-109） */
    text->installEventFilter(this);
    view->installEventFilter(this);
}

/*
 * 追加一行到正文末尾。
 * 参数：line 是要上屏的一行。返回：无。
 * 颜色按主题等级色取（FB-116）；行高固定成 18px 与字体行距的较大值（FB-115）。
 */
void LogView::Impl::appendRow(const joytool::LogLine &line)
{
    QTextCursor cursor(text->document());
    cursor.movePosition(QTextCursor::End);
    if (!text->document()->isEmpty())
    {
        cursor.insertBlock();
    }
    QTextBlockFormat blockFormat;
    blockFormat.setLineHeight(rowHeight, QTextBlockFormat::FixedHeight);
    cursor.setBlockFormat(blockFormat);
    QTextCharFormat format;
    format.setForeground(QColor(levelColorOf(line.level)));
    cursor.insertText(line.text, format);
}

/* 追加一批行。参数：rows 按到达顺序。返回：无。 */
void LogView::Impl::appendRows(const QList<joytool::LogLine> &rows)
{
    for (const joytool::LogLine &line : rows)
    {
        appendRow(line);
    }
}

/* 把视口贴到最新一行。参数：无。返回：无。 */
void LogView::Impl::scrollToBottom()
{
    QScrollBar *bar = text->verticalScrollBar();
    bar->setValue(bar->maximum());
}

/*
 * 判断视口是否贴在最新一行。
 * 参数：无。返回：true 表示滚到底（没有可滚空间也算到底）。
 */
bool LogView::Impl::isScrollAtBottom() const
{
    const QScrollBar *bar = text->verticalScrollBar();
    return bar->value() >= bar->maximum();
}

/*
 * 滚动条位置变化。
 * 参数：无。返回：无。
 * 只认程序补行之外的滚动：补行时滚动条上限在变，位置没跟着动，不能误判成用户滚离。
 */
void LogView::Impl::onScrollChanged()
{
    if (appending)
    {
        return;
    }
    const bool atBottom = isScrollAtBottom();
    if (atBottom == lastAtBottom)
    {
        return;
    }
    lastAtBottom = atBottom;
    if (!atBottom && autoScroll->isChecked())
    {
        autoScroll->setChecked(false); /* 关闭勾选会触发 toggled → 发 autoScrollToggled(false) */
    }
    emit view->scrollAwayChanged(!atBottom);
}

/*
 * 记下当前命中行的整行底色。
 * 参数：blockIndex 是正文块号，越界就只清掉底色。返回：无。
 * 只改底色不挪视口：每拍刷新时不能把用户正在看的行拽走。
 */
void LogView::Impl::rebuildMatchSelection(int blockIndex)
{
    matchSelection.clear();
    if (blockIndex < 0 || blockIndex >= text->document()->blockCount())
    {
        return;
    }
    QTextEdit::ExtraSelection selection;
    selection.format.setBackground(QColor(widgets::theme::getColor(QStringLiteral("select"))));
    selection.format.setProperty(QTextFormat::FullWidthSelection, true);
    selection.cursor = QTextCursor(text->document()->findBlockByNumber(blockIndex));
    matchSelection.append(selection);
}

/*
 * 把视口挪到命中块。
 * 参数：blockIndex 是正文块号，越界不动。返回：无。
 * 居中显示，对应源码跳转后目标上方留半屏（logview.py:183-184）。
 */
void LogView::Impl::focusMatchBlock(int blockIndex)
{
    if (blockIndex < 0 || blockIndex >= text->document()->blockCount())
    {
        return;
    }
    text->setTextCursor(QTextCursor(text->document()->findBlockByNumber(blockIndex)));
    text->centerCursor();
}

/*
 * 把命中序号换算成正文块号。
 * 参数：matchIndex 是 0 起的命中序号。返回：块号，越界返回 -1。
 * 正文只放可见行，所以「这条命中行之前还有几条可见行」就是块号；用缓冲的只读访问器取行号，
 * 界面层不再自己复算什么行可见。
 */
int LogView::Impl::blockOfMatchRow(int matchIndex) const
{
    if (buffer == nullptr)
    {
        return -1;
    }
    const int row = buffer->matchRowAt(matchIndex);
    if (row < 0)
    {
        return -1;
    }
    int block = 0;
    for (int index = 0; index < row; ++index)
    {
        if (buffer->isRowVisibleAt(index))
        {
            ++block;
        }
    }
    return block;
}

/* 把六个复选框的勾选状态拼成等级位。参数：无。返回：等级位集合。 */
joytool::LogLevelFilter LogView::Impl::checkedLevelMask() const
{
    joytool::LogLevelFilter mask;
    for (const QPair<QCheckBox *, joytool::LogLevel> &entry : levelBoxes)
    {
        if (entry.first->isChecked())
        {
            mask |= levelFlagOf(entry.second);
        }
    }
    return mask;
}

/* 等级框变了：只把位组合发出去，可见集合由 DebugPanel 落到缓冲后再重建（FB-055/FB-081） */
void LogView::Impl::onLevelChanged()
{
    emit view->levelFilterChanged(checkedLevelMask());
}

/* 「仅匹配」立刻生效；源码只对搜索框键入做 200ms 防抖（serial_page.py:2946-2947） */
void LogView::Impl::onOnlyMatchChanged()
{
    emit view->searchChanged(search->text(), onlyMatch->isChecked());
}

/*
 * 暂停开关变化。
 * 参数：paused 为真表示暂停。返回：无。
 * 按钮文字跟源码一样在「暂停/继续」之间切（serial_page.py:2964-2971）。
 */
void LogView::Impl::onPauseChanged(bool paused)
{
    pause->setText(paused ? QStringLiteral("继续") : QStringLiteral("暂停"));
    emit view->pauseToggled(paused);
    refreshLabels();
}

/*
 * 取一批新到的可见行上屏。
 * 参数：无。返回：无。每拍最多 kFrameLines 行，剩余留到下一拍（FB-048/FB-078）。
 */
void LogView::refreshFromBuffer()
{
    if (m_impl->buffer == nullptr)
    {
        return;
    }
    const QList<joytool::LogLine> rows = m_impl->buffer->takeVisibleBatch(kFrameLines);
    if (!rows.isEmpty())
    {
        m_impl->appending = true;
        m_impl->appendRows(rows);
        m_impl->activityClock.restart(); /* 有新行：空闲计时归零（FB-051） */
        m_impl->idleShown = false;
        if (!m_impl->highlightTerms.isEmpty())
        {
            m_impl->extendHighlights(qMax(0, m_impl->scanFromBlock - m_impl->lookbackBlocks()));
        }
        if (m_impl->autoScroll->isChecked())
        {
            m_impl->scrollToBottom();
        }
        m_impl->lastAtBottom = m_impl->isScrollAtBottom();
        m_impl->appending = false;
    }
    m_impl->refreshLabels();
}

/*
 * 按缓冲重建整屏。
 * 参数：无。返回：无。原来贴底就重建后贴底，否则回顶（FB-084）。
 */
void LogView::rebuildFromBuffer()
{
    if (m_impl->buffer == nullptr)
    {
        return;
    }
    const bool keepBottom = m_impl->autoScroll->isChecked() && m_impl->buffer->isAtBottom();
    m_impl->appending = true;
    m_impl->text->clear();
    m_impl->text->setExtraSelections(QList<QTextEdit::ExtraSelection>()); /* 旧块没了，底色一并清掉 */
    for (int index = 0; index < m_impl->buffer->totalCount(); ++index)
    {
        if (m_impl->buffer->isRowVisibleAt(index))
        {
            m_impl->appendRow(m_impl->buffer->lineAt(index));
        }
    }
    if (keepBottom)
    {
        m_impl->scrollToBottom();
    }
    else
    {
        m_impl->text->verticalScrollBar()->setValue(0);
    }
    m_impl->lastAtBottom = m_impl->isScrollAtBottom();
    m_impl->appending = false;
    m_impl->refreshLabels();
    m_impl->reapplyDecorations();
}

/*
 * 刷新命中标签，并跳到当前命中处。
 * 参数：current 当前第几处（1 起，0 表示还没跳），total 总命中数。返回：无。
 * 跳转要停掉自动跟随，否则新日志立刻把视口拽回底部（serial_page.py:2956-2957）。
 */
void LogView::setMatchLabel(int current, int total)
{
    m_impl->matchLabel->setText(QStringLiteral("%1/%2").arg(current).arg(total));
    const int block = current > 0 ? m_impl->blockOfMatchRow(current - 1) : -1;
    m_impl->rebuildMatchSelection(block);
    m_impl->rebuildExtraSelections();
    if (block < 0)
    {
        return;
    }
    if (m_impl->autoScroll->isChecked())
    {
        m_impl->autoScroll->setChecked(false);
    }
    m_impl->focusMatchBlock(block);
}

/*
 * 构造日志视图。
 * 参数：buffer 是日志缓冲（不接管所有权，必须活得比视图久），parent 是父控件。
 * 返回：无。控件树在 Impl::buildUi 里一次搭好，主题变化时重取颜色。
 */
LogView::LogView(joytool::LogBuffer *buffer, QWidget *parent)
    : QWidget(parent)
    , m_impl(new Impl(this, buffer))
{
    setObjectName(QStringLiteral("logView"));
    m_impl->buildUi();
    connect(widgets::theme::Theme::instance(), &widgets::theme::Theme::changed, this,
            [this] { m_impl->applyTheme(); });
}
} // namespace pages
