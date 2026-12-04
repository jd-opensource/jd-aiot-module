#include "model/log_buffer.h"

#include <QRegularExpression>
#include <algorithm>
#include <chrono>

namespace
{
/* 单调毫秒时刻：lastArrivalMs() 与之同时基，调用方可直接用当前时刻相减算「多久没来行」 */
qint64 monotonicNowMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}
} // namespace

namespace
{
/* 一条等级的固定文案：字母、全称、默认色，取自 serial_page.py:64-77 */
struct LevelStyle
{
    joytool::LogLevel level; /* 该条对应的等级 */
    QLatin1String letter;    /* 单字母，写日志文件与过滤用 */
    QLatin1String label;     /* 复选框显示的全称 */
    QLatin1String color;     /* 默认文字色，深底护眼配色 */
};

/* 七条等级文案，顺序与枚举一致，最后一条是工具提示 MON */
const LevelStyle kLevelStyles[] = {
    {joytool::LogLevel::Verbose, QLatin1String("V"), QLatin1String("VERBOSE"), QLatin1String("#b5bcc2")},
    {joytool::LogLevel::Debug, QLatin1String("D"), QLatin1String("DEBUG"), QLatin1String("#9cc9ff")},
    {joytool::LogLevel::Info, QLatin1String("I"), QLatin1String("INFO"), QLatin1String("#8ae68a")},
    {joytool::LogLevel::Warn, QLatin1String("W"), QLatin1String("WARN"), QLatin1String("#ffc06e")},
    {joytool::LogLevel::Error, QLatin1String("E"), QLatin1String("ERROR"), QLatin1String("#ff8585")},
    {joytool::LogLevel::Raw, QLatin1String("RAW"), QLatin1String("RAW"), QLatin1String("#ededed")},
    {joytool::LogLevel::Monitor, QLatin1String("MON"), QLatin1String("MON"), QLatin1String("#f6e27a")},
};

/* 按等级取固定文案；没匹配到（枚举被扩展）时按 RAW 处理，避免越界 */
const LevelStyle &styleOf(joytool::LogLevel level)
{
    for (const LevelStyle &style : kLevelStyles)
    {
        if (style.level == level)
        {
            return style;
        }
    }
    return kLevelStyles[5];
}

/* 等级换成过滤位；MON 不参与过滤，返回空位 */
joytool::LogLevelFlag flagOf(joytool::LogLevel level)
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

/* 单字母换等级；空串或未知字母返回 RAW，与 parse_level 的兜底一致 */
joytool::LogLevel levelFromLetter(const QString &letter)
{
    if (letter == QStringLiteral("V"))
    {
        return joytool::LogLevel::Verbose;
    }
    if (letter == QStringLiteral("D"))
    {
        return joytool::LogLevel::Debug;
    }
    if (letter == QStringLiteral("I"))
    {
        return joytool::LogLevel::Info;
    }
    if (letter == QStringLiteral("W"))
    {
        return joytool::LogLevel::Warn;
    }
    if (letter == QStringLiteral("E"))
    {
        return joytool::LogLevel::Error;
    }
    return joytool::LogLevel::Raw;
}

/* 用一条行首正则抓等级字母，抓不到返回空串 */
QString matchLetter(const QRegularExpression &pattern, const QString &line)
{
    const QRegularExpressionMatch match = pattern.match(line);
    if (!match.hasMatch())
    {
        return QString();
    }
    return match.captured(1);
}
} // namespace

