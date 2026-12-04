#pragma once

#include <QWidget>

class QPushButton;
class QStackedWidget;
class QTabBar;

namespace pages
{
class DebugPanel;
class SerialBus;

/*
 * 串口助手页：顶部子标签栏（监视 / 产测 / 音频 / MCU 升级 / 升级）+ 五个子页。
 * 职责：建串口总线（SerialBus）并按行号切换子页；子页内容各自成文件，由各自 owner 实现。
 *       标签栏右端挂「停止循环」按钮，循环发送运行期间才出现（serial_page.py:670-697、3922-3930）。
 * 数据流向（箭头向右表示调用/数据方向）：
 *   标签栏点选 ─► QStackedWidget 切页
 *   SendPanel::loopRunningChanged ─► 停止循环按钮显隐 ─► (点击) ─► SendPanel::stopLoop
 * 功能依据：serial_page.py:616-719（_build_ui / _build_view_switcher / _show_view）。
 */
class SerialPage : public QWidget
{
    Q_OBJECT

public:
    /* 构造串口页。参数说明：parent 是父控件，交给 Qt 管理生命周期。 */
    explicit SerialPage(QWidget *parent = nullptr);

    /* 切到指定子页，行号 0..4 依次是监视/产测/音频/MCU 升级/升级；越界忽略。
       参数说明：index 子页行号。返回：无。自动截图与验收脚本靠它逐页取证。 */
    void selectView(int index);

private:
    /* 造顶部子标签栏，返回装好五个标签与右端「停止循环」按钮的控件。 */
    QWidget *buildViewSwitcher();
    /* 造内容区，按与标签相同的行号装好五个子页。 */
    QWidget *buildViews();
    /* 把标签栏「停止循环」按钮接到发送面板的循环状态与停止入口。返回：无。 */
    void wireStopLoopButton();

    SerialBus *m_bus = nullptr;      /* 串口总线，五个子页共用，随本页一起销毁 */
    QTabBar *m_tabs = nullptr;       /* 顶部子标签，选中行号即子页行号 */
    QStackedWidget *m_views = nullptr;   /* 子页容器，行号与标签一一对应 */
    DebugPanel *m_debugPanel = nullptr;  /* 监视页，用来拿到发送面板的循环状态 */
    QPushButton *m_stopLoopButton = nullptr;  /* 标签栏右端的「停止循环」，循环时才显示 */
};
}
