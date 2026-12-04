#include "pages/serial/LogView.h"

#include <QCheckBox>
#include <QColor>
#include <QEvent>
#include <QFont>
#include <QFontMetricsF>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QPair>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QStringList>
#include <QTextBlock>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextEdit>
#include <QTextOption>
#include <QTimer>
#include <QVBoxLayout>

/*
 * 日志视图：把 LogBuffer 的可见行搬到 QPlainTextEdit 上，并收集过滤/搜索/暂停/跟随/保存这些操作。
 * 职责：只做显示与输入收集；等级、搜索词、暂停、跟随的真实状态都在 LogBuffer 里，这里改完只发信号。
 * 数据流（箭头向右是调用或数据方向）：
 *   串口行 ─► LogBuffer::append ─► 20ms 拍 ─► refreshFromBuffer ─► takeVisibleBatch(≤200 行) ─► logText
 *   用户改等级/搜索 ─► 信号 ─► DebugPanel ─► LogBuffer 改条件 ─► rebuildFromBuffer ─► 整屏重画
 *   用户点保存/打开/复制 ─► 信号 ─► DebugPanel（本文件不碰文件与剪贴板）
 * 入口：refreshFromBuffer（定时器每拍）、rebuildFromBuffer（条件变了）、setDroppedCount/setMatchLabel（刷计数）。
 * 出口：levelFilterChanged / searchChanged / searchStepRequested / pauseToggled / autoScrollToggled /
 *       scrollAwayChanged / clearRequested / saveRequested / openFileRequested / copyPathRequested。
 * 关键时序：追加只进缓冲，攒到下一拍统一上屏；每拍最多 200 行，超出留到下一拍，避免爆刷卡界面。
 * 高亮槽：焦点在正文里按 1~9 把选中文本放进对应颜色槽，再按同键取消，0 清全部（FB-108/FB-109）；
 *         颜色槽用 ExtraSelections 铺底、文字统一黑色反色（FB-111/FB-116..FB-119），跨行选区逐行着色（FB-112）；
 *         highlightTerms() 返回副本供查询（FB-110）。
 * 控件对象名（tests/gui/test_log_view.cpp 按名取控件）：
 *   logText 正文 | logEmptyHint 空状态 | levelFilter<V|D|I|W|E|RAW> 等级框 | logSearch 搜索框
 *   logOnlyMatch 仅匹配 | logSearchPrev/logSearchNext 上/下一处 | logMatchLabel 命中 | logAutoScroll 跟随
 *   logPause 暂停 | logClear 清屏 | logSave/logOpen/logCopyPath 三个只发信号的按钮
 *   logDroppedLabel 淘汰计数 | logPausedLabel 暂停攒行 | logCountLabel 显示/总数
 * 行格式：块文本就是原始行，不加时间戳也不加等级字母——源码把时间戳只写进日志文件
 *         （serial_page.py:2755-2761），视图画的是 line 原文、颜色按等级取（logview.py:648-651）；
 *         制表符按 4 个空格宽显示（logview.py:557），块内保留原字符，复制出来不变形。
 * 依据：serial_page.py:2258-2315（日志卡）、2882-2960（收行/过滤/搜索/暂停）、
 *       logview.py:30-31、111-202、468-528（节拍、追加、过滤、命中）。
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
/* 正文配色：serial_page.py:77-79 与 109（底色/前景/命中底色） */
const char kLogBackground[] = "#242424";
const char kLogForeground[] = "#d7e8ee";
const char kSearchBackground[] = "#3a3a1f";
/* 淘汰提示色：serial_page.py:74 亮红，与 ERROR 行同色 */
const char kDroppedColor[] = "#ff8585";
/* 九个高亮槽的默认底色，逐项取自 logview.py:36-39 */
const char kHighlightColors[9][8] = {"#ffd54f", "#4dd0e1", "#81c784", "#ffb74d", "#f48fb1",
                                     "#b39ddb", "#e57373", "#dce775", "#64b5f6"};
