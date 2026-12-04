#pragma once

#include <QFlags>
#include <QList>
#include <QString>

/*
 * 日志行缓冲：日志视图背后的纯数据模型。
 * 职责：存日志行、按等级与搜索词算可见集合、统计命中数、记住暂停与自动跟随状态。
 * 线程：只在界面线程里用，不自己起线程、不加锁；追加方与读取方必须是同一线程。
 * 数据流向（箭头向右表示数据传递）：
 *   串口行 ─► append ─► 待取队列 ─► takeVisibleBatch ─► 可见行 ─► 视图绘制
 *                                    └─► 增量命中数 ─► 匹配标签 当前/总数
 * 依据：serial_page.py:2882-2915（收行/工具提示）、serial_page.py:2918-2924（过滤入口）、
 *       logview.py:468-528（搬入存储、可见集合重建、命中重扫）。
 * 依赖：只用 QtCore。
 */

namespace joytool
{

/* 日志等级：V/D/I/W/E 五级 + 无标记 RAW + 工具自身提示 MON（serial_page.py:64-68） */
enum class LogLevel
{
    Verbose,
    Debug,
    Info,
    Warn,
    Error,
    Raw,
    Monitor,
};

/* 等级过滤位：一位一个等级；MON 不参与过滤，所以没有对应位（FB-081） */
enum class LogLevelFlag
{
    Verbose = 0x01,
    Debug = 0x02,
    Info = 0x04,
    Warn = 0x08,
    Error = 0x10,
    Raw = 0x20,
};
Q_DECLARE_FLAGS(LogLevelFilter, LogLevelFlag)
Q_DECLARE_OPERATORS_FOR_FLAGS(LogLevelFilter)

/* 一行日志：level 决定颜色与过滤，text 是原始行文本（不含行尾换行） */
struct LogLine
{
    LogLevel level = LogLevel::Raw;
    QString text;
};

/* 从行首标记解析等级，识别不出归 RAW（serial_page.py:316-327） */
LogLevel parseLogLevel(const QString &line);
/* 等级字母：V/D/I/W/E/RAW/MON，写日志文件与调试用 */
QString levelLetter(LogLevel level);
/* 等级全称：VERBOSE/DEBUG/INFO/WARN/ERROR/RAW/MON，复选框文案用 */
QString levelLabel(LogLevel level);
/* 等级默认文字色（serial_page.py:69-77） */
QString levelColor(LogLevel level);

class LogBuffer
{
public:
    /* 每批默认最多取出的行数（接口约定值，与源码每帧上限的差异见 .cpp 说明） */
    static constexpr int kBatchLines = 200;

    LogBuffer();

    /* 行存储上限，0 表示不限（源码日志视图本身不淘汰，FB-089） */
    void setCapacity(int maxLines);
    int capacity() const;

    /* 追加一行；暂停期间进暂停缓冲（FB-060） */
    void append(LogLevel level, const QString &text);
    /* 追加一批行，规则与 append 相同 */
    void appendBatch(const QList<LogLine> &lines);
    /* 批量入队入口（FB-079）：逐条走 append，结果与连续调用 append 完全一致（含暂停缓冲、
       命中统计与容量淘汰）。供「打开日志文件」这类整批灌入用。 */
    void appendMany(const QList<LogLine> &lines);

    /* 取一批待取行落存储，返回其中可见的行，按到达顺序 */
    QList<LogLine> takeVisibleBatch(int maxLines = kBatchLines);

    /* 等级过滤位（FB-055/FB-081） */
    void setLevelFilter(LogLevelFilter filter);
    LogLevelFilter levelFilter() const;

    /* 搜索词与「仅匹配」开关（FB-056/FB-082/FB-083） */
    void setSearch(const QString &term, bool filterMode = false);
    QString searchTerm() const;
    bool isOnlyMatch() const;
    int matchCount() const;
    /* 当前命中序号，1 起；还没跳过时为 0（FB-086） */
    int matchPosition() const;
    /* 上/下一处命中，负数后退，环绕；无命中返回 false（FB-085） */
    bool searchNext(int direction);