namespace joytool
{

/*
 * 从行首标记解析等级。
 * 参数：line 是原始日志行（不含行尾换行）。
 * 返回：解析出的等级；三种标记都没命中时返回 RAW。
 * 三种标记见 serial_page.py:256-259：旧 joyinside、新 joyinside、ESP_LOG。
 */
LogLevel parseLogLevel(const QString &line)
{
    static const QRegularExpression joyOld(QStringLiteral("^\\[([VDIWE])\\]\\["));
    static const QRegularExpression joyNew(QStringLiteral("^([VDIWE]) \\["));
    static const QRegularExpression espLog(QStringLiteral("^([VDIWE]) \\(\\d+\\)"));
    QString letter = matchLetter(joyOld, line);
    if (letter.isEmpty())
    {
        letter = matchLetter(joyNew, line);
    }
    if (letter.isEmpty())
    {
        letter = matchLetter(espLog, line);
    }
    return levelFromLetter(letter);
}

/*
 * 取等级字母。
 * 参数：level 是要转换的等级。
 * 返回：V/D/I/W/E/RAW/MON 之一。
 */
QString levelLetter(LogLevel level)
{
    return QString(styleOf(level).letter);
}

/*
 * 取等级全称。
 * 参数：level 是要转换的等级。
 * 返回：VERBOSE/DEBUG/INFO/WARN/ERROR/RAW/MON 之一。
 */
QString levelLabel(LogLevel level)
{
    return QString(styleOf(level).label);
}

/*
 * 取等级默认文字色。
 * 参数：level 是要取色的等级。
 * 返回：#RRGGBB 形式的颜色串，与主题无关，可被上层覆盖。
 */
QString levelColor(LogLevel level)
{
    return QString(styleOf(level).color);
}

/*
 * 构造缓冲。
 * 参数：无。
 * 返回：无。等级位初值按 FB-047：只关 VERBOSE，其余五项打开。
 */
LogBuffer::LogBuffer()
    : filterFlags(LogLevelFlag::Debug | LogLevelFlag::Info | LogLevelFlag::Warn
                  | LogLevelFlag::Error | LogLevelFlag::Raw)
{
}

/*
 * 设置行存储上限。
 * 参数：maxLines 上限行数，0 表示不限；小于 0 按 0 处理。
 * 返回：无。设小后会立刻淘汰最旧的行。
 */
void LogBuffer::setCapacity(int maxLines)
{
    capacityRows = qMax(0, maxLines);
    trimToCapacity();
}

/*
 * 读行存储上限。
 * 参数：无。
 * 返回：上限行数，0 表示不限。
 */
int LogBuffer::capacity() const
{
    return capacityRows;
}

/*
 * 追加一行。
 * 参数：level 是该行等级；text 是该行文本，不含行尾换行。
 * 返回：无。暂停期间放进暂停缓冲，恢复时才补入（FB-060）；两种去向都算「有行到达」，
 *       都要刷新到达时刻，否则长时间只收被过滤/暂停的行会被误判成空闲（FB-051）。
 */
void LogBuffer::append(LogLevel level, const QString &text)
{
    arrivalAtMs = monotonicNowMs();
    LogLine line;
    line.level = level;
    line.text = text;
    if (paused)
    {
        pausedRows.append(line);
        return;
    }
    pendingRows.append(line);
}

/*
 * 批量追加。
 * 参数：lines 是要追加的行，按给定顺序。
 * 返回：无。每行规则与 append 相同。
 */
void LogBuffer::appendBatch(const QList<LogLine> &lines)
{
    for (const LogLine &line : lines)
    {
        append(line.level, line.text);
    }
}

/*
 * 批量入队。
 * 参数：lines 是要追加的行，按给定顺序。
 * 返回：无。逐条走 append，所以暂停缓冲、命中统计与容量淘汰的结果与连续 append 一致（FB-079）。
 */
void LogBuffer::appendMany(const QList<LogLine> &lines)
{
    appendBatch(lines);
}

/*
 * 取一批待取行落存储。
 * 参数：maxLines 本批最多消费的待取行数，默认 kBatchLines。
 *       任务书约定每批 200 行；Python 第一代实际每帧上限是 serial_page.py:49 的 2000
 *       与 logview.py:30 的 4000，两处不同，所以这里让调用方用自己的值，200 只作兜底。
 * 返回：本批里变得可见的行，按到达顺序；被等级或搜索过滤掉的行不出现在结果里。
 */
QList<LogLine> LogBuffer::takeVisibleBatch(int maxLines)
{
    QList<LogLine> visible;
    if (maxLines <= 0 || pendingRows.isEmpty())
    {
        return visible;
    }
    consumePending(qMin(pendingRows.size(), maxLines), &visible);
    if (autoScroll)
    {
        atBottom = true;
    }
    return visible;
}

/*
 * 设置等级过滤位。
 * 参数：filter 是要显示的等级位集合；MON 不在位集合里也始终显示。
 * 返回：无。等级位变了才重建可见集合，但每次都重扫命中（FB-084）。
 */
void LogBuffer::setLevelFilter(LogLevelFilter filter)
{
    const bool rebuild = filter != filterFlags;
    const bool wasAtBottom = rebuild && autoScroll && atBottom;
    filterFlags = filter;
    if (rebuild)
    {
        rebuildVisible();
    }
    rebuildMatches();
    if (wasAtBottom)
    {
        atBottom = true;
    }
}

/*
 * 读等级过滤位。
 * 参数：无。
 * 返回：当前位集合。
 */
LogLevelFilter LogBuffer::levelFilter() const
{
    return filterFlags;
}

/*
 * 设置搜索词与「仅匹配」开关。
 * 参数：term 是用户输入的搜索词，大小写不敏感；filterMode 为真时只显示命中行。
 * 返回：无。命中断言：只匹配开且词非空才算过滤，否则只统计不隐藏（FB-082/FB-083）。
 */
void LogBuffer::setSearch(const QString &term, bool filterMode)
{
    const QString lower = term.toLower();
    const bool nextOnlyMatch = filterMode && !term.isEmpty();
    const QString oldFilterTerm = onlyMatch ? termLower : QString();
    const QString newFilterTerm = nextOnlyMatch ? lower : QString();
    const bool rebuild = newFilterTerm != oldFilterTerm;
    const bool wasAtBottom = rebuild && autoScroll && atBottom;
    termText = term;
    termLower = lower;
    onlyMatch = nextOnlyMatch;
    if (rebuild)
    {
        rebuildVisible();
    }
    rebuildMatches();
    if (wasAtBottom)
    {
        atBottom = true;
    }
}

/*
 * 读搜索词。
 * 参数：无。
 * 返回：用户输入的原样搜索词。
 */
QString LogBuffer::searchTerm() const
{
    return termText;
}

/*
 * 读「仅匹配」状态。
 * 参数：无。
 * 返回：true 表示只显示命中行。
 */
bool LogBuffer::isOnlyMatch() const
{
    return onlyMatch;
}

/*
 * 读命中总数。
 * 参数：无。
 * 返回：当前命中行数；没搜索词时为 0。
 */
int LogBuffer::matchCount() const
{
    return matches.size();
}

/*
 * 读当前命中序号。
 * 参数：无。
 * 返回：1 起的序号；还没跳过时为 0（FB-086）。
 */
int LogBuffer::matchPosition() const
{
    if (matchIndex < 0)
    {
        return 0;
    }
    return matchIndex + 1;
}

/*
 * 跳到上/下一处命中。
 * 参数：direction 正数前进、负数后退，按命中总数环绕（FB-085）。
 * 返回：true 表示有命中并已移动；false 表示没有命中，序号保持 0。
 */
bool LogBuffer::searchNext(int direction)
{
    if (matches.isEmpty())
    {
        matchIndex = -1;
        return false;
    }
    const int count = matches.size();
    int next = (matchIndex + direction) % count;
    if (next < 0)
    {
        next += count; /* Python 取模结果非负，这里补成同样的环绕 */
    }
    matchIndex = next;
    atBottom = false; /* 跳到命中处就不再贴底 */
    return true;
}

/*
 * 判断某一全量行号上的行现在是否可见。
 * 参数：rowIndex 是 0 起的全量行号。
 * 返回：true 表示该行参与绘制；越界或不存在返回 false。
 * visibleRows 升序保存可见行号，所以用二分查找，不做逐行扫描。
 */
bool LogBuffer::isRowVisibleAt(int rowIndex) const
{
    if (rowIndex < 0 || rowIndex >= rows.size())
    {
        return false;
    }
    const auto found = std::lower_bound(visibleRows.cbegin(), visibleRows.cend(), rowIndex);
    return found != visibleRows.cend() && *found == rowIndex;
}

/*
 * 可见序号换算成全量行号。
 * 参数：visibleIndex 是 0 起的可见序号。
 * 返回：全量行号；越界返回 -1。
 */
int LogBuffer::visibleRowAt(int visibleIndex) const
{
    if (visibleIndex < 0 || visibleIndex >= visibleRows.size())
    {
        return -1;
    }
    return visibleRows.at(visibleIndex);
}

/*
 * 命中序号换算成全量行号。
 * 参数：matchIndex 是 0 起的命中序号。
 * 返回：命中所在的全量行号；越界（含内部下标失配）返回 -1。
 * matches 里存的是可见序号，先换回可见行号再换全量行号，界面据此定位到具体块。
 */
int LogBuffer::matchRowAt(int matchIndex) const
{
    if (matchIndex < 0 || matchIndex >= matches.size())
    {
        return -1;
    }
    const int visibleIndex = matches.at(matchIndex);
    if (visibleIndex < 0 || visibleIndex >= visibleRows.size())
    {
        return -1;
    }
    return visibleRows.at(visibleIndex);
}

/*
 * 设置暂停。
 * 参数：value 为真表示暂停，为假表示恢复。
 * 返回：无。恢复时把暂停期间攒下的行按到达顺序补进待取队列（FB-060）。
 */
void LogBuffer::setPaused(bool value)
{
    if (paused == value)
    {
        return;
    }
    paused = value;
    if (paused || pausedRows.isEmpty())
    {
        return;
    }
    pendingRows.append(pausedRows);
    pausedRows.clear();
}

/*
 * 读暂停状态。
 * 参数：无。
 * 返回：true 表示正在暂停。
 */
bool LogBuffer::isPaused() const
{
    return paused;
}

/*
 * 读暂停缓冲行数。
 * 参数：无。
 * 返回：暂停期间攒下、还没补入的行数。
 */
int LogBuffer::pausedCount() const
{
    return pausedRows.size();
}

/*
 * 设置自动跟随。
 * 参数：on 为真表示打开并立即贴底，为假表示停在当前位置（FB-087）。
 * 返回：无。
 */
void LogBuffer::setAutoScroll(bool on)
{
    autoScroll = on;
    if (on)
    {
        atBottom = true;
    }
}

/*
 * 读自动跟随状态。
 * 参数：无。
 * 返回：true 表示打开。
 */
bool LogBuffer::isAutoScrollOn() const
{
    return autoScroll;
}

/*
 * 判断是否贴在最新行。
 * 参数：无。
 * 返回：无可见行时返回 true，否则返回记录的位置状态（FB-090）。
 */
bool LogBuffer::isAtBottom() const
{
    if (visibleRows.isEmpty())
    {
        return true;
    }
    return atBottom;
}

/*
 * 跳到最新一行。
 * 参数：无。
 * 返回：无。
 */
void LogBuffer::jumpToBottom()
{
    atBottom = true;
}

/*
 * 跳到最旧一行。
 * 参数：无。
 * 返回：无。
 */
void LogBuffer::jumpToTop()
{
    atBottom = false;
}

/*
 * 读全部行数。
 * 参数：无。
 * 返回：已落存储的行数，含被过滤隐藏的行（FB-089）。
 */
int LogBuffer::totalCount() const
{
    return rows.size();
}

/*
 * 读可见行数。
 * 参数：无。
 * 返回：参与绘制与搜索的行数（FB-089）。
 */
int LogBuffer::visibleCount() const
{
    return visibleRows.size();
}

/*
 * 读待取行数。
 * 参数：无。
 * 返回：已追加、还没被 takeVisibleBatch 取走的行数。
 */
int LogBuffer::pendingCount() const
{
    return pendingRows.size();
}

/*
 * 读淘汰行数。
 * 参数：无。
 * 返回：因容量上限被删掉的行数累计。
 */
int LogBuffer::droppedCount() const
{
    return droppedRows;
}

/*
 * 读最近一次行到达的单调毫秒时刻。
 * 参数：无。
 * 返回：与 std::chrono::steady_clock 同时基的毫秒数；还没追加过任何行时返回 0。
 * 统计口径是「任何一行到达」，与它是否可见、是否还在暂停缓冲里无关（FB-051/FB-066）。
 */
qint64 LogBuffer::lastArrivalMs() const
{
    return arrivalAtMs;
}

/*
 * 取指定行。
 * 参数：index 是 0 起的全量行号。
 * 返回：该行内容；越界时返回默认空行，不抛异常。
 */
LogLine LogBuffer::lineAt(int index) const
{
    if (index < 0 || index >= rows.size())
    {
        return LogLine();
    }
    return rows.at(index);
}

/*
 * 清空缓冲。
 * 参数：无。
 * 返回：无。行、待取、暂停、命中与淘汰计数一并清零；暂停与等级位等设置保留（FB-059）。
 */
void LogBuffer::clear()
{
    rows.clear();
    visibleRows.clear();
    pendingRows.clear();
    pausedRows.clear();
    matches.clear();
    matchIndex = -1;
    droppedRows = 0;
    atBottom = true;
}

/*
 * 落存储一行并判可见。
 * 参数：line 是要落存储的行。
 * 返回：true 表示该行进入可见集合。
 */
bool LogBuffer::storeRow(const LogLine &line)
{
    rows.append(line);
    const bool visible = isRowVisible(line.level, line.text);
    if (visible)
    {
        visibleRows.append(rows.size() - 1);
        countIncrementalMatch(line);
    }
    trimToCapacity();
    return visible;
}

/*
 * 从待取队列搬行落存储。
 * 参数：count 要搬的行数，调用方需保证不超过待取行数；visibleRowsOut 收集可见行。
 * 返回：无。
 */
void LogBuffer::consumePending(int count, QList<LogLine> *visibleRowsOut)
{
    for (int index = 0; index < count; ++index)
    {
        const LogLine line = pendingRows.at(index);
        if (storeRow(line))
        {
            visibleRowsOut->append(line);
        }
    }
    pendingRows.remove(0, count);
}

/*
 * 判一行是否该显示。
 * 参数：level 是该行等级；text 是该行文本，用于搜索词比较。
 * 返回：true 表示显示。MON 恒显示；其余先看等级位，再看搜索过滤（FB-081/FB-083）。
 */
bool LogBuffer::isRowVisible(LogLevel level, const QString &text) const
{
    if (level == LogLevel::Monitor)
    {
        return true;
    }
    if (!filterFlags.testFlag(flagOf(level)))
    {
        return false;
    }
    if (!onlyMatch || !hasSearchTerm())
    {
        return true;
    }
    return text.toLower().contains(termLower);
}

/*
 * 增量路径记命中。
 * 参数：line 是刚变可见的行。
 * 返回：无。MON 行直接跳过不计入——原实现 _consume_pending 先 continue；
 *       而全量重扫 rebuildMatches 会计入 MON，两条路径命中数会不同（FB-082 已标注）。
 */
void LogBuffer::countIncrementalMatch(const LogLine &line)
{
    if (line.level == LogLevel::Monitor || !hasSearchTerm())
    {
        return;
    }
    if (line.text.toLower().contains(termLower))
    {
        matches.append(visibleRows.size() - 1);
    }
}

/*
 * 重建可见集合。
 * 参数：无。
 * 返回：无。重建后视口回顶部，由调用方按需恢复贴底（FB-084）。
 */
void LogBuffer::rebuildVisible()
{
    visibleRows.clear();
    for (int index = 0; index < rows.size(); ++index)
    {
        const LogLine &line = rows.at(index);
        if (isRowVisible(line.level, line.text))
        {
            visibleRows.append(index);
        }
    }
    atBottom = false;
}

/*
 * 全量重扫命中。
 * 参数：无。
 * 返回：无。命中行在可见集合里的下标重新收集，当前序号复位（FB-086）。
 */
void LogBuffer::rebuildMatches()
{
    matches.clear();
    matchIndex = -1;
    if (!hasSearchTerm())
    {
        return;
    }
    for (int index = 0; index < visibleRows.size(); ++index)
    {
        if (rows.at(visibleRows.at(index)).text.toLower().contains(termLower))
        {
            matches.append(index);
        }
    }
}

/*
 * 超容量时删最旧行。
 * 参数：无。
 * 返回：无。
 */
void LogBuffer::trimToCapacity()
{
    while (capacityRows > 0 && rows.size() > capacityRows)
    {
        dropOldest();
    }
}

/*
 * 删掉最旧一行并同步索引。
 * 参数：无。
 * 返回：无。可见集合与命中下标整体前移一位，被删行对应的命中一并去掉。
 */
void LogBuffer::dropOldest()
{
    if (rows.isEmpty())
    {
        return;
    }
    rows.removeFirst();
    droppedRows += 1;
    if (!visibleRows.isEmpty() && visibleRows.first() == 0)
    {
        visibleRows.removeFirst();
    }
    for (int &rowIndex : visibleRows)
    {
        rowIndex -= 1;
    }
    for (int &matchRow : matches)
    {
        matchRow -= 1;
    }
    while (!matches.isEmpty() && matches.first() < 0)
    {
        matches.removeFirst();
    }
    if (matchIndex >= matches.size())
    {
        matchIndex = matches.isEmpty() ? -1 : matches.size() - 1;
    }
}

/*
 * 判断有没有搜索词。
 * 参数：无。
 * 返回：搜索词非空返回 true，表示要做小写比较与命中统计。
 */
bool LogBuffer::hasSearchTerm() const
{
    return !termLower.isEmpty();
}

} // namespace joytool
