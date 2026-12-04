#include "pages/serial/SerialPage.h"

#include <QHBoxLayout>
#include <QPushButton>
#include <QStackedWidget>
#include <QTabBar>
#include <QVBoxLayout>

#include "pages/serial/AudioPanel.h"
#include "pages/serial/DebugPanel.h"
#include "pages/serial/FactoryPanel.h"
#include "pages/serial/SendPanel.h"
#include "pages/serial/SerialBus.h"
#include "pages/serial/UpgradePanel.h"
#include "pages/serial/XmodePanel.h"

#include "widgets/nav_bar.h"

/*
 * 串口助手页：建总线 + 子标签栏 + 五个子页；子页内容由各自 owner 填。
 * 数据流向（箭头向右表示调用/数据方向）：
 *   SerialBus ─► DebugPanel / FactoryPanel / UpgradePanel / AudioPanel
 *   SendPanel::loopRunningChanged ─► 标签栏「停止循环」按钮显隐 ─► (点击) ─► SendPanel::stopLoop
 *   各面板活动信号 ─► reportPortActivity ─► 一个 PortActivityFlags ─► DebugPanel / UpgradePanel
 *   SerialBus 关端口 ─► FactoryPanel::abortRunningTest（断开中止产测）
 *   XmodePanel 自己开第二路串口，不接主总线
 */
namespace pages
{
namespace
{
/* 把汇总的活动状态翻成升级页认识的两个占用者 (serial_page.py:3640-3644)。 */
UpgradePanel::PortActivity upgradeActivityOf(PortActivityFlags activity)
{
    /* 业务条件：编译/烧录任务优先报给升级页，它的拒绝文案与源码一致。 */
    if (activity.testFlag(PortActivityFlag::Tool))
    {
        return UpgradePanel::PortActivity::Tool;
    }
    /* 业务条件：其次报产测。 */
    if (activity.testFlag(PortActivityFlag::Factory))
    {
        return UpgradePanel::PortActivity::Factory;
    }
    return UpgradePanel::PortActivity::None;
}
}

/*
 * 构造串口页。参数：parent 父控件。返回：无。
 */
SerialPage::SerialPage(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("serialPage"));
    m_bus = new SerialBus(this);

    QVBoxLayout *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(buildViewSwitcher());
    layout->addWidget(buildViews(), 1);

    /* 标签行号直接决定显示哪个子页，避免两处顺序不一致 */
    connect(m_tabs, &QTabBar::currentChanged, m_views, &QStackedWidget::setCurrentIndex);
    m_tabs->setCurrentIndex(0);
    wireStopLoopButton();
    wirePortActivity();
    connect(m_debugPanel, &DebugPanel::sendPanelShown, this, &SerialPage::sendPanelShown);
}

/*
 * 析构串口页。
 * 参数：无。
 * 返回：无。必须先把子页容器删掉，再让总线随本页回收：总线的构造早于子页，QObject 按加入顺序
 *       删子对象会先删总线；而 AudioPanel 析构时 AudioRecordController::shutdown() 要问总线
 *       isOpen()，那时总线已经没了，关窗就会踩已释放内存（真机/探针都复现过 0xC0000374）。
 */
SerialPage::~SerialPage()
{
    delete m_views;
    m_views = nullptr;
    delete m_bus;
    m_bus = nullptr;
}

/*
 * 接活动状态。参数：无。返回：无。
 */
void SerialPage::wirePortActivity()
{
    /* 三块面板各报自己的开始/结束，本页只把它们折进一个值。 */
    connect(m_debugPanel, &DebugPanel::toolRunningChanged, this, [this](bool active)
    {
        reportPortActivity(PortActivityFlag::Tool, active);
    });
    connect(m_upgradePanel, &UpgradePanel::upgradeActiveChanged, this, [this](bool active)
    {
        reportPortActivity(PortActivityFlag::Upgrade, active);
    });
    /* 录音会话在跑时手动 AT 会抢同命令字回包，挡下发送 (serial_page.py:3897-3899)。 */
    connect(m_audioPanel, &AudioPanel::recordingRunningChanged, this, &SerialPage::setRecordingActive);
    connect(m_factoryPanel, &FactoryPanel::testRunningChanged, this, [this](bool active)
    {
        /* 业务条件：产测一开始就把循环发送停掉，免得两个流程抢同一串口的回包
           (serial_page.py:4964-4972 是 join 线程；Qt 的循环是 QTimer，停掉即可)。 */
        if (active)
        {
            m_debugPanel->sendPanel()->stopLoop();
        }
        reportPortActivity(PortActivityFlag::Factory, active);
    });
    /* 业务条件：串口被关掉（用户点断开、烧录前释放端口）时中止正在跑的产测，
       免得它耗完每步超时才退出 (serial_page.py:2541-2542)。 */
    connect(m_bus, &SerialBus::stateChanged, this, [this](transport::SerialState state)
    {
        if (state == transport::SerialState::Closed && m_factoryPanel->isTestRunning())
        {
            m_factoryPanel->abortRunningTest();
        }
    });
    applyPortActivity();
}

/*
 * 记一个占用者开始/结束。参数：flag 哪类任务，active 为真表示开始。返回：无。
 */
void SerialPage::reportPortActivity(PortActivityFlag flag, bool active)
{
    if (active)
    {
        m_portActivity |= flag;
    }
    else
    {
        m_portActivity &= ~PortActivityFlags(flag);
    }
    applyPortActivity();
}

/*
 * 录音控制开始/结束。参数：active 为真表示开始。返回：无。
 */
void SerialPage::setRecordingActive(bool active)
{
    reportPortActivity(PortActivityFlag::Recording, active);
}

