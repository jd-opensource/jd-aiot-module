#pragma once

#include <QWidget>

#include "pages/serial/SendPanel.h"

class QPushButton;
class QStackedWidget;
class QTabBar;

namespace pages
{
class AudioPanel;
class DebugPanel;
class FactoryPanel;
class SerialBus;
class UpgradePanel;

/*
 * 串口助手页：顶部子标签栏（监视 / 产测 / 音频 / MCU 升级 / 升级）+ 五个子页。
 * 职责：建串口总线（SerialBus）并按行号切换子页；子页内容各自成文件，由各自 owner 实现。
 *       本页还是「谁在占用串口」的唯一状态所有者（见 PortActivityFlag）：各面板只报自己的
 *       开始/结束信号，本页把它们合成一个值，再推给需要的控件去置灰或挡下。
 *       标签栏右端挂「停止循环」按钮，循环发送运行期间才出现（serial_page.py:670-697、3922-3930）。
 * 数据流向（箭头向右表示调用/数据方向）：
 *   标签栏点选 ─► QStackedWidget 切页
 *   FactoryPanel::testRunningChanged / UpgradePanel::upgradeActiveChanged / DebugPanel::toolRunningChanged
 *     ─► reportPortActivity ─► 一个 PortActivityFlags ─► DebugPanel（按钮/发送）+ UpgradePanel（前置校验）
 *   SerialBus 变未打开 ─► FactoryPanel::abortRunningTest（断开时中止产测，serial_page.py:2541-2542）
 * 功能依据：serial_page.py:616-719（_build_ui / _build_view_switcher / _show_view）、
 *          2541-2542（断开中止产测）、3100-3108（工具互斥）、3940-3953（循环互斥）。
 */
class SerialPage : public QWidget
{
    Q_OBJECT

public:
    /* 构造串口页。参数说明：parent 是父控件，交给 Qt 管理生命周期。 */
    explicit SerialPage(QWidget *parent = nullptr);
    /* 析构：先删子页容器再删总线，避免子页析构时碰到已释放的总线（关窗崩溃根因）。参数：无。返回：无。 */
    ~SerialPage() override;

    /* 切到指定子页，行号 0..4 依次是监视/产测/音频/MCU 升级/升级；越界忽略。
       参数说明：index 子页行号。返回：无。自动截图与验收脚本靠它逐页取证。 */
    void selectView(int index);

    /* 某个任务开始/结束占用串口。写者：本页自己的接线与 AudioPanel（见 setRecordingActive）。
       参数说明：flag 哪类任务，active 为真表示开始。返回：无。 */
    void reportPortActivity(PortActivityFlag flag, bool active);
    /* 录音控制开始/结束（AudioPanel 目前没有这个信号，先由本页对外暴露；serial-audio 补
       recordingRunningChanged(bool) 后由接线调用它）。参数说明：active 为真表示开始。返回：无。 */
    void setRecordingActive(bool active);
    /* 当前占用状态。这是整个串口页唯一的查询入口，面板不要再各自拼 bool。返回：占用状态。 */
    PortActivityFlags activePortTasks() const;

    /* 导航栏与发送面板能不能同时放下。返回：真为窗口够宽（≥1200）(FB-480)。 */
    bool canShareWithSidebar() const;
    /* 发送面板当前是否展开。返回：真为展开。 */
    bool isSendPanelVisible() const;
    /* 展开或收起发送面板，转发给监视页；循环发送中拒绝收起。参数：visible 目标状态。返回：是否已切换。 */
    bool setSendPanelVisible(bool visible);

public slots:
    /* 关窗收尾：停循环发送、停监视，让串口与日志句柄立刻释放（FB-481，serial_page.py:3067-3084）。
       主窗口 closeEvent 按方法名调用它，所以必须是 slot。参数：无。返回：无。 */
    void shutdown();

signals:
    /* 发送面板刚被展开：主窗口据此收掉放不下的导航栏 (FB-480)。参数：无。 */
    void sendPanelShown();

private:
    /* 造顶部子标签栏，返回装好五个标签与右端「停止循环」按钮的控件。 */
    QWidget *buildViewSwitcher();
    /* 造内容区，按与标签相同的行号装好五个子页。 */
    QWidget *buildViews();
    /* 把标签栏「停止循环」按钮接到发送面板的循环状态与停止入口。返回：无。 */
    void wireStopLoopButton();
    /* 把各面板的活动信号与「断开中止产测」接到本页。返回：无。 */
    void wirePortActivity();
    /* 把当前活动状态推给需要它的控件。返回：无。 */
    void applyPortActivity();

    SerialBus *m_bus = nullptr;      /* 串口总线，五个子页共用，随本页一起销毁 */
    QTabBar *m_tabs = nullptr;       /* 顶部子标签，选中行号即子页行号 */
    QStackedWidget *m_views = nullptr;   /* 子页容器，行号与标签一一对应 */
    DebugPanel *m_debugPanel = nullptr;  /* 监视页：拿发送面板的循环状态，并接收活动状态 */
    FactoryPanel *m_factoryPanel = nullptr;  /* 产测页：报活动状态、断开时中止 */
    UpgradePanel *m_upgradePanel = nullptr;  /* 升级页：报活动状态、接收端口占用 */
    AudioPanel *m_audioPanel = nullptr;      /* 音频页：报录音控制是否占着串口 */
    QPushButton *m_stopLoopButton = nullptr;  /* 标签栏右端的「停止循环」，循环时才显示 */
    PortActivityFlags m_portActivity = PortActivityFlag::None;  /* 唯一的活动状态值 */
};
}
