#pragma once

#include <QMap>
#include <QString>
#include <QWidget>

#include "model/log_buffer.h"

/*
 * 日志视图（lead 冻结的跨文件接口，实现由 serial-log 写）。
 * 职责：把 LogBuffer 里的可见行搬到屏幕上（QPlainTextEdit，定容块数），并提供过滤/搜索/暂停/
 *       自动跟随/保存/打开日志/复制路径/清空这些操作入口；操作本身只发信号，语义在 DebugPanel 里处理。
 * 线程：只在界面线程用；内部定时器每 16..33 毫秒从缓冲取一批，每批 ≤200 行。
 * 数据流向：
 *   LogBuffer ─► refreshFromBuffer ─► QPlainTextEdit ─► 屏幕
 *   用户操作 ─► 信号 ─► DebugPanel ─► 改 LogBuffer ─► rebuildFromBuffer
 */
namespace pages
{
class LogView : public QWidget
{
    Q_OBJECT

public:
    /* 构造日志视图。参数说明：buffer 是日志缓冲（不接管所有权，必须活得比视图久），parent 是父控件。 */
    explicit LogView(joytool::LogBuffer *buffer, QWidget *parent = nullptr);

    /* 高亮槽副本：槽号 1~9 → 用户放进该槽的词（FB-110）。改副本不影响内部状态。 */
    QMap<int, QString> highlightTerms() const;

    /* 灌入连接态与文案（四段状态栏第一段，FB-050）。参数说明：connected 是否已连上（同时决定空闲提示），
       text 是展示文案，如「● 已连接 COM44@115200」「未连接」。 */
    void setConnectionStatus(bool connected, const QString &text);
    /* 灌入当前日志文件路径与字节数（第三段，FB-050）。参数说明：path 空串表示没在记录日志，段自动隐藏。 */
    void setLogFileInfo(const QString &path, qint64 sizeBytes);
    /* 空闲提示阈值，单位秒；默认 30（serial_page.py:60）。参数说明：seconds 至少 1。 */
    void setIdleTimeoutSeconds(int seconds);
    /* 整条状态栏显隐。参数说明：visible 为真显示。 */
    void setStatusBarVisible(bool visible);

public slots:
    /* 取一批新到的可见行上屏，并刷新命中与淘汰计数。 */
    void refreshFromBuffer();
    /* 过滤/搜索条件变了以后按缓冲重建整屏。 */
    void rebuildFromBuffer();
    /* 刷新丢弃计数标签。参数说明：dropped 累计淘汰行数。 */
    void setDroppedCount(int dropped);
    /* 刷新命中标签。参数说明：current 当前第几处（0 表示没跳过），total 总命中数。 */
    void setMatchLabel(int current, int total);

signals:
    /* 等级复选框变了。参数说明：filter 是新的等级位组合。 */
    void levelFilterChanged(joytool::LogLevelFilter filter);
    /* 搜索框或「仅匹配」变了。参数说明：term 搜索词，onlyMatch 是否只显示命中行。 */
    void searchChanged(const QString &term, bool onlyMatch);
    /* 点了上/下一处命中。参数说明：direction 负数后退、正数前进。 */
    void searchStepRequested(int direction);
    /* 暂停开关变了。参数说明：paused 是否暂停。 */
    void pauseToggled(bool paused);
    /* 自动跟随开关变了。参数说明：on 是否跟随。 */
    void autoScrollToggled(bool on);
    /* 用户手动滚离/滚回底部。参数说明：away 为真表示已离开底部。 */
    void scrollAwayChanged(bool away);
    /* 点了「清空」。 */
    void clearRequested();
    /* 点了「保存日志」。 */
    void saveRequested();
    /* 点了「打开日志文件」。 */
    void openFileRequested();
    /* 点了「复制路径」。 */
    void copyPathRequested();

private:
    class Impl;
    Impl *m_impl = nullptr;
};
}