/*
 * 当前占用状态。参数：无。返回：占用状态。
 */
PortActivityFlags SerialPage::activePortTasks() const
{
    return m_portActivity;
}

/* 导航栏与发送面板能否并存。参数：无。返回：真为窗口宽够（按主窗口宽度判断，FB-480）。 */
bool SerialPage::canShareWithSidebar() const
{
    /* 业务条件：已挂到主窗口上就按窗口宽度算；单独当顶层控件用时按自身宽度算（单测场景）。 */
    const QWidget *shell = window();
    const int shellWidth = (shell != nullptr) ? shell->width() : width();
    return widgets::metrics::canShareSidebarWidth(shellWidth);
}

/* 发送面板是否展开。参数：无。返回：真为展开。 */
bool SerialPage::isSendPanelVisible() const
{
    return m_debugPanel != nullptr && m_debugPanel->isSendPanelVisible();
}

/* 展开或收起发送面板。参数：visible 目标状态。返回：真为已切换，假为循环发送中拒绝收起。 */
bool SerialPage::setSendPanelVisible(bool visible)
{
    /* 业务条件：监视页还没建出来（理论上不会）时直接视为失败，不给外壳留下错的展开态。 */
    if (m_debugPanel == nullptr)
    {
        return false;
    }
    return m_debugPanel->setSendPanelVisible(visible);
}

/* 关窗收尾。参数：无。返回：无；先把循环停掉再停监视，日志文件最后一行才是「已停止监视」。 */
void SerialPage::shutdown()
{
    /* 业务条件：循环还在跑先停，否则停监视后定时器还会往已关的端口写。 */
    if (m_debugPanel != nullptr && m_debugPanel->sendPanel() != nullptr)
    {
        m_debugPanel->sendPanel()->stopLoop();
    }
    /* 业务条件：总线存在且在监视才停，重复调用由 SerialBus 自己兜住。 */
    if (m_bus != nullptr && m_bus->isMonitoring())
    {
        m_bus->stopMonitor();
    }
}

/*
 * 把活动状态推给控件。参数：无。返回：无。
 */
void SerialPage::applyPortActivity()
{
    /* 监视页：编译/烧录按钮置灰 + 连接按钮禁用 + 发送侧读数。 */
    m_debugPanel->setPortActivity(m_portActivity);
    /* 升级页：它的「开始升级」前置校验要认识编译/烧录与产测 (serial_page.py:3640-3651)。 */
    m_upgradePanel->setPortActivity(upgradeActivityOf(m_portActivity));
}

/*
 * 接标签栏「停止循环」按钮。参数：无。返回：无。
 */
void SerialPage::wireStopLoopButton()
{
    SendPanel *sendPanel = m_debugPanel->sendPanel();
    /* 业务条件：循环开始/停止时按钮才出现/消失，对齐 Python 的 pack/pack_forget (serial_page.py:3927-3930)。 */
    connect(sendPanel, &SendPanel::loopRunningChanged, m_stopLoopButton, &QPushButton::setVisible);
    connect(m_stopLoopButton, &QPushButton::clicked, sendPanel, &SendPanel::stopLoop);
}

/*
 * 切到指定子页。参数：index 子页行号，越界忽略。返回：无。
 */
void SerialPage::selectView(int index)
{
    if (m_tabs == nullptr || index < 0 || index >= m_tabs->count())
    {
        return;
    }
    m_tabs->setCurrentIndex(index);
}

/*
 * 造顶部子标签栏。参数：无。返回：装好五个标签的控件。
 */
QWidget *SerialPage::buildViewSwitcher()
{
    QWidget *bar = new QWidget(this);
    bar->setObjectName(QStringLiteral("viewSwitcher"));

    QHBoxLayout *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(0, 0, 0, 0);
    m_tabs = new QTabBar(bar);
    m_tabs->setObjectName(QStringLiteral("viewTabs"));
    m_tabs->setExpanding(false);
    m_tabs->setDrawBase(false);
    /* 标签文案与顺序对齐 serial_page.py:684-685 */
    m_tabs->addTab(QStringLiteral("监视"));
    m_tabs->addTab(QStringLiteral("产测"));
    m_tabs->addTab(QStringLiteral("音频"));
    m_tabs->addTab(QStringLiteral("MCU 升级"));
    m_tabs->addTab(QStringLiteral("升级"));
    layout->addWidget(m_tabs);
    layout->addStretch(1);
    /* 标签栏右端的「停止循环」：平时隐藏，循环发送运行期间才出现 (serial_page.py:691-692)。 */
    m_stopLoopButton = new QPushButton(QStringLiteral("停止循环"), bar);
    m_stopLoopButton->setObjectName(QStringLiteral("stopLoopButton"));
    m_stopLoopButton->setToolTip(QStringLiteral("停止命令表循环发送"));
    m_stopLoopButton->hide();
    layout->addWidget(m_stopLoopButton);
    return bar;
}

/*
 * 造内容区。参数：无。返回：装好五个子页的页面栈。
 */
QWidget *SerialPage::buildViews()
{
    m_views = new QStackedWidget(this);
    m_views->setObjectName(QStringLiteral("serialViews"));
    m_debugPanel = new DebugPanel(m_bus, m_views);
    m_views->addWidget(m_debugPanel);
    m_factoryPanel = new FactoryPanel(m_bus, m_views);
    m_views->addWidget(m_factoryPanel);
    m_audioPanel = new AudioPanel(m_bus, m_views);
    m_views->addWidget(m_audioPanel);
    m_views->addWidget(new XmodePanel(m_views));
    m_upgradePanel = new UpgradePanel(m_bus, m_views);
    m_views->addWidget(m_upgradePanel);
    return m_views;
}
}