/* 高亮区文字统一反色成黑色，保证彩底上的对比度（logview.py:45） */
const char kHighlightForeground[] = "#000000";

/* 一条高亮词在正文里的一段：块号 + 块内起止字符 */
struct HighlightSpan
{
    int block = 0; /* 正文块号 */
    int start = 0; /* 块内起始字符 */
    int end = 0;   /* 块内结束字符（不含） */
};

/* 槽号换成底色串；只接受 1~9，越界夹到边界，避免按键越界取到空色 */
QString highlightColor(int slot)
{
    const int index = qBound(1, slot, 9) - 1;
    return QString::fromLatin1(kHighlightColors[index]);
}

/* 从 firstBlock 起的连续几行是否正好是跨行词的各段：首段在首行尾部、中间整行相等、末段在末行头部 */
bool isMultilineTermAt(QTextDocument *document, int firstBlock, const QStringList &parts)
{
    const int count = parts.size();
    if (!document->findBlockByNumber(firstBlock).text().endsWith(parts.first()))
    {
        return false;
    }
    for (int index = 1; index < count - 1; ++index)
    {
        if (document->findBlockByNumber(firstBlock + index).text() != parts.at(index))
        {
            return false;
        }
    }
    return document->findBlockByNumber(firstBlock + count - 1).text().startsWith(parts.last());
}

/* 把一处跨行命中拆成每行一段：首行取尾部、中间整行、末行取头部（logview.py:559-576） */
void appendMultilineSpans(QTextDocument *document, int firstBlock, const QStringList &parts,
                          QList<HighlightSpan> *spans)
{
    const int count = parts.size();
    for (int index = 0; index < count; ++index)
    {
        const QTextBlock current = document->findBlockByNumber(firstBlock + index);
        const int lineLength = static_cast<int>(current.text().size());
        if (index == 0)
        {
            const int tailLength = static_cast<int>(parts.first().size());
            spans->append(HighlightSpan{firstBlock, lineLength - tailLength, lineLength});
        }
        else if (index == count - 1)
        {
            spans->append(
                HighlightSpan{firstBlock + index, 0, static_cast<int>(parts.last().size())});
        }
        else
        {
            spans->append(HighlightSpan{firstBlock + index, 0, lineLength});
        }
    }
}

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

/* 本组件自己的样式；theme.qss 处于冻结状态，日志区配色先写在这里，主题页落地后改读主题 token */
QString logStyleSheet()
{
    return QStringLiteral(
               "#logText { background-color: %1; color: %2; border: 1px solid #3f4448;"
               " selection-background-color: #2d6f8f; selection-color: #ffffff; }"
               "#logEmptyHint { color: #9ab2bd; }"
               "#logPausedLabel { color: #ffc06e; }"
               "#logMatchLabel, #logCountLabel { color: #9ab2bd; }"
               "#logCardTitle { font-weight: 600; }"
               "QPushButton { padding: 2px 10px; }")
        .arg(QLatin1String(kLogBackground), QLatin1String(kLogForeground));
}

/* 建一个等级复选框：全称文案（FB-047），文字用该等级默认色，只有 VERBOSE 默认不勾（FB-047） */
QCheckBox *makeLevelBox(joytool::LogLevel level, QWidget *parent)
{
    QCheckBox *box = new QCheckBox(joytool::levelLabel(level), parent);
    box->setObjectName(QStringLiteral("levelFilter%1").arg(joytool::levelLetter(level)));
    box->setStyleSheet(QStringLiteral("color: %1;").arg(joytool::levelColor(level)));
    box->setChecked(level != joytool::LogLevel::Verbose);
    return box;
}
} // namespace

/* 私有实现：控件、定时器与标签都在这里；头文件没有析构函数，所以挂到 LogView 的 parent 上自动回收 */
class LogView::Impl : public QObject
{
public:
    Impl(LogView *owner, joytool::LogBuffer *buffer);

    void buildUi();
    void buildLevelRow(QHBoxLayout *row);
    void buildSearchRow(QHBoxLayout *row);
    void buildHeader(QHBoxLayout *row);
    void buildLogArea(QVBoxLayout *layout);
    void buildFooter(QHBoxLayout *row);
    void wireSignals();

