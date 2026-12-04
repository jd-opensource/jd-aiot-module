// XmodePanel 的第二翻译单元：六个故障注入按钮的处理与接收日志/进度文本，主流程仍在本目录的 XmodePanel.cpp。
#include "pages/serial/XmodePanel.h"

#include <QLabel>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollBar>
#include <QTime>

#include "widgets/theme.h"

/*
 * 故障注入与接收日志/进度文本（与 XmodePanel.cpp 同一个类，只是拆成第二个 TU）。
 * 数据流向（箭头向右表示调用/数据方向）：
 *   六个故障按钮 ─► onFault* ─► m_faults ─► pushFaults ─► 状态机
 *   appendReceiveLog ◄─ 状态机日志/里程碑/握手回包 ─► 四色日志框
 *   refreshProgress ◄─ onTick 每 20ms ─► 状态行 + 进度条
 * 基线：FB-171、FB-173..FB-179、FB-181、FB-195、FB-199、FB-202。
 */
namespace pages
{
namespace
{
/* 四色等级到主题 token 的映射：ok 用 I、warn 用 W、err 用 E、mon 用工具提示色。 */
QString logColor(transport::XmodemLogLevel level)
{
    switch (level)
    {
    case transport::XmodemLogLevel::Ok:
        return widgets::theme::levelColor(QStringLiteral("I"));
    case transport::XmodemLogLevel::Warn:
        return widgets::theme::levelColor(QStringLiteral("W"));
    case transport::XmodemLogLevel::Err:
        return widgets::theme::levelColor(QStringLiteral("E"));
    case transport::XmodemLogLevel::Monitor:
        return widgets::theme::monColor();
    }
    return widgets::theme::monColor();
}
}

/*
 * 故障注入：CAN 中止。参数：无。返回：无。
 */
void XmodePanel::onFaultCanAbort()
{
    m_faults.canAbort = true;
    pushFaults();
    appendReceiveLog(transport::XmodemLogLevel::Warn, QStringLiteral("已触发：发送双 CAN 并退出"));
}

/*
 * 故障注入：丢 ACK 至超时，再点一次恢复。参数：无。返回：无。
 */
void XmodePanel::onFaultDropAck()
{
    /* 业务条件：已经开着就再点一次恢复；否则置位并把按钮改成「恢复 ACK」(serial_page.py:4170-4178)。 */
    if (m_faults.dropAck)
    {
        m_faults.dropAck = false;
        m_faultButtons.at(1)->setText(QStringLiteral("丢 ACK 至超时"));
        pushFaults();
        appendReceiveLog(transport::XmodemLogLevel::Monitor, QStringLiteral("已恢复数据 ACK"));
        return;
    }
    m_faults.dropAck = true;
    m_faultButtons.at(1)->setText(QStringLiteral("恢复 ACK"));
    pushFaults();
    appendReceiveLog(transport::XmodemLogLevel::Warn, QStringLiteral("已触发：持续丢弃数据 ACK"));
}

/*
 * 故障注入：MCU 重启 / PID 干扰。参数：无。返回：无。
 */
void XmodePanel::onFaultPidReboot()
{
    m_faults.pidReboot = true;
    pushFaults();
    appendReceiveLog(transport::XmodemLogLevel::Warn,
                     QStringLiteral("已触发：模拟 MCU 重启并发送 PID 干扰"));
}

/*
 * 故障注入：EOT 首次 NACK。参数：无。返回：无。
 */
void XmodePanel::onFaultEotNackOnce()
{
    /* 两个 EOT 故障互斥，置这个就清掉「EOT 不 ACK」并把它的按钮文字复位 (serial_page.py:4184-4188)。 */
    m_faults.eotNoAck = false;
    m_faults.eotNackOnce = true;
    m_faultButtons.at(4)->setText(QStringLiteral("EOT 不 ACK"));
    pushFaults();
    appendReceiveLog(transport::XmodemLogLevel::Warn, QStringLiteral("已触发：下一个 EOT 回复 NACK"));
}

/*
 * 故障注入：EOT 不 ACK，再点一次恢复。参数：无。返回：无。
 */
void XmodePanel::onFaultEotNoAck()
{
    /* 业务条件：已经开着就再点一次恢复；否则清掉一次性 NACK 并置持续丢 ACK (serial_page.py:4190-4199)。 */
    if (m_faults.eotNoAck)
    {
        m_faults.eotNoAck = false;
        m_faultButtons.at(4)->setText(QStringLiteral("EOT 不 ACK"));
        pushFaults();
        appendReceiveLog(transport::XmodemLogLevel::Monitor, QStringLiteral("已恢复 EOT ACK"));
        return;
    }
    m_faults.eotNackOnce = false;
    m_faults.eotNoAck = true;
    m_faultButtons.at(4)->setText(QStringLiteral("恢复 EOT ACK"));
    pushFaults();
    appendReceiveLog(transport::XmodemLogLevel::Warn, QStringLiteral("已触发：持续丢弃 EOT ACK"));
}

/*
 * 故障注入：下一包 NACK。参数：无。返回：无。
 */
void XmodePanel::onFaultNackNext()
{
    m_faults.nackNext = true;
    pushFaults();
    appendReceiveLog(transport::XmodemLogLevel::Warn, QStringLiteral("已触发：下一包回复 NACK"));
}

/*
 * 往接收日志追加一行。参数：level 颜色等级，text 消息原文。返回：无。
 */
void XmodePanel::appendReceiveLog(transport::XmodemLogLevel level, const QString &text)
{
    const QString line = QStringLiteral("[%1] %2")
                             .arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss")), text);
    /* 历史里存未转义原文：换配色重放时再按当次配色取色并转义 (t17) */
    if (m_logView->maximumBlockCount() > 0
        && m_logRecords.size() >= m_logView->maximumBlockCount())
    {
        m_logRecords.removeFirst();
    }
    m_logRecords.append(qMakePair(level, line));
    m_logView->appendHtml(QStringLiteral("<span style=\"color:%1\">%2</span>")
                              .arg(logColor(level), line.toHtmlEscaped()));
    QScrollBar *bar = m_logView->verticalScrollBar();
    bar->setValue(bar->maximum());
}

/*
 * 换配色后按历史记录重建接收日志，让已追加行的等级色跟上新配色 (t17)。
 * 参数：无。返回：无。
 */
void XmodePanel::rebuildReceiveLog()
{
    m_logView->clear();
    for (const QPair<transport::XmodemLogLevel, QString> &record : m_logRecords)
    {
        m_logView->appendHtml(QStringLiteral("<span style=\"color:%1\">%2</span>")
                                  .arg(logColor(record.first), record.second.toHtmlEscaped()));
    }
    QScrollBar *bar = m_logView->verticalScrollBar();
    bar->setValue(bar->maximum());
}

/*
 * 按状态机计数刷新状态行与进度条 (serial_page.py:2793-2813)。参数：无。返回：无。
 */
void XmodePanel::refreshProgress()
{
    const transport::XmodemStats stats = m_receiver->stats();
    const int total = m_receiver->totalPackets();
    /* 业务条件：握手报了固件大小时总包数已知，显示百分比并同步进度条。 */
    if (total > 0)
    {
        const int percent = qMin(100, stats.packets * 100 / total);
        setStatusText(QStringLiteral("接收中 %1/%2 包 (%3%) / %4 字节")
                          .arg(stats.packets)
                          .arg(total)
                          .arg(percent)
                          .arg(stats.bytes));
        if (m_progressBar->value() != percent)
        {
            m_progressBar->setValue(percent);
        }
        return;
    }
    setStatusText(QStringLiteral("接收中 %1 包 / %2 字节").arg(stats.packets).arg(stats.bytes));
}
}
