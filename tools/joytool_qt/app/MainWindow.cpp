#include "MainWindow.h"

#include "pages/cloud/CloudPage.h"
#include "pages/serial/SerialPage.h"
#include "widgets/nav_bar.h"
#include "widgets/theme.h"

#include <QAction>
#include <QApplication>
#include <QCloseEvent>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QKeySequence>
#include <QLabel>
#include <QMenu>
#include <QResizeEvent>
#include <QScreen>
#include <QSerialPortInfo>
#include <QShortcut>
#include <QSplitter>
#include <QStackedWidget>
#include <QStatusBar>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace
{
/* 页面键：顺序即页面栈行号，与导航项一一对应（main.py:58）。 */
const char *const PAGE_KEYS[] = {"serial", "cloud"};
constexpr int PAGE_COUNT = 2;
/* 预建延迟与每拍间隔：避开首帧，再逐页补建（main.py:626、main.py:768）。 */
constexpr int PREFETCH_DELAY_MS = 1200;
constexpr int PREFETCH_INTERVAL_MS = 50;
/* 窗口标题：品牌名 + 副标题（main.py:24-25、main.py:598）。 */
const char *const WINDOW_TITLE = "JOYTOOL · 设备调试中心";

/* Windows 原生标题栏深浅：属性号 20 用于 Win10 1809+，失败再试 19（theme.py:747-768）。 */
#ifdef Q_OS_WIN
void setNativeTitleBarDark(WId windowId, bool dark)
{
    HMODULE module = LoadLibraryW(L"dwmapi.dll");
    if (module == nullptr)
    {
        return;
    }
    using SetAttributeFn = HRESULT(WINAPI *)(HWND, DWORD, LPCVOID, DWORD);
    auto setAttribute = reinterpret_cast<SetAttributeFn>(
        reinterpret_cast<void *>(GetProcAddress(module, "DwmSetWindowAttribute")));
    if (setAttribute != nullptr)
    {
        const int value = dark ? 1 : 0;
        const HWND handle = reinterpret_cast<HWND>(windowId);
        const DWORD attributes[2] = {20, 19};
        for (const DWORD attribute : attributes)
        {
            if (setAttribute(handle, attribute, &value, sizeof(value)) == 0)
            {
                break;
            }
        }
    }
    FreeLibrary(module);
}
#else
void setNativeTitleBarDark(WId windowId, bool dark)
{
    Q_UNUSED(windowId)
    Q_UNUSED(dark)
}
#endif
}

/*
 * 构造主窗口。
 * 参数：parent 父控件，交给 QMainWindow 管理，通常为 nullptr。
 * 返回：无。
 */
MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
{
    /* Qt6 默认按系统 DPI 缩放，对应 Python 版 SetProcessDpiAwareness 的效果；
       这里不再重复设置，否则窗口尺寸会被缩放两次。 */
    setWindowTitle(QString::fromUtf8(WINDOW_TITLE));
    setMinimumSize(widgets::metrics::WINDOW_MIN_WIDTH, widgets::metrics::WINDOW_MIN_HEIGHT);
    /* 首屏只建串口页，其余页面登记为待建，等空闲时逐页补（main.py:615-626）。 */
    m_pendingKeys << QString::fromLatin1(PAGE_KEYS[0]) << QString::fromLatin1(PAGE_KEYS[1]);
    restorePalette();
    widgets::theme::Theme::instance()->apply();

    buildStatusBar();
    setCentralWidget(buildBody());
    buildShortcuts();
    buildContextMenu();
    applyInitialGeometry();
    showPage(QString::fromLatin1(PAGE_KEYS[0]));
    schedulePendingPages();
    /* 布局完成后才知道分栏实际宽度，再按 16% 分配；标题栏要等窗口有 HWND。 */
    QTimer::singleShot(0, this, [this]()
    {
        applyInitialSplit();
        applyWindowChrome();
    });
}

