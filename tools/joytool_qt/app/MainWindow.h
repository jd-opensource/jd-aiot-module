#pragma once

#include <QHash>
#include <QMainWindow>
#include <QString>
#include <QStringList>

class QLabel;
class QResizeEvent;
class QSplitter;
class QStackedWidget;
class QTimer;

namespace widgets
{
class NavBar;
class ToggleRail;
}

namespace pages
{
class SerialPage;
}

/*
 * 主窗口外壳：左侧细轨 + 导航栏、右侧页面栈、底部状态栏。
 * 职责：窗口尺寸与最大化、页面按需构建与切换、配色应用与记忆、状态栏、快捷键与右键菜单。
 * 页面内容在 ui/pages/ 下按页实现，本文件只负责外壳；自绘公共控件在 ui/widgets/。
 * 功能依据：Python 版 main.py 全文与 theme.py 全文（基线 FB-451..512）。
 */
class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    /* 构造主窗口：读配色 → 建外壳 → 建首屏页面 → 排空闲预建。parent 用法同 QMainWindow。 */
    explicit MainWindow(QWidget *parent = nullptr);

    /* 切到指定页面，行号 0 是串口助手、1 是 JOYINSIDE；越界忽略。供自动截图与验收脚本用。 */
    void selectPage(int index);
    /* 按页键切页（serial / cloud）；键非法时什么都不做。 */
    void selectPage(const QString &key);
    /* 切到串口页的指定子页（0..4）；越界忽略。供自动截图与验收脚本用。 */
    void selectSerialView(int index);

    /* 切换配色并写进 settings.json；页面不重建，运行状态保留。 */
    void selectPalette(const QString &key);
    /* 当前页键。 */
    QString currentPageKey() const;

    /* 写底部状态栏文字：页面共用的唯一出口，对齐 main.py:630-638 的 set_status。 */
    void setStatus(const QString &text);

    /* 导航栏当前是否展开。 */
    bool isSidebarVisible() const;
    /* 展开或收起导航栏；收起后页面区占满细轨右侧全宽。 */
    void setSidebarVisible(bool visible);

protected:
    /* 关窗：先停预建定时器，再让各页面释放资源，最后交给 Qt 销毁。 */
    void closeEvent(QCloseEvent *event) override;
    /* 首次拿到真实宽度时按 16% 分发导航栏宽度，之后不再覆盖用户拖动结果。 */
    void resizeEvent(QResizeEvent *event) override;

private:
    /* 造主体：左侧细轨 + 分栏（导航栏 / 页面区）。 */
    QWidget *buildBody();
    /* 造页面区容器，页面统一塞进它的页面栈。 */
    QWidget *buildPageHost();
    /* 造底部状态栏：左侧提示文字，右侧串口数量。 */
    void buildStatusBar();

    /* 按页键取页面控件，未建过就先建出来；键非法返回 nullptr。 */
    QWidget *pageWidget(const QString &key);
    /* 切到指定页并同步导航高亮；页面未建时先按需建。 */
    void showPage(const QString &key);
    /* 空闲预建：每拍建一个还没建的页面，建完不再排下一拍。 */
    void buildPendingPages();
    /* 首屏之后延迟启动预建，避免启动阶段多等一次建页耗时。 */
    void schedulePendingPages();

    /* 应用配色：换 token、写 settings.json、重设 QSS 与字体；页面不重建。 */
    void applyPalette(const QString &key);
    /* 读上次配色（含命令行 --theme 覆盖，覆盖不写文件）。 */
    void restorePalette();
    /* 按当前深浅设置原生标题栏（只在深浅变化时调一次）。 */
    void applyWindowChrome();

    /* 还原尺寸后最大化，并为分栏定初始宽度（导航占 16%）。 */
    void applyInitialGeometry();
    /* 按分栏实际宽度算导航栏宽度（16%，不小于 208 像素）；用户拖过分隔条后不再覆盖。 */
    void applyInitialSplit();
    /* 导航栏与发送面板能不能同时放下；串口页没展开发送面板时恒为真 (FB-480)。返回：真为放得下。 */
    bool sidebarFitsWithSendPanel() const;
    /* 装快捷键：Ctrl+Q 退出、F11 全屏、Ctrl+B 折叠/展开导航。 */
    void buildShortcuts();
    /* 装右键菜单：折叠导航、切换配色、退出。 */
    void buildContextMenu();

    widgets::NavBar *m_nav = nullptr;          /* 左侧导航栏：品牌区 + 两项页面 + 配色按钮 */
    widgets::ToggleRail *m_rail = nullptr;     /* 左侧 34 像素细轨，折叠后仍可展开 */
    QSplitter *m_split = nullptr;              /* 导航栏与页面区的可拖动分栏 */
    QStackedWidget *m_pages = nullptr;         /* 页面栈，行号与导航项一一对应 */
    pages::SerialPage *m_serialPage = nullptr;  /* 串口助手页，供验收脚本切子页 */
    QLabel *m_portCount = nullptr;             /* 状态栏右侧串口数量 */
    QTimer *m_prefetch = nullptr;              /* 空闲预建定时器，关窗时取消 */
    QHash<QString, QWidget *> m_builtPages;    /* 已经建好的页面 */
    QStringList m_pendingKeys;                 /* 还没建的页面键，按顺序补建 */
    QString m_currentKey;                      /* 当前页键 */
    bool m_userAdjusted = false;               /* 用户是否拖过分隔条：拖过就不再按比例改宽 */
    bool m_sidebarVisible = true;              /* 导航栏是否展开 */
    bool m_chromeApplied = false;              /* 原生标题栏是否已按配色设过 */
    bool m_chromeDark = true;                  /* 上次设置时是否是深色，深浅没变就不重复调 */
};
