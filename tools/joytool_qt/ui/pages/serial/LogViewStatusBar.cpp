#include <QFileInfo>
#include <QFontMetricsF>
#include <QHBoxLayout>
#include <QLabel>
#include <QString>
#include <QVBoxLayout>
#include <QWidget>
#include <QtMath>
#include <chrono>

#include "pages/serial/LogView.h"
#include "pages/serial/LogViewImpl.h"
#include "widgets/theme.h"

/*
 * 日志视图的四段状态栏与主题取色。
 * 职责：连接态 / 行数 / 日志文件大小 / 暂停状态四段并排（FB-050），已连接久无输出时给空闲提示
 *       （FB-051/FB-066），并按主题 token 生成样式、随 Theme::changed 重刷（含浅色等级色）。
 * 数据流（箭头向右是数据方向）：
 *   DebugPanel ─► setConnectionStatus/setLogFileInfo ─► 标签
 *   LogBuffer ─► refreshLabels ─► 计数/暂停/淘汰标签 + 空闲判定
 *   Theme::changed ─► applyTheme ─► 样式 + 字体 + 等级色 + 整屏重画
 * 依据：serial_page.py:59-60（0.5s 状态刷新与四段拼接）、3022-3036（四段文案）、2863-2866（空闲提示）、
 *       logview.py:32/56/415（行高 18px、可视行数至少 1 行）。
 */