/* 读上次配色；命令行 --theme 覆盖时只生效不写文件，供两套主题截图取证。 */
void MainWindow::restorePalette()
{
    QString key = widgets::theme::Theme::instance()->savedPalette();
    const QStringList arguments = QCoreApplication::arguments();
    const int index = arguments.indexOf(QStringLiteral("--theme"));
    /* 业务条件：给了 --theme 且后面还有值时用命令行配色，否则用 settings.json 里的值。 */
    if (index >= 0 && index + 1 < arguments.size())
    {
        key = widgets::theme::resolve(arguments.at(index + 1));
    }
    widgets::theme::Theme::instance()->setPalette(key);
}

/*
 * 造主体：左侧细轨 + 分栏（导航栏 / 页面区）。
 * 参数：无。返回：可直接交给 setCentralWidget 的容器控件。
 */
QWidget *MainWindow::buildBody()
{
    QWidget *body = new QWidget(this);
    body->setObjectName(QStringLiteral("shellBody"));
    QHBoxLayout *layout = new QHBoxLayout(body);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    m_rail = new widgets::ToggleRail(body);
    connect(m_rail, &widgets::ToggleRail::toggleRequested, this,
            [this]() { setSidebarVisible(!m_sidebarVisible); });

    m_split = new QSplitter(Qt::Horizontal, body);
    m_split->setObjectName(QStringLiteral("shellSplitter"));
    m_split->setChildrenCollapsible(false);
    m_nav = new widgets::NavBar(m_split);
    m_nav->setMinimumWidth(widgets::metrics::NAV_MIN_WIDTH);
    QWidget *host = buildPageHost();
    host->setMinimumWidth(widgets::metrics::PAGE_MIN_WIDTH);
    m_split->addWidget(m_nav);
    m_split->addWidget(host);
    /* 导航栏宽度固定不跟着窗口拉伸，多余宽度全部给页面区。 */
    m_split->setStretchFactor(0, 0);
    m_split->setStretchFactor(1, 1);
    /* 用户一动分隔条就不再按 16% 覆盖他的尺寸。 */
    connect(m_split, &QSplitter::splitterMoved, this, [this]() { m_userAdjusted = true; });
    connect(m_nav, &widgets::NavBar::pageRequested, this,
            [this](const QString &key) { selectPage(key); });
    connect(m_nav, &widgets::NavBar::palettePicked, this, &MainWindow::selectPalette);

    layout->addWidget(m_rail);
    layout->addWidget(m_split, 1);
    return body;
}

/* 造页面区容器。参数：无。返回：装好页面栈的容器控件。 */
QWidget *MainWindow::buildPageHost()
{
    QWidget *host = new QWidget;
    host->setObjectName(QStringLiteral("pageHost"));
    QVBoxLayout *layout = new QVBoxLayout(host);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    m_pages = new QStackedWidget(host);
    layout->addWidget(m_pages);
    return host;
}

/* 搭底部状态栏：状态文字走 QStatusBar 的消息区，右侧挂串口数量。参数：无。返回：无。 */
void MainWindow::buildStatusBar()
{
    statusBar()->setObjectName(QStringLiteral("mainStatusBar"));
    statusBar()->setSizeGripEnabled(false);
    /* 用 showMessage 而不是塞一个 QLabel：页面会通过主窗口状态栏写状态
       （ConnectionBar::showStatus），QLabel 会被那条消息盖住而出现两行字叠在一起。 */
    statusBar()->showMessage(QStringLiteral("就绪"));

    const QList<QSerialPortInfo> ports = QSerialPortInfo::availablePorts();
    m_portCount = new QLabel(QStringLiteral("串口 %1 个").arg(ports.size()), statusBar());
    m_portCount->setObjectName(QStringLiteral("portCountLabel"));
    statusBar()->addPermanentWidget(m_portCount);
}

/*
 * 按页键取页面控件，未建过就先建出来。
 * 参数：key 页面键（serial / cloud）。返回：页面控件；键非法返回 nullptr。
 */
