#pragma once

/*
 * 主窗口外壳的导航部件（对应 Python 版 main.py 的 BrandMark / NavButton / PaletteButton
 * 与左侧细轨）。
 * 职责：品牌区（标记 + 疏排标题 + 副标题）、页面导航项（选中竖条/悬停）、配色按钮与
 *       配色菜单、34 像素展开收起细轨、还原窗口尺寸计算。
 * 入口：NavBar / ToggleRail / BrandMark / PaletteButton 的构造与语义方法。
 * 数据方向：NavBar.pageRequested(key) ──► MainWindow 切页；PaletteButton.palettePicked(key)
 *           ──► MainWindow 换配色；两者都不直接持有页面对象。
 */

#include <QColor>
#include <QFont>
#include <QPoint>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QWidget>

class QMenu;
class QPainter;

namespace widgets
{
/* 窗口尺寸与分栏常量，取值对齐 main.py:27-48。 */
namespace metrics
{
constexpr int WINDOW_MIN_WIDTH = 1180;    // 窗口最小宽度（像素）
constexpr int WINDOW_MIN_HEIGHT = 740;    // 窗口最小高度（像素）
/* 导航栏与发送面板并存所需的最小窗宽：细轨 34 + 手柄 6 + 导航 208 + 日志 340 + 手柄 6 +
   发送面板 520 + 页面左右外边距 32 = 1146，取 1200 留余量；必须大于 WINDOW_MIN_WIDTH，
   否则「展开发送面板时收起导航」在最小窗口下永远不触发 (serial_page.py:2368-2378)。 */
constexpr int SIDEBAR_SHARE_MIN_WIDTH = 1200;

/* 窗口宽够同时放下导航栏与发送面板：真为够、假为放不下 (FB-480)。 */
bool canShareSidebarWidth(int windowWidth);
constexpr double NORMAL_WIDTH_RATIO = 0.72;    // 还原态窗宽占屏幕宽的比例
constexpr double NORMAL_HEIGHT_RATIO = 0.70;   // 还原态窗高占屏幕高的比例
constexpr int NORMAL_WIDTH_MAX = 1500;    // 还原态窗宽上限
constexpr int NORMAL_HEIGHT_MAX = 960;    // 还原态窗高上限
constexpr double NAV_RATIO = 0.16;        // 导航栏占分栏宽度的比例
constexpr int NAV_MIN_WIDTH = 208;        // 导航栏最小宽度
constexpr int PAGE_MIN_WIDTH = 620;       // 页面区最小宽度
constexpr int RAIL_WIDTH = 34;            // 左侧细轨宽度
constexpr int INDICATOR_WIDTH = 3;        // 导航选中项左侧竖条宽度
constexpr int BRAND_MARK_SIZE = 26;       // 品牌标记方块边长
constexpr int BRAND_TRACKING = 2;         // 品牌标题额外字距（像素）
constexpr int BRAND_TITLE_MAX = 15;       // 品牌标题起始字号（磅）
constexpr int BRAND_TITLE_MIN = 10;       // 品牌标题最小字号（磅）

/* 还原态窗口尺寸：屏幕比例与上下限、最小尺寸的夹取（main.py:98-110）。 */
QSize normalWindowSize(const QSize &screen);
/* 还原态窗口位置：水平居中、垂直取屏幕高 1/3 处（main.py:124-129）。 */
QPoint normalWindowPosition(const QSize &screen, const QSize &windowSize);
}

/* 品牌区：圆角主色方块内一条信号跳变折线 + 疏排标题 + 弱化副标题。 */
class BrandMark : public QWidget
{
    Q_OBJECT

public:
    /* 造品牌区，parent 交给 Qt 管生命周期。 */
    explicit BrandMark(QWidget *parent = nullptr);

    /* 按可用宽度选出的标题字号（磅）：从 15 磅逐级试到 10 磅。 */
    int fittedTitlePointSize(int widgetWidth) const;
    /* 当前实际使用的标题字号。 */
    int titlePointSize() const;

    /* 品牌区高度：标记方块与两行文字取高者再加内边距。 */
    QSize sizeHint() const override;

protected:
    /* 画标记方块、折线、疏排标题与副标题。 */
    void paintEvent(QPaintEvent *event) override;

private:
    /* 逐字绘制并加宽字距，做出疏排艺术字效果（main.py:509-524）。 */
    void drawTrackedText(QPainter *painter, int x, int centerY, const QString &text,
                         const QFont &font, const QColor &color) const;

    int m_titlePointSize;  // 当前标题字号，随导航栏宽度变化
};

/* 单个导航项：选中时高亮底色 + 左侧 3 像素竖条，悬停时只有浅底。 */
class NavItem : public QWidget
{
    Q_OBJECT

public:
    /* 造导航项：key 是页面键，label 是显示文字，parent 交给 Qt。 */
    NavItem(const QString &key, const QString &label, QWidget *parent = nullptr);

