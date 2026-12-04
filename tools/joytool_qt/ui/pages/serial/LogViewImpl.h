#pragma once

#include <QCheckBox>
#include <QElapsedTimer>
#include <QFont>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QMap>
#include <QPair>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QStringList>
#include <QTextCursor>
#include <QTextEdit>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

#include "pages/serial/LogView.h"

/*
 * LogView 的私有实现（只给本模块四个 .cpp 用，不对外发布）。
 * 为什么单独一个头：实现按职责拆成
 *   LogView.cpp            正文渲染、过滤/搜索/暂停/跟随、与缓冲交互（入口 refresh/rebuild）
 *   LogViewHighlights.cpp  数字键高亮槽（0~9）、九色、跨行、反色、ExtraSelections 管理
 *   LogViewStatusBar.cpp   四段状态栏、30 秒空闲提示、计数/淘汰/暂停标签、主题取色与重刷
 * 三个 .cpp 都要定义 Impl 的成员，类定义只能放一处，否则拆不开。
 * 线程：只在界面线程用。
 */
namespace pages
{
/* 一条高亮词在正文里的一段：块号 + 块内起止字符（LogViewHighlights.cpp 用） */
struct LogHighlightSpan
{
    int block = 0; /* 正文块号 */
    int start = 0; /* 块内起始字符 */
    int end = 0;   /* 块内结束字符（不含） */
};

class LogView::Impl : public QObject
{
public:
    Impl(LogView *owner, joytool::LogBuffer *buffer);

    void buildUi();
    void buildLevelRow(QHBoxLayout *row);
    void buildSearchRow(QHBoxLayout *row);
    void buildHeader(QHBoxLayout *row);
    void buildLogArea(QVBoxLayout *layout);
    void buildStatusBar(QVBoxLayout *layout);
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
    void updateCountText();
    void updatePausedText();
    void updateDroppedText();
    void updateEmptyHint();
    void updateIdleNotice();
    void applyConnectionStatus();
    void applyLogFileInfo();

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
    void collectSpans(const QString &term, int fromBlock, QList<LogHighlightSpan> *spans) const;
    QTextCursor cursorForSpan(const LogHighlightSpan &span) const;
    void rebuildExtraSelections();
    void reapplyDecorations();
    int lookbackBlocks() const;
    QString highlightColorOf(int slot) const;

    void applyTheme();
    void applyFonts();
    int computeRowHeight() const;
    QString levelColorOf(joytool::LogLevel level) const;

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
    QWidget *statusBar = nullptr;          /* 四段状态栏容器 */
    QLabel *connLabel = nullptr;           /* 第一段：连接态文本 */
    QLabel *countLabel = nullptr;          /* 第二段：显示/总行数 */
    QLabel *fileLabel = nullptr;           /* 第三段：日志文件与大小 */
    QLabel *pausedLabel = nullptr;         /* 第四段：暂停状态 */
    QLabel *idleLabel = nullptr;           /* 空闲提示：已连接但久无输出 */
    QLabel *droppedLabel = nullptr;        /* 淘汰计数，>0 才显示 */
    QTimer *tick = nullptr;                /* 上屏节拍 */
    QTimer *searchDebounce = nullptr;      /* 搜索防抖 */
    QList<QPair<QCheckBox *, joytool::LogLevel>> levelBoxes; /* 六个等级框与对应等级 */
    QMap<int, QString> highlightTerms;                       /* 槽号 1~9 → 放进去的词 */
    QMap<int, QList<QTextEdit::ExtraSelection>> slotSelections; /* 块号 → 该块上的槽位底色 */
    QList<QTextEdit::ExtraSelection> matchSelection;         /* 当前命中行的整行底色 */
    QFont monoFont;                        /* 正文等宽字体，行高与制表符都按它算 */
    QElapsedTimer activityClock;           /* 最近一次新行的时间，空闲提示用 */
    QString connectionText;                /* 连接态文案，DebugPanel 灌入 */
    QString logFilePath;                   /* 当前日志文件路径，空表示没在记录 */
    qint64 logFileBytes = 0;               /* 当前日志文件字节数 */
    int rowHeight = 0;                     /* 每行像素高度：18 与字体行距取大（FB-115） */
    int idleTimeoutSeconds = 30;           /* 空闲提示阈值，默认 30 秒（serial_page.py:60） */
    int scanFromBlock = 0;                 /* 槽位底色已经算到第几块 */
    bool connected = false;                /* 串口当前是否真的打开，空闲提示只在已连接时出现 */
    bool idleShown = false;                /* 上一拍空闲提示是否已经在显示 */
    bool appending = false;                /* 正在程序补行，此时的滚动变化不算用户滚离 */
    bool lastAtBottom = true;              /* 上次记录的贴底状态，只在变化时发信号 */
};
} // namespace pages
