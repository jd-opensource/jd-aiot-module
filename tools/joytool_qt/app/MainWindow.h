#pragma once

#include <QMainWindow>

class QListWidget;
class QStackedWidget;

namespace pages
{
class SerialPage;
}

/*
 * 主窗口外壳：左侧导航栏 + 右侧页面栈 + 底部状态栏。
 * 页面内容在 ui/pages/ 下按页实现，本文件只负责导航、页面栈与状态栏。
 */
class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    /* 构造主窗口：搭出导航、页面栈与状态栏，parent 用法同 QMainWindow */
    explicit MainWindow(QWidget *parent = nullptr);

    /* 切到指定页面，行号 0 是串口助手、1 是 JOYINSIDE；越界忽略。供自动截图与验收脚本用。 */
    void selectPage(int index);
    /* 切到串口页的指定子页（0..4）；越界忽略。供自动截图与验收脚本用。 */
    void selectSerialView(int index);

private:
    /* 造出左侧导航栏（品牌标题 + 导航列表），返回可直接塞进分栏的控件 */
    QWidget *buildNavigationPanel();
    /* 造出右侧页面栈，页的顺序与导航行号一一对应 */
    QWidget *buildPageStack();
    /* 搭底部状态栏：左侧提示文字，右侧显示当前枚举到的串口数量 */
    void buildStatusBar();

    QListWidget *navigation = nullptr;  /* 左侧导航列表，选中行决定右侧显示哪一页 */
    QStackedWidget *pages = nullptr;    /* 右侧页面栈，索引与导航行号相同 */
    pages::SerialPage *serialPage = nullptr;  /* 串口助手页，供验收脚本切子页 */
};