namespace pages
{
namespace
{
/* 最小行高：logview.py:32 ROW_HEIGHT=18，字体行距更大时取字体行距（FB-115） */
const int kMinRowHeight = 18;

/* 单调毫秒时刻：与 LogBuffer::lastArrivalMs() 同一时基（std::chrono::steady_clock），可直接相减 */
qint64 steadyNowMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

/* 状态栏配色全部走主题 token，避免内联字面量压过 theme.qss（theme-audit 条目 1-11、14、16） */
QString statusStyleSheet()
{
    using widgets::theme::getColor;
    return QStringLiteral(
               "#logText { background-color: %1; color: %2; border: 1px solid %3;"
               " selection-background-color: %4; selection-color: %5; }"
               "#logEmptyHint, #logMatchLabel, #logCountLabel, #logConnectionLabel, #logFileLabel {"
               " color: %6; }"
               "#logPausedLabel, #logIdleLabel { color: %7; }"
               "#logDroppedLabel { color: %8; }"
               "#logCardTitle { font-weight: 600; }"
               "QPushButton { padding: 2px 10px; }")
        .arg(getColor(QStringLiteral("terminal_bg")), getColor(QStringLiteral("text")),
             getColor(QStringLiteral("border_soft")), getColor(QStringLiteral("select")),
             getColor(QStringLiteral("accent_fg")), getColor(QStringLiteral("muted")),
             getColor(QStringLiteral("warn")), getColor(QStringLiteral("danger")));
}

/* 造一个状态段标签：统一 muted 色、不抢正文的视觉重量 */
QLabel *makeStatusLabel(const QString &objectName, QWidget *parent)
{
    QLabel *label = new QLabel(parent);
    label->setObjectName(objectName);
    return label;
}
} // namespace

/*
 * 取某个等级在当前主题下的文字色。
 * 参数：level 是日志等级。返回：#RRGGBB。MON 用工具提示色（theme.py 的 monColor）。
 */
QString LogView::Impl::levelColorOf(joytool::LogLevel level) const
{
    if (level == joytool::LogLevel::Monitor)
    {
        return widgets::theme::monColor();
    }
    return widgets::theme::levelColor(joytool::levelLetter(level));
}

/* 行高：18px 与字体行距取较大值（logview.py:32/56，FB-115）。参数：无。返回：像素高度。 */
int LogView::Impl::computeRowHeight() const
{
    return qMax(kMinRowHeight, qCeil(QFontMetricsF(monoFont).height()));
}

/* 重设正文等宽字体与行高；主题换字体族时也要重算。参数：无。返回：无。 */
void LogView::Impl::applyFonts()
{
    monoFont = widgets::theme::monoFont(widgets::theme::FS_BASE + 1); /* 11pt，对齐 Python F_LOG */
    if (text != nullptr)
    {
        text->setFont(monoFont);
        text->setTabStopDistance(QFontMetricsF(monoFont).horizontalAdvance(QLatin1Char(' ')) * 4);
    }
    rowHeight = computeRowHeight();
}

/*
 * 四段状态栏：连接态 / 显示·总行数 / 日志文件大小 / 暂停状态，右边再放空闲提示与淘汰计数。
 * 参数：layout 是日志视图的竖排布局。返回：无。
 */
void LogView::Impl::buildStatusBar(QVBoxLayout *layout)
{
    statusBar = new QWidget(view);
    statusBar->setObjectName(QStringLiteral("logStatusBar"));
    QHBoxLayout *row = new QHBoxLayout(statusBar);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(16);

    connLabel = makeStatusLabel(QStringLiteral("logConnectionLabel"), statusBar);
    connLabel->setText(QStringLiteral("未连接"));
    row->addWidget(connLabel);

    countLabel = makeStatusLabel(QStringLiteral("logCountLabel"), statusBar);
    countLabel->setText(QStringLiteral("显示 0 / 共 0 行"));
    row->addWidget(countLabel);

    fileLabel = makeStatusLabel(QStringLiteral("logFileLabel"), statusBar);
    fileLabel->hide(); /* 没在记录日志时该段不占位，与源码拼接口径一致（serial_page.py:3036） */
    row->addWidget(fileLabel);

    pausedLabel = makeStatusLabel(QStringLiteral("logPausedLabel"), statusBar);
    pausedLabel->hide();
    row->addWidget(pausedLabel);

    row->addStretch(1);

    idleLabel = makeStatusLabel(QStringLiteral("logIdleLabel"), statusBar);
    idleLabel->hide();
    row->addWidget(idleLabel);

    droppedLabel = makeStatusLabel(QStringLiteral("logDroppedLabel"), statusBar);
    droppedLabel->hide();
    row->addWidget(droppedLabel);

    layout->addWidget(statusBar);
}

/* 刷新全部计数与状态段：命中、行数、暂停、淘汰、空闲、空提示（FB-050/FB-051/FB-086/FB-089） */
void LogView::Impl::refreshLabels()
{
    updateMatchText();
    updateCountText();
    updatePausedText();
    updateDroppedText();
    updateIdleNotice();
    updateEmptyHint();
}

/* 只改命中标签文字，不动视口：每拍刷新不能把用户正在看的行拽走。参数：无。返回：无。 */
void LogView::Impl::updateMatchText()
{
    if (buffer == nullptr)
    {
        return;
    }
    matchLabel->setText(QStringLiteral("%1/%2").arg(buffer->matchPosition()).arg(buffer->matchCount()));
}

/* 第二段：显示行数/总行数，口径是缓冲的可见行与全量行（FB-089）。参数：无。返回：无。 */
void LogView::Impl::updateCountText()
{
    if (buffer == nullptr)
    {
        return;
    }
    countLabel->setText(QStringLiteral("显示 %1 / 共 %2 行")
                            .arg(buffer->visibleCount())
                            .arg(buffer->totalCount()));
}

/* 第四段：暂停状态；攒了行就把行数一并写出来（FB-060/FB-050）。参数：无。返回：无。 */
void LogView::Impl::updatePausedText()
{
    const bool paused = buffer != nullptr && buffer->isPaused();
    pausedLabel->setVisible(paused);
    if (!paused)
    {
        pausedLabel->clear();
        return;
    }
    const int rows = buffer->pausedCount();
    pausedLabel->setText(rows > 0
                             ? QStringLiteral("⏸ 已暂停 · 已攒 %1 行").arg(rows)
                             : QStringLiteral("⏸ 已暂停"));
}

/* 淘汰计数只有真的淘汰过才显示（>0 才显示，红色由样式给）。参数：无。返回：无。 */
void LogView::Impl::updateDroppedText()
{
    const int dropped = buffer != nullptr ? buffer->droppedCount() : 0;
    droppedLabel->setText(QStringLiteral("已淘汰 %1 行").arg(dropped));
    droppedLabel->setVisible(dropped > 0);
}

/* 按正文是否为空显隐空状态提示（FB-063）。参数：无。返回：无。 */
void LogView::Impl::updateEmptyHint()
{
    hint->setVisible(text->document()->isEmpty());
}

/*
 * 空闲提示：已连接、且连续超过阈值没有任何行到达时显示；来新行立刻撤掉（FB-051/FB-066）。
 * 参数：无。返回：无。阈值默认 30 秒（serial_page.py:60），单测可缩短。
 * 计时源是「当前时刻 - 最近一次行到达」，取缓冲的 lastArrivalMs()：被过滤掉或进了暂停缓冲的行
 * 也算到达，所以长时间只收 DEBUG 之类的行不会再误报空闲（PyQt 版按 _on_line 计时，口径一致）。
 * 还没收到过任何行时（lastArrivalMs()==0）退回到视图创建时刻起算，对应源码空口连上 30 秒后提示。
 */
void LogView::Impl::updateIdleNotice()
{
    const qint64 now = steadyNowMs();
    const qint64 lastArrival = buffer != nullptr ? buffer->lastArrivalMs() : 0;
    const qint64 reference = lastArrival > 0
                                 ? lastArrival
                                 : now - static_cast<qint64>(activityClock.elapsed());
    const bool hasPending = buffer != nullptr
                            && (buffer->pendingCount() > 0 || buffer->pausedCount() > 0);
    const bool idle = connected && !hasPending && idleTimeoutSeconds > 0
                      && now - reference >= static_cast<qint64>(idleTimeoutSeconds) * 1000;
    idleShown = idle;
    idleLabel->setVisible(idle);
    if (idle)
    {
        idleLabel->setText(QStringLiteral("… 等待日志打印 (设备已连接, 暂无输出)"));
    }
}

/* 把连接态文案写到第一段，并顺带刷新空闲判定。参数：无。返回：无。 */
void LogView::Impl::applyConnectionStatus()
{
    connLabel->setText(connectionText.isEmpty() ? QStringLiteral("未连接") : connectionText);
    updateIdleNotice();
}

/* 第三段：日志文件名与大小；没在记录时隐藏该段。参数：无。返回：无。 */
void LogView::Impl::applyLogFileInfo()
{
    if (logFilePath.isEmpty())
    {
        fileLabel->hide();
        fileLabel->clear();
        return;
    }
    const QString name = QFileInfo(logFilePath).fileName();
    fileLabel->setText(QStringLiteral("▤ %1 (%2KB)")
                           .arg(name)
                           .arg(qRound64(static_cast<double>(logFileBytes) / 1024.0)));
    fileLabel->show();
}

/*
 * 按当前主题重刷：样式表、等宽字体与行高、等级复选框色、正文等级色与高亮底色。
 * 参数：无。返回：无。接在 Theme::changed 上，页面本身不重建（FB-454/FB-088 的架构等价做法）。
 */
void LogView::Impl::applyTheme()
{
    view->setStyleSheet(statusStyleSheet());
    applyFonts();
    for (const QPair<QCheckBox *, joytool::LogLevel> &entry : levelBoxes)
    {
        entry.first->setStyleSheet(QStringLiteral("color: %1;").arg(levelColorOf(entry.second)));
    }
    if (buffer != nullptr)
    {
        view->rebuildFromBuffer(); /* 重画正文，等级色与行高按新主题重算 */
        return;
    }
    rebuildHighlights();
}

/* 外部灌入连接态（FB-050 第一段；connected 同时驱动空闲提示）。参数见 LogView.h。返回：无。 */
void LogView::setConnectionStatus(bool connected, const QString &text)
{
    m_impl->connected = connected;
    m_impl->connectionText = text;
    m_impl->applyConnectionStatus();
}

/* 外部灌入日志文件路径与大小（FB-050 第三段）。参数：path 路径，sizeBytes 字节数。返回：无。 */
void LogView::setLogFileInfo(const QString &path, qint64 sizeBytes)
{
    m_impl->logFilePath = path;
    m_impl->logFileBytes = sizeBytes;
    m_impl->applyLogFileInfo();
}

/* 改空闲提示阈值，单位秒；默认 30（serial_page.py:60）。参数：seconds 秒数。返回：无。 */
void LogView::setIdleTimeoutSeconds(int seconds)
{
    m_impl->idleTimeoutSeconds = qMax(1, seconds);
    m_impl->updateIdleNotice();
}

/* 整条状态栏显隐。参数：visible 为真显示。返回：无。 */
void LogView::setStatusBarVisible(bool visible)
{
    m_impl->statusBar->setVisible(visible);
}

/* 刷新淘汰计数标签。参数：dropped 累计淘汰行数。返回：无。只有真的淘汰过才显示。 */
void LogView::setDroppedCount(int dropped)
{
    m_impl->droppedLabel->setText(QStringLiteral("已淘汰 %1 行").arg(dropped));
    m_impl->droppedLabel->setVisible(dropped > 0);
}
} // namespace pages