QWidget *MainWindow::pageWidget(const QString &key)
{
    if (m_builtPages.contains(key))
    {
        return m_builtPages.value(key);
    }
    /* 业务条件：只有登记在待建清单里的键才能建页，非法键直接返回空。 */
    if (!m_pendingKeys.contains(key))
    {
        return nullptr;
    }
    m_pendingKeys.removeAll(key);
    QWidget *page = nullptr;
    if (key == QString::fromLatin1(PAGE_KEYS[0]))
    {
        m_serialPage = new pages::SerialPage(m_pages);
        page = m_serialPage;
        /* 发送面板一展开就检查导航栏放不放得下，放不下先收起导航 (FB-480，serial_page.py:2388-2389)。 */
        connect(m_serialPage, &pages::SerialPage::sendPanelShown, this, [this]()
        {
            /* 业务条件：导航展开且两块放不下时才收，窗口够宽就保持并存。 */
            if (m_sidebarVisible && !sidebarFitsWithSendPanel())
            {
                setSidebarVisible(false);
            }
        });
    }
    else if (key == QString::fromLatin1(PAGE_KEYS[1]))
    {
        page = new pages::CloudPage(m_pages);
    }
    if (page != nullptr)
    {
        m_pages->addWidget(page);
        m_builtPages.insert(key, page);
    }
    return page;
}

/* 切到指定页并同步导航高亮。参数：key 页面键。返回：无。 */
void MainWindow::showPage(const QString &key)
{
    QWidget *page = pageWidget(key);
    if (page == nullptr)
    {
        return;
    }
    m_pages->setCurrentWidget(page);
    m_currentKey = key;
    m_nav->setActivePage(key);
}

/* 切页（按行号）。参数：index 页面行号，越界忽略。返回：无。 */
void MainWindow::selectPage(int index)
{
    /* 业务条件：行号超出页面表范围时忽略，避免截图脚本传错值时崩。 */
    if (index < 0 || index >= PAGE_COUNT)
    {
        return;
    }
    selectPage(QString::fromLatin1(PAGE_KEYS[index]));
}

/* 切页（按页键）。参数：key 页面键。返回：无。 */
void MainWindow::selectPage(const QString &key)
{
    showPage(key);
}

/* 切串口页子页。参数：index 子页行号，越界忽略。返回：无。 */
void MainWindow::selectSerialView(int index)
{
    /* 业务条件：串口页可能还没建（例如此时在 JOYINSIDE 页），先按需建出来。 */
    if (m_serialPage == nullptr)
    {
        pageWidget(QString::fromLatin1(PAGE_KEYS[0]));
    }
    if (m_serialPage == nullptr)
    {
        return;
    }
    m_serialPage->selectView(index);
}

/* 切换配色：换 token、写 settings.json、重设 QSS；页面不重建。 */
void MainWindow::selectPalette(const QString &key)
{
    applyPalette(key);
}

/* 应用配色。参数：key 配色名（旧名 dark/light 由 resolve 收敛）。返回：无。 */
void MainWindow::applyPalette(const QString &key)
{
    widgets::theme::Theme::instance()->setPalette(key);
    /* 写盘失败只放弃记忆，不影响本次切换（main.py:83-95）。 */
    widgets::theme::Theme::instance()->saveCurrentPalette();
    widgets::theme::Theme::instance()->apply();
    applyWindowChrome();
    update();
}

/* 当前页键。 */
QString MainWindow::currentPageKey() const
{
    return m_currentKey;
}

/* 写状态栏文字。参数：text 页面拼好的状态文字。返回：无。 */
void MainWindow::setStatus(const QString &text)
{
    statusBar()->showMessage(text);
}

/* 导航栏是否展开。 */
bool MainWindow::isSidebarVisible() const
{
    return m_sidebarVisible;
}

/* 展开或收起导航栏。参数：visible 为真展开、为假收起。返回：无。 */
void MainWindow::setSidebarVisible(bool visible)
{
    /* 业务条件：状态没变就直接返回，避免重复隐藏/显示打乱分栏尺寸。 */
    if (visible == m_sidebarVisible || m_nav == nullptr)
    {
        return;
    }
    /* 业务条件：展开导航会挤窄页面区；发送面板已展开且两块放不下时先收面板，
       面板拒绝收起（循环发送中）就放弃本次展开，页面区宽度保持原样 (FB-502，main.py:696-707)。 */
    if (visible && !sidebarFitsWithSendPanel() && !m_serialPage->setSendPanelVisible(false))
    {
        return;
    }
    m_sidebarVisible = visible;
    m_nav->setVisible(visible);
    m_rail->setExpanded(visible);
    /* 重新展开时按当前宽度再分一次，导航栏宽度不会被挤成最小。 */
    if (visible)
    {
        applyInitialSplit();
    }
}

