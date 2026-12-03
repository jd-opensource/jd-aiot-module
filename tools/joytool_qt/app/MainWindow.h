#pragma once

#include <QMainWindow>

class QListWidget;
class QStackedWidget;

/*
 * 主窗口外壳：左侧导航栏 + 右侧页面栈 + 底部状态栏。
 * Gate 0 只搭骨架，页面内容留空，用来验证工具链、主题与串口模块能否正常起来。
 */
class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    /* 构造主窗口：搭出导航、页面栈与状态栏，parent 用法同 QMainWindow */
    explicit MainWindow(QWidget *parent = nullptr);

private:
    /* 造出左侧导航栏（品牌标题 + 导航列表），返回可直接塞进分栏的控件 */
    QWidget *buildNavigationPanel();
    /* 造出右侧页面栈，页的顺序与导航行号一一对应 */
    QWidget *buildPageStack();
    /* 搭底部状态栏：左侧提示文字，右侧显示当前枚举到的串口数量 */
    void buildStatusBar();
    /* 造一个占位页，title 是页面中央显示的文字 */
    QWidget *createPlaceholderPage(const QString &title);

    QListWidget *navigation = nullptr;  /* 左侧导航列表，选中行决定右侧显示哪一页 */
    QStackedWidget *pages = nullptr;    /* 右侧页面栈，索引与导航行号相同 */
};