    /* 页面键。 */
    QString key() const;
    /* 显示文字。 */
    QString label() const;
    /* 是否为当前页。 */
    bool isActive() const;
    /* 设置选中态。 */
    void setActive(bool active);
    /* 鼠标是否停在上面（供测试断言悬停态）。 */
    bool isHovered() const;

    /* 选中竖条颜色 token；未选中返回空串（不画竖条）。 */
    QString indicatorColor() const;
    /* 选中竖条宽度（像素）。 */
    int indicatorWidth() const;

signals:
    /* 被点击。 */
    void clicked(const QString &key);

protected:
    /* 画选中/悬停底色、左侧竖条与文字。 */
    void paintEvent(QPaintEvent *event) override;
    /* 移入：浅底 + 文字转正文色。 */
    void enterEvent(QEnterEvent *event) override;
    /* 移出：恢复无底、文字转弱色。 */
    void leaveEvent(QEvent *event) override;
    /* 左键单击切页。 */
    void mousePressEvent(QMouseEvent *event) override;
    /* 空格或回车等同点击。 */
    void keyPressEvent(QKeyEvent *event) override;

private:
    QString m_key;      // 页面键
    QString m_label;    // 导航文字
    bool m_active;      // 是否当前页
    bool m_hover;       // 鼠标是否停在上面
};

/* 配色按钮：主色小方块 + 当前配色中文名 + ▾，点击在按钮上方弹出配色菜单。 */
class PaletteButton : public QWidget
{
    Q_OBJECT

public:
    /* 造配色按钮，parent 交给 Qt。 */
    explicit PaletteButton(QWidget *parent = nullptr);

    /* 按钮上显示的配色名。 */
    QString labelText() const;
    /* 建配色菜单：每次重建，菜单颜色取自建立时的配色。调用方负责 release。 */
    QMenu *createMenu(QWidget *menuParent);
    /* 菜单 10 项的文案（"中文名 · 深/浅"），供测试与截图核对顺序。 */
    QStringList menuLabels() const;

signals:
    /* 选中某个配色。 */
    void palettePicked(const QString &key);

protected:
    /* 画小方块、配色名与右端箭头；悬停加浅底。 */
    void paintEvent(QPaintEvent *event) override;
    /* 点击在按钮上方弹出菜单。 */
    void mousePressEvent(QMouseEvent *event) override;
    /* 移入加浅底。 */
    void enterEvent(QEnterEvent *event) override;
    /* 移出取消浅底。 */
    void leaveEvent(QEvent *event) override;

private:
    bool m_hover;  // 鼠标是否停在按钮上
};

/* 导航栏：品牌区 + 分隔线 + 页面导航项 + 底部配色按钮。 */
class NavBar : public QWidget
{
    Q_OBJECT

public:
    /* 造导航栏并装好两项导航（串口助手 / JOYINSIDE），parent 交给 Qt。 */
    explicit NavBar(QWidget *parent = nullptr);

    /* 全部导航项，顺序与页面栈行号一致。 */
    QVector<NavItem *> items() const;
    /* 取第 index 个导航项，越界返回 nullptr。 */
    NavItem *itemAt(int index) const;
    /* 当前页键；未选中时为空串。 */
    QString activeKey() const;
    /* 按页键同步高亮；键不认识时全部取消选中。 */
    void setActivePage(const QString &key);
    /* 底部配色按钮。 */
    PaletteButton *paletteButton() const;

signals:
    /* 请求切到某页。 */
    void pageRequested(const QString &key);
    /* 请求换配色。 */
    void palettePicked(const QString &key);

private:
    QVector<NavItem *> m_items;   // 两项导航
    PaletteButton *m_palette;     // 底部配色按钮
    QString m_activeKey;          // 当前页键
};

/* 左侧 34 像素细轨：只有一个展开/收起按钮，导航收起后是重新展开的唯一入口。 */
class ToggleRail : public QWidget
{
    Q_OBJECT

public:
    /* 造细轨，parent 交给 Qt。 */
    explicit ToggleRail(QWidget *parent = nullptr);

    /* 导航栏当前是否展开。 */
    bool expanded() const;
    /* 设置展开状态，按钮文字在 ◀ 与 ☰ 之间切换。 */
    void setExpanded(bool expanded);
    /* 按钮文字：展开态 ◀、收起态 ☰。 */
    QString glyph() const;

signals:
    /* 请求在展开与收起之间翻转。 */
    void toggleRequested();

protected:
    /* 画细轨底色与按钮文字。 */
    void paintEvent(QPaintEvent *event) override;
    /* 点击翻转。 */
    void mousePressEvent(QMouseEvent *event) override;
    /* 空格或回车等同点击。 */
    void keyPressEvent(QKeyEvent *event) override;

private:
    bool m_expanded;  // 导航栏是否展开
};
}
