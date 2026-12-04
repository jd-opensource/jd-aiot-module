#include "pages/serial/SerialPage.h"

#include <QHBoxLayout>
#include <QStackedWidget>
#include <QTabBar>
#include <QVBoxLayout>

#include "pages/serial/AudioPanel.h"
#include "pages/serial/DebugPanel.h"
#include "pages/serial/FactoryPanel.h"
#include "pages/serial/SerialBus.h"
#include "pages/serial/UpgradePanel.h"
#include "pages/serial/XmodePanel.h"

/*
 * 串口助手页：建总线 + 子标签栏 + 五个子页；子页内容由各自 owner 填。
 * 数据流向：
 *   SerialBus ─► DebugPanel / FactoryPanel / UpgradePanel / AudioPanel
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
    return bar;
}

/*
 * 造内容区。参数：无。返回：装好五个子页的页面栈。
 */
QWidget *SerialPage::buildViews()
{
    m_views = new QStackedWidget(this);
    m_views->setObjectName(QStringLiteral("serialViews"));
    m_views->addWidget(new DebugPanel(m_bus, m_views));
    m_views->addWidget(new FactoryPanel(m_bus, m_views));
    m_views->addWidget(new AudioPanel(m_bus, m_views));
    m_views->addWidget(new XmodePanel(m_views));
    m_views->addWidget(new UpgradePanel(m_bus, m_views));
    return m_views;
}
}