    void appendRow(const joytool::LogLine &line);
    void appendRows(const QList<joytool::LogLine> &rows);
    void scrollToBottom();
    bool isScrollAtBottom() const;
    void onScrollChanged();
    void rebuildMatchSelection(int blockIndex);
    void focusMatchBlock(int blockIndex);
    int blockOfMatchRow(int matchIndex) const;
    void refreshLabels();
    void updateMatchText();
    void updateEmptyHint();
    joytool::LogLevelFilter checkedLevelMask() const;
    void onLevelChanged();
    void onOnlyMatchChanged();
    void onPauseChanged(bool paused);

    bool eventFilter(QObject *watched, QEvent *event) override;
    void applyHighlightSlot(int slot);
    void clearHighlights();
    void rebuildHighlights();
    void extendHighlights(int fromBlock);
    void addSpanSelections(const QString &term, const QString &color, int fromBlock);
    void clearSlotSelections(int fromBlock);
    void collectSpans(const QString &term, int fromBlock, QList<HighlightSpan> *spans) const;
    QTextCursor cursorForSpan(const HighlightSpan &span) const;
    void rebuildExtraSelections();
    void reapplyDecorations();
    int lookbackBlocks() const;

    LogView *view = nullptr;               /* 发信号用的外层控件，不接管所有权 */
    joytool::LogBuffer *buffer = nullptr;  /* 日志缓冲，不接管所有权 */
    QPlainTextEdit *text = nullptr;        /* 日志正文，块数定容 */
    QLabel *hint = nullptr;                /* 空状态提示，浮在正文中间 */
    QLineEdit *search = nullptr;           /* 搜索词输入框 */
    QCheckBox *onlyMatch = nullptr;        /* 仅匹配开关 */
    QCheckBox *autoScroll = nullptr;       /* 自动跟随开关 */
    QPushButton *pause = nullptr;          /* 暂停/继续 */
    QPushButton *searchPrev = nullptr;     /* 上一处命中 */
    QPushButton *searchNext = nullptr;     /* 下一处命中 */
    QPushButton *clear = nullptr;          /* 清屏，只发信号 */
    QPushButton *save = nullptr;           /* 保存日志，只发信号 */
    QPushButton *openFile = nullptr;       /* 打开日志，只发信号 */
    QPushButton *copyPath = nullptr;       /* 复制路径，只发信号 */
    QLabel *matchLabel = nullptr;          /* 命中标签 当前/总数 */
    QLabel *droppedLabel = nullptr;        /* 淘汰计数，>0 才显示 */
    QLabel *pausedLabel = nullptr;         /* 暂停期间已攒行数 */
    QLabel *countLabel = nullptr;          /* 显示行数/总行数 */
    QTimer *tick = nullptr;                /* 上屏节拍 */
    QTimer *searchDebounce = nullptr;      /* 搜索防抖 */
    QList<QPair<QCheckBox *, joytool::LogLevel>> levelBoxes; /* 六个等级框与对应等级 */
    QMap<int, QString> highlightTerms;                       /* 槽号 1~9 → 放进去的词 */
    QMap<int, QList<QTextEdit::ExtraSelection>> slotSelections; /* 块号 → 该块上的槽位底色 */
    QList<QTextEdit::ExtraSelection> matchSelection;         /* 当前命中行的整行底色 */
    int scanFromBlock = 0;                                   /* 槽位底色已经算到第几块 */
    bool appending = false;                /* 正在程序补行，此时的滚动变化不算用户滚离 */
    bool lastAtBottom = true;              /* 上次记录的贴底状态，只在变化时发信号 */
};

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
}

/*
 * 搭整块界面。
 * 参数：无。返回：无。顺序：等级行、搜索行、标题按钮行、正文、底部计数行。
 */
