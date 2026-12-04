#include "MainWindow.h"

#include "pages/cloud/CloudPage.h"
#include "pages/serial/SerialPage.h"

#include <QLabel>
#include <QListWidget>
#include <QSerialPortInfo>
#include <QSplitter>
#include <QStackedWidget>
#include <QStatusBar>
#include <QVBoxLayout>

namespace
{
/* 导航栏最小宽度：再窄品牌标题会被切掉，对齐 Python main.py:35 */
const int NAV_MIN_WIDTH = 208;
/* 右侧页面区最小宽度，对齐 Python main.py:36 */
const int PAGE_MIN_WIDTH = 620;
/* 窗口最小尺寸，对齐 Python main.py:27、main.py:28 */
const int WINDOW_MIN_WIDTH = 1180;
const int WINDOW_MIN_HEIGHT = 740;
/* 分栏初始宽度：左侧导航 260 像素，其余给页面区 */
const int NAV_INITIAL_WIDTH = 260;
const int PAGE_INITIAL_WIDTH = 1100;
}

/*
 * 构造主窗口。
 * 参数：
 *     parent: 父控件，交给 QMainWindow 管理，通常为 nullptr。
 * 返回：
 *     无。
 */
MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
{
    setWindowTitle(QStringLiteral("JOYTOOL"));
    setMinimumSize(WINDOW_MIN_WIDTH, WINDOW_MIN_HEIGHT);

    QSplitter *splitter = new QSplitter(Qt::Horizontal, this);
    splitter->addWidget(buildNavigationPanel());
    splitter->addWidget(buildPageStack());
    /* 导航栏宽度固定不跟着窗口拉伸，多余宽度全部给页面区 */
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes({NAV_INITIAL_WIDTH, PAGE_INITIAL_WIDTH});
    setCentralWidget(splitter);

    connect(navigation, &QListWidget::currentRowChanged, pages, &QStackedWidget::setCurrentIndex);
    navigation->setCurrentRow(0);

    buildStatusBar();
}

/*
 * 造左侧导航栏。
 * 参数：
 *     无。
 * 返回：
 *     装好品牌标题与导航列表的面板控件，父对象由分栏接管。
 */
QWidget *MainWindow::buildNavigationPanel()
{
    QWidget *panel = new QWidget;
    panel->setObjectName(QStringLiteral("navigationPanel"));
    panel->setMinimumWidth(NAV_MIN_WIDTH);

    QVBoxLayout *layout = new QVBoxLayout(panel);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    QLabel *title = new QLabel(QStringLiteral("JOYTOOL"), panel);
    title->setObjectName(QStringLiteral("brandTitle"));
    QLabel *tagline = new QLabel(QStringLiteral("设备调试中心"), panel);
    tagline->setObjectName(QStringLiteral("brandTagline"));
    layout->addWidget(title);
    layout->addWidget(tagline);

    navigation = new QListWidget(panel);
    navigation->setObjectName(QStringLiteral("navigationList"));
    /* 导航项与 Python main.py:58 的 NAV_ITEMS 一致：串口助手、JOYINSIDE */
    navigation->addItem(QStringLiteral("串口助手"));
    navigation->addItem(QStringLiteral("JOYINSIDE"));
    layout->addWidget(navigation, 1);

    return panel;
}

/*
 * 造右侧页面栈。
 * 参数：
 *     无。
 * 返回：
 *     装好串口助手页与 JOYINSIDE 页的页面栈控件。
 */
QWidget *MainWindow::buildPageStack()
{
    pages = new QStackedWidget;
    pages->setMinimumWidth(PAGE_MIN_WIDTH);
    /* 页的顺序必须与导航行号一致：第 0 项串口助手，第 1 项 JOYINSIDE */
    serialPage = new pages::SerialPage;
    pages->addWidget(serialPage);
    pages->addWidget(new pages::CloudPage);
    return pages;
}

/*
 * 切到指定页面。参数：index 页面行号，越界忽略。返回：无。
 */
void MainWindow::selectPage(int index)
{
    if (navigation == nullptr || index < 0 || index >= navigation->count())
    {
        return;
    }
    navigation->setCurrentRow(index);
}

/*
 * 切到串口页的指定子页。参数：index 子页行号，越界忽略。返回：无。
 */
void MainWindow::selectSerialView(int index)
{
    if (serialPage == nullptr)
    {
        return;
    }
    serialPage->selectView(index);
}

/*
 * 搭底部状态栏。
 * 参数：
 *     无。
 * 返回：
 *     无；串口数量在这里现场枚举一次，用来确认 QSerialPort 模块真的能用。
 */
void MainWindow::buildStatusBar()
{
    statusBar()->setObjectName(QStringLiteral("mainStatusBar"));
    statusBar()->showMessage(QStringLiteral("就绪"));

    const QList<QSerialPortInfo> ports = QSerialPortInfo::availablePorts();
    QLabel *portLabel = new QLabel(statusBar());
    portLabel->setObjectName(QStringLiteral("portCountLabel"));
    portLabel->setText(QStringLiteral("串口 %1 个").arg(ports.size()));
    statusBar()->addPermanentWidget(portLabel);
}