    /* 全量行号 rowIndex 上的行当前是否参与绘制；越界返回 false。
     * 视图重建整屏时逐行判断用，避免界面层自己复算一份过滤规则。 */
    bool isRowVisibleAt(int rowIndex) const;
    /* 可见序号（0 起）→ 全量行号；越界返回 -1 */
    int visibleRowAt(int visibleIndex) const;
    /* 命中序号（0 起）→ 全量行号；越界返回 -1（FB-085/FB-086 定位用） */
    int matchRowAt(int matchIndex) const;

    /* 暂停开关：暂停期间攒着，恢复时按到达顺序补入（FB-060） */
    void setPaused(bool paused);
    bool isPaused() const;
    int pausedCount() const;

    /* 自动跟随开关：打开即贴底（FB-061/FB-087） */
    void setAutoScroll(bool on);
    bool isAutoScrollOn() const;
    /* 是否贴在最新一行，无可见行时视为在底部（FB-090） */
    bool isAtBottom() const;
    void jumpToBottom();
    void jumpToTop();

    /* 全部行数，含被过滤隐藏的行（FB-089） */
    int totalCount() const;
    /* 当前可见行数（FB-089） */
    int visibleCount() const;
    int pendingCount() const;
    /* 因容量上限被淘汰的行数 */
    int droppedCount() const;
    /* 最近一次 append 的单调毫秒时刻（与 std::chrono::steady_clock 同时基，可直接与当前时刻相减）；
       还没追加过任何行时为 0。空闲提示按「任何行到达」计时用，不看这行最终可不可见（FB-051/FB-066）。 */
    qint64 lastArrivalMs() const;

    /* 取第 index 行（0 起，全量口径），越界返回空行 */
    LogLine lineAt(int index) const;

    /* 清空全部行、暂停缓冲、命中与计数（FB-059） */
    void clear();

private:
    /* 落存储一行并判可见，返回该行是否可见 */
    bool storeRow(const LogLine &line);
    /* 从待取队列搬 count 行落存储，可见的追加到 visibleRowsOut */
    void consumePending(int count, QList<LogLine> *visibleRowsOut);
    /* 判一行是否该显示：MON 恒显示，其余看等级位与搜索词 */
    bool isRowVisible(LogLevel level, const QString &text) const;
    /* 增量路径记命中：MON 行不计入（FB-082 标注的差异） */
    void countIncrementalMatch(const LogLine &line);
    /* 按当前等级位与搜索词重建可见集合 */
    void rebuildVisible();
    /* 全量重扫命中，MON 行会被计入（FB-082 标注的差异） */
    void rebuildMatches();
    /* 超容量时删最旧行直到不超 */
    void trimToCapacity();
    /* 删掉最旧一行并同步可见集合、命中与计数 */
    void dropOldest();
    /* 搜索词非空时返回真，表示要做小写比较 */
    bool hasSearchTerm() const;

    QList<LogLine> rows;        /* 已落存储的全部日志行 */
    QList<int> visibleRows;     /* rows 里可见行的下标，升序 */
    QList<LogLine> pendingRows; /* 已追加、还没被 takeVisibleBatch 取走的行 */
    QList<LogLine> pausedRows;  /* 暂停期间攒下的行 */
    QList<int> matches;         /* 命中行在 visibleRows 里的下标 */
    QString termText;           /* 用户输入的搜索词，原样保留 */
    QString termLower;          /* 小写后的搜索词，比较用 */
    LogLevelFilter filterFlags; /* 等级过滤位 */
    int matchIndex = -1;        /* 当前命中在 matches 里的下标，-1 表示没跳过 */
    int capacityRows = 0;       /* 行存储上限，0 表示不限 */
    int droppedRows = 0;        /* 被容量上限淘汰的行数 */
    qint64 arrivalAtMs = 0;     /* 最近一次 append 的单调毫秒时刻，0 表示还没有行 */
    bool paused = false;        /* 是否处于暂停状态 */
    bool autoScroll = true;     /* 是否自动跟随到最新行 */
    bool atBottom = true;       /* 当前是否贴在最新行 */
    bool onlyMatch = false;     /* 是否只显示命中搜索词的行 */
};

} // namespace joytool