/* 还原尺寸后最大化。参数：无。返回：无。 */
void MainWindow::applyInitialGeometry()
{
    QScreen *screen = QGuiApplication::primaryScreen();
    /* 业务条件：没有屏幕信息（极端 headless）时保持默认尺寸，不拦启动。 */
    if (screen == nullptr)
    {
        return;
    }
    const QSize screenSize = screen->geometry().size();
    const QSize normal = widgets::metrics::normalWindowSize(screenSize);
    /* 先摆好还原尺寸再最大化：否则点还原会回到畸形的初始矩形（main.py:121-123）。 */
    setGeometry(QRect(widgets::metrics::normalWindowPosition(screenSize, normal), normal));
    setWindowState(windowState() | Qt::WindowMaximized);
}

/* 按分栏实际宽度分配导航栏宽度：16%，不小于 208 像素；用户拖过之后不再覆盖。 */
void MainWindow::applyInitialSplit()
{
    /* 业务条件：用户拖过分隔条就保持他的尺寸，只在没拖过时按比例重算（main.py:835-837）。 */
    if (m_userAdjusted || m_split == nullptr)
    {
        return;
    }
    const int available = m_split->width();
    if (available < widgets::metrics::NAV_MIN_WIDTH + widgets::metrics::PAGE_MIN_WIDTH)
    {
        return;
    }
    const int navWidth = qMax(widgets::metrics::NAV_MIN_WIDTH,
                              int(available * widgets::metrics::NAV_RATIO));
    m_split->setSizes({navWidth, available - navWidth});
}

/*
 * 导航栏与发送面板能不能同时放下。
 * 参数：无。返回：真为放得下；串口页还没建或发送面板没展开时也算放得下。
 */
bool MainWindow::sidebarFitsWithSendPanel() const
{
    /* 业务条件：导航与发送面板并存才有宽度冲突，其余组合直接放行。 */
    if (m_serialPage == nullptr || !m_serialPage->isSendPanelVisible())
    {
        return true;
    }
    return m_serialPage->canShareWithSidebar();
}

/* 装快捷键。参数：无。返回：无。 */
void MainWindow::buildShortcuts()
{
    QShortcut *quit = new QShortcut(QKeySequence::Quit, this);
    connect(quit, &QShortcut::activated, this, &QWidget::close);
    QShortcut *fullScreen = new QShortcut(QKeySequence(Qt::Key_F11), this);
    connect(fullScreen, &QShortcut::activated, this, [this]()
    {
        /* 业务条件：已经全屏就回最大化，否则进全屏。 */
        if (isFullScreen())
        {
            showMaximized();
        }
        else
        {
            showFullScreen();
        }
    });
    QShortcut *sidebar = new QShortcut(QKeySequence(QStringLiteral("Ctrl+B")), this);
    connect(sidebar, &QShortcut::activated, this,
            [this]() { setSidebarVisible(!m_sidebarVisible); });
    QShortcut *nextPage = new QShortcut(QKeySequence(QStringLiteral("Ctrl+Tab")), this);
    connect(nextPage, &QShortcut::activated, this, [this]()
    {
        const int index = (m_currentKey == QString::fromLatin1(PAGE_KEYS[0])) ? 1 : 0;
        selectPage(index);
    });
}