void LogView::Impl::buildUi()
{
    view->setStyleSheet(logStyleSheet());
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

    QHBoxLayout *footer = new QHBoxLayout;
    buildFooter(footer);
    layout->addLayout(footer);

    wireSignals();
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
    QFont mono(QStringLiteral("Consolas"));
    mono.setPointSize(11);
    text->setFont(mono);
    text->setTabStopDistance(QFontMetricsF(mono).horizontalAdvance(QLatin1Char(' ')) * 4);
    area->addWidget(text, 0, 0);

    hint = new QLabel(QStringLiteral("尚未连接设备 · 连接后这里显示串口日志"), view);
    hint->setObjectName(QStringLiteral("logEmptyHint"));
    hint->setAttribute(Qt::WA_TransparentForMouseEvents); /* 提示浮层不能挡住滚轮与选中 */
    area->addWidget(hint, 0, 0, Qt::AlignCenter);
    layout->addLayout(area, 1);
}

/* 底部计数行：暂停攒行、淘汰计数、显示/总数（FB-060/FB-086/FB-089） */
void LogView::Impl::buildFooter(QHBoxLayout *row)
{
    pausedLabel = new QLabel(view);
    pausedLabel->setObjectName(QStringLiteral("logPausedLabel"));
    row->addWidget(pausedLabel);

    droppedLabel = new QLabel(view);
    droppedLabel->setObjectName(QStringLiteral("logDroppedLabel"));
    droppedLabel->setStyleSheet(QStringLiteral("color: %1;").arg(QLatin1String(kDroppedColor)));
    row->addWidget(droppedLabel);

    countLabel = new QLabel(QStringLiteral("显示 0 / 共 0 行"), view);
    countLabel->setObjectName(QStringLiteral("logCountLabel"));
    row->addWidget(countLabel);

    row->addStretch(1);
    pausedLabel->hide();
    droppedLabel->hide();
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
 * 颜色只由等级决定；块文本保持原文，不加前缀（见文件头「行格式」）。
 */
void LogView::Impl::appendRow(const joytool::LogLine &line)
{
    QTextCursor cursor(text->document());
    cursor.movePosition(QTextCursor::End);
    if (!text->document()->isEmpty())
    {
        cursor.insertBlock();
    }
    QTextCharFormat format;
    format.setForeground(QColor(joytool::levelColor(line.level)));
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
    selection.format.setBackground(QColor(QLatin1String(kSearchBackground)));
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

/* 刷新四个计数标签：命中、淘汰、暂停攒行、显示/总数（FB-086/FB-089） */
void LogView::Impl::refreshLabels()
{
    updateMatchText();
    if (buffer != nullptr)
    {
        view->setDroppedCount(buffer->droppedCount());
        countLabel->setText(QStringLiteral("显示 %1 / 共 %2 行")
                                .arg(buffer->visibleCount())
                                .arg(buffer->totalCount()));
        pausedLabel->setText(QStringLiteral("⏸ 正在暂停 · 已攒 %1 行").arg(buffer->pausedCount()));
        pausedLabel->setVisible(buffer->isPaused());
    }
    updateEmptyHint();
}

/* 只改命中标签文字，不动视口：每拍刷新不能把用户正在看的行拽走 */
void LogView::Impl::updateMatchText()
{
    if (buffer == nullptr)
    {
        return;
    }
    matchLabel->setText(QStringLiteral("%1/%2").arg(buffer->matchPosition()).arg(buffer->matchCount()));
}

/* 按正文是否为空显隐空状态提示（FB-063）。参数：无。返回：无。 */
void LogView::Impl::updateEmptyHint()
{
    hint->setVisible(text->document()->isEmpty());
}

/*
 * 把一条高亮词在正文里的出现区间收集出来。
 * 参数：term 是用户选中的原文（可能含换行）；fromBlock 从第几块开始找；spans 收集结果。
 * 返回：无。单行词逐块找全部出现（不重叠）；跨行词要求首行以首段结尾、中间整行相等、
 * 末行以末段开头，命中后逐行拆段（logview.py:559-576）。
 */
void LogView::Impl::collectSpans(const QString &term, int fromBlock, QList<HighlightSpan> *spans) const
{
    if (term.isEmpty())
    {
        return;
    }
    QTextDocument *document = text->document();
    const QStringList parts = term.split(QLatin1Char('\n'));
    const int blockCount = document->blockCount();
    if (parts.size() == 1)
    {
        for (int block = qMax(0, fromBlock); block < blockCount; ++block)
        {
            const QString line = document->findBlockByNumber(block).text();
            int pos = line.indexOf(term);
            const int termLength = static_cast<int>(term.size());
            while (pos >= 0)
            {
                spans->append(HighlightSpan{block, pos, pos + termLength});
                pos = line.indexOf(term, pos + termLength);
            }
        }
        return;
    }
    for (int block = qMax(0, fromBlock); block + parts.size() <= blockCount; ++block)
    {
        if (isMultilineTermAt(document, block, parts))
        {
            appendMultilineSpans(document, block, parts, spans);
            block += parts.size() - 1; /* 同一处只记一次，别让后面的块重复命中 */
        }
    }
}

/* 把「块号 + 块内起止」换成带选区的文本光标。参数：span 是一段高亮。返回：光标。 */
QTextCursor LogView::Impl::cursorForSpan(const HighlightSpan &span) const
{
    QTextCursor cursor(text->document()->findBlockByNumber(span.block));
    cursor.setPosition(cursor.position() + span.start);
    cursor.setPosition(cursor.position() + (span.end - span.start), QTextCursor::KeepAnchor);
    return cursor;
}

/*
 * 把一条高亮词在 [fromBlock, 末尾) 的所有命中段记到对应块上。
 * 参数：term 高亮词，color 槽位底色，fromBlock 起始块号。返回：无。
 */
void LogView::Impl::addSpanSelections(const QString &term, const QString &color, int fromBlock)
{
    QList<HighlightSpan> spans;
    collectSpans(term, fromBlock, &spans);
    for (const HighlightSpan &span : spans)
    {
        QTextEdit::ExtraSelection selection;
        selection.cursor = cursorForSpan(span);
        selection.format.setBackground(QColor(color));
        selection.format.setForeground(QColor(QLatin1String(kHighlightForeground)));
        slotSelections[span.block].append(selection);
    }
}

/* 丢掉 fromBlock 及之后各块已记的底色段：重算前先清旧，避免同一段叠两层。参数：fromBlock 起始块号。 */
void LogView::Impl::clearSlotSelections(int fromBlock)
{
    const QList<int> keys = slotSelections.keys();
    for (const int key : keys)
    {
        if (key >= fromBlock)
        {
            slotSelections.remove(key);
        }
    }
}

/*
 * 从 fromBlock 起重新算槽位底色。
 * 参数：fromBlock 起始块号。返回：无。
 * 新行追加时只重算尾部并回看几块，跨行词首段落在旧块里的命中也能重算出来。
 */
void LogView::Impl::extendHighlights(int fromBlock)
{
    const int begin = qMax(0, fromBlock);
    clearSlotSelections(begin);
    for (auto it = highlightTerms.constBegin(); it != highlightTerms.constEnd(); ++it)
    {
        addSpanSelections(it.value(), highlightColor(it.key()), begin);
    }
    scanFromBlock = text->document()->blockCount();
    rebuildExtraSelections();
}

/* 把槽位底色与命中行底色合成一次交给正文（后加的盖在上层）。参数：无。返回：无。 */
void LogView::Impl::rebuildExtraSelections()
{
    QList<QTextEdit::ExtraSelection> selections;
    for (const QList<QTextEdit::ExtraSelection> &bucket : slotSelections)
    {
        selections.append(bucket);
    }
    selections.append(matchSelection);
    text->setExtraSelections(selections);
}

/*
 * 重建整屏后重新铺底色。
 * 参数：无。返回：无。命中行跟着缓冲里的当前命中序号；槽位底色整屏重扫。
 */
void LogView::Impl::reapplyDecorations()
{
    const int matchIndex = buffer != nullptr ? buffer->matchPosition() - 1 : -1;
    rebuildMatchSelection(blockOfMatchRow(matchIndex));
    slotSelections.clear();
    scanFromBlock = 0;
    if (highlightTerms.isEmpty())
    {
        rebuildExtraSelections();
        return;
    }
    extendHighlights(0);
}

/* 槽位变了以后整屏重算底色。参数：无。返回：无。只有用户按键走这里，不跟每拍追加走。 */
void LogView::Impl::rebuildHighlights()
{
    slotSelections.clear();
    scanFromBlock = 0;
    extendHighlights(0);
}

/*
 * 跨行高亮词最长跨几行，追加新行时要回看这么多块。
 * 参数：无。返回：需要回看的块数（单行词返回 0）。
 */
int LogView::Impl::lookbackBlocks() const
{
    int lines = 1;
    for (const QString &term : highlightTerms)
    {
        lines = qMax(lines, term.count(QLatin1Char('\n')) + 1);
    }
    return lines - 1;
}

/*
 * 数字键 1~9：把当前选中文本放进该槽。
 * 参数：slot 是 1~9。返回：无。
 * 语义同 logview.py:807-819：有选区就入槽（同词再按取消），没选区就清掉该槽；
 * 跨行选区的段落分隔符先换成换行符再存（Windows 下 QPlainTextEdit 用 U+2029 分行）。
 */
void LogView::Impl::applyHighlightSlot(int slot)
{
    QString term = text->textCursor().selectedText();
    term.replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
    if (term.trimmed().isEmpty() || highlightTerms.value(slot) == term)
    {
        highlightTerms.remove(slot);
    }
    else
    {
        highlightTerms.insert(slot, term);
    }
    rebuildHighlights();
}

/* 数字键 0：清空全部高亮槽（FB-109）。参数：无。返回：无。 */
void LogView::Impl::clearHighlights()
{
    highlightTerms.clear();
    rebuildHighlights();
}

/*
 * 拦数字键：焦点在正文里时也要能按 1~9 / 0 设置或清除高亮槽（FB-108/FB-109）。
 * 参数：watched 是装过滤器的对象，event 是事件。返回：true 表示已消费。
 * Ctrl/Alt 组合不拦，留给系统快捷键；小键盘数字的 key() 同样是 Key_0..Key_9。
 */
bool LogView::Impl::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() != QEvent::KeyPress)
    {
        return QObject::eventFilter(watched, event);
    }
    QKeyEvent *key = static_cast<QKeyEvent *>(event);
    if (key->modifiers().testFlag(Qt::ControlModifier) || key->modifiers().testFlag(Qt::AltModifier))
    {
        return QObject::eventFilter(watched, event);
    }
    if (key->key() == Qt::Key_0)
    {
        clearHighlights();
        return true;
    }
    if (key->key() >= Qt::Key_1 && key->key() <= Qt::Key_9)
    {
        applyHighlightSlot(key->key() - Qt::Key_0);
        return true;
    }
    return QObject::eventFilter(watched, event);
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
 * 刷新淘汰计数标签。
 * 参数：dropped 累计淘汰行数。返回：无。只有真的淘汰过才显示（红色，见 buildFooter）。
 */
void LogView::setDroppedCount(int dropped)
{
    m_impl->droppedLabel->setText(QStringLiteral("已淘汰 %1 行").arg(dropped));
    m_impl->droppedLabel->setVisible(dropped > 0);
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

/* 取高亮槽副本。参数：无。返回：槽号 → 词的副本，改它不影响内部状态（FB-110）。 */
QMap<int, QString> LogView::highlightTerms() const
{
    return m_impl->highlightTerms;
}

/*
 * 构造日志视图。
 * 参数：buffer 是日志缓冲（不接管所有权，必须活得比视图久），parent 是父控件。
 * 返回：无。控件树与信号在 Impl::buildUi 里一次搭好。
 */
LogView::LogView(joytool::LogBuffer *buffer, QWidget *parent)
    : QWidget(parent)
    , m_impl(new Impl(this, buffer))
{
    setObjectName(QStringLiteral("logView"));
    m_impl->buildUi();
}
} // namespace pages
