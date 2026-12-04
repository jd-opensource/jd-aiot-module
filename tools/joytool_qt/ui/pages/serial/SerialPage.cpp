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

/*
 * 串口助手页：建总线 + 子标签栏 + 五个子页；子页内容由各自 owner 填。
 * 数据流向（箭头向右表示调用/数据方向）：
 *   SerialBus ─► DebugPanel / FactoryPanel / UpgradePanel / AudioPanel
 *   SendPanel::loopRunningChanged ─► 标签栏「停止循环」按钮显隐 ─► (点击) ─► SendPanel::stopLoop
 *   XmodePanel 自己开第二路串口，不接主总线
 */
namespace pages
{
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
    m_views->addWidget(new FactoryPanel(m_bus, m_views));
    m_views->addWidget(new AudioPanel(m_bus, m_views));
    m_views->addWidget(new XmodePanel(m_views));
    m_views->addWidget(new UpgradePanel(m_bus, m_views));
    return m_views;
}
}