/* 装右键菜单：折叠导航、切换配色、退出（页面自己的右键菜单不受影响）。 */
void MainWindow::buildContextMenu()
{
    QWidget *host = centralWidget();
    if (host == nullptr)
    {
        return;
    }
    host->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(host, &QWidget::customContextMenuRequested, this, [this, host](const QPoint &position)
    {
        QMenu menu(this);
        QAction *toggle = menu.addAction(m_sidebarVisible ? QStringLiteral("折叠导航栏")
                                                          : QStringLiteral("展开导航栏"));
        QMenu *palettes = menu.addMenu(QStringLiteral("配色"));
        QHash<QAction *, QString> paletteActions;
        for (const widgets::theme::PaletteInfo &info : widgets::theme::palettes())
        {
            const QString suffix = (info.mode == QStringLiteral("dark"))
                                       ? QStringLiteral("深")
                                       : QStringLiteral("浅");
            QAction *action = palettes->addAction(
                QStringLiteral("%1 · %2").arg(info.label, suffix));
            action->setCheckable(true);
            action->setChecked(info.key == widgets::theme::Theme::instance()->palette());
            paletteActions.insert(action, info.key);
        }
        QAction *quit = menu.addAction(QStringLiteral("退出"));
        QAction *picked = menu.exec(host->mapToGlobal(position));
        /* 业务条件：菜单被关掉（选中项为空）时什么都不做。 */
        if (picked == nullptr)
        {
            return;
        }
        if (picked == toggle)
        {
            setSidebarVisible(!m_sidebarVisible);
        }
        else if (picked == quit)
        {
            close();
        }
        else if (paletteActions.contains(picked))
        {
            selectPalette(paletteActions.value(picked));
        }
    });
}

/* 空闲预建：延迟启动，每拍建一个页面（main.py:757-768）。 */
void MainWindow::schedulePendingPages()
{
    m_prefetch = new QTimer(this);
    m_prefetch->setSingleShot(true);
    m_prefetch->setInterval(PREFETCH_DELAY_MS);
    connect(m_prefetch, &QTimer::timeout, this, &MainWindow::buildPendingPages);
    m_prefetch->start();
}

/* 预建一拍：建一个页面，还有剩就 50 毫秒后再来一拍。 */
void MainWindow::buildPendingPages()
{
    /* 业务条件：全部建完就不再排下一拍。 */
    if (m_pendingKeys.isEmpty())
    {
        return;
    }
    pageWidget(m_pendingKeys.first());
    QTimer::singleShot(PREFETCH_INTERVAL_MS, this, &MainWindow::buildPendingPages);
}

/* 按当前深浅设置原生标题栏；深浅没变就不重复调。 */
void MainWindow::applyWindowChrome()
{
    const bool dark = (widgets::theme::Theme::instance()->mode() == QStringLiteral("dark"));
    /* 业务条件：首次设置，或深浅模式确实变了才调 Win32，避开同色系换配色的白花开销。 */
    if (m_chromeApplied && m_chromeDark == dark)
    {
        return;
    }
    m_chromeApplied = true;
    m_chromeDark = dark;
    setNativeTitleBarDark(winId(), dark);
}

/* 窗口尺寸变化：第一次拿到真实宽度时按 16% 分发导航栏宽度；缩到 1200 以下收导航 (FB-480)。 */
void MainWindow::resizeEvent(QResizeEvent *event)
{
    QMainWindow::resizeEvent(event);
    applyInitialSplit();
    /* 业务条件：导航展开、发送面板也展开且窗口被拖窄到放不下时，先保留发送/停止区域，
       把导航收进细轨 (serial_page.py:3058-3065)。 */
    if (m_sidebarVisible && m_nav != nullptr && !sidebarFitsWithSendPanel())
    {
        setSidebarVisible(false);
    }
}

/* 关窗：停预建定时器，再让各页面释放资源。参数：event 关闭事件。返回：无。 */
void MainWindow::closeEvent(QCloseEvent *event){
    /* 业务条件：预建定时器还活着就先停掉，避免关窗过程中又建出一个页面。 */
    if (m_prefetch != nullptr)
    {
        m_prefetch->stop();
    }
    for (QWidget *page : m_builtPages)
    {
        const QMetaObject *meta = page->metaObject();
        /* 业务条件：页面没提供 shutdown() 就跳过（例如占位页），不当作错误。 */
        if (meta->indexOfMethod("shutdown()") >= 0)
        {
            QMetaObject::invokeMethod(page, "shutdown", Qt::DirectConnection);
        }
    }
    QMainWindow::closeEvent(event);
}
