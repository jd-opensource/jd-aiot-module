#include "nav_bar.h"

#include "controls.h"
#include "theme.h"

#include <QAction>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPair>
#include <QPainter>
#include <QPainterPath>
#include <QVBoxLayout>

namespace widgets
{
namespace
{
/* 品牌文字，取值对齐 main.py:24-25。 */
const char *const APP_NAME = "JOYTOOL";
const char *const APP_TAGLINE = "设备调试中心";
/* 品牌标记方块内折线的内边距与线宽（main.py:44-45）。 */
constexpr int PULSE_PAD = 6;
constexpr int PULSE_WIDTH = 2;
/* 折线相对坐标（main.py:47-48）：0~1 的 x 与 y 交替排列。 */
const double PULSE_SHAPE[] = {0.0, 0.62, 0.22, 0.62, 0.34, 0.26, 0.5, 0.78,
                              0.64, 0.42, 0.78, 0.42, 1.0, 0.42};
/* 导航项高度按文字行高加两倍上下内边距算，与 main.py:154 一致。 */
constexpr int NAV_ITEM_PADDING_Y = 8;
/* 配色按钮里小色块的边长（main.py:306）。 */
constexpr int SWATCH_SIZE = 12;
/* 配色菜单里深浅后缀（main.py:331）。 */
const char *const MODE_DARK = "深";
const char *const MODE_LIGHT = "浅";
}

namespace metrics
{
/* 还原态窗口尺寸：屏幕比例，夹在最小尺寸与上限之间。 */
QSize normalWindowSize(const QSize &screen)
{
    const int width = qMax(WINDOW_MIN_WIDTH,
                           qMin(NORMAL_WIDTH_MAX, int(screen.width() * NORMAL_WIDTH_RATIO)));
    const int height = qMax(WINDOW_MIN_HEIGHT,
                            qMin(NORMAL_HEIGHT_MAX, int(screen.height() * NORMAL_HEIGHT_RATIO)));
    return QSize(width, height);
}

/* 还原态窗口位置：水平居中、垂直取屏幕高 1/3 处。 */
QPoint normalWindowPosition(const QSize &screen, const QSize &windowSize)
{
    const int x = qMax(0, (screen.width() - windowSize.width()) / 2);
    const int y = qMax(0, (screen.height() - windowSize.height()) / 3);
    return QPoint(x, y);
}

/* 窗口宽够同时放下导航栏与发送面板。参数：windowWidth 主窗口当前宽度（像素）。返回：真为够。 */
bool canShareSidebarWidth(int windowWidth)
{
    return windowWidth >= SIDEBAR_SHARE_MIN_WIDTH;
}
}

/*
 * 造品牌区。
 * 参数：parent 父控件。
 * 返回：无。
 */
BrandMark::BrandMark(QWidget *parent)
    : QWidget(parent)
    , m_titlePointSize(metrics::BRAND_TITLE_MAX)
{
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    connect(theme::Theme::instance(), &theme::Theme::changed, this, [this]()
    {
        m_titlePointSize = 0;
        update();
    });
}

/* 品牌区高度：标记方块与两行文字取高者，再加内边距。 */
QSize BrandMark::sizeHint() const
{
    const QFontMetrics titleMetrics(theme::uiFont(metrics::BRAND_TITLE_MAX, true));
    const QFontMetrics tagMetrics(theme::uiFont(theme::FS_XS));
    const int textHeight = titleMetrics.height() + 2 * theme::SP_XS + tagMetrics.height();
    const int height = qMax(metrics::BRAND_MARK_SIZE, textHeight) + 2 * theme::SP_SM;
    return QSize(0, height);
}

/* 按可用宽度选标题字号：从 15 磅逐级试到 10 磅。 */
int BrandMark::fittedTitlePointSize(int widgetWidth) const
{
    const int room = widgetWidth - 2 * theme::SP_SM - metrics::BRAND_MARK_SIZE - theme::SP_SM;
    const QString title = QString::fromLatin1(APP_NAME);
    for (int size = metrics::BRAND_TITLE_MAX; size >= metrics::BRAND_TITLE_MIN; --size)
    {
        const QFontMetrics probe(theme::uiFont(size, true));
        int need = metrics::BRAND_TRACKING * title.size();
        for (const QChar &character : title)
        {
            need += probe.horizontalAdvance(character);
        }
        /* 业务条件：这个字号排得下就采用；放不下继续试更小的字号。 */
        if (need <= room)
        {
            return size;
        }
    }
    return metrics::BRAND_TITLE_MIN;
}

/* 当前标题字号。 */
int BrandMark::titlePointSize() const
{
    return m_titlePointSize;
}

/* 逐字绘制并加宽字距。 */
void BrandMark::drawTrackedText(QPainter *painter, int x, int centerY, const QString &text,
                                const QFont &font, const QColor &color) const
{
    painter->setFont(font);
    painter->setPen(color);
    const QFontMetrics metrics(font);
    int cursor = x;
    for (const QChar &character : text)
    {
        painter->drawText(QPoint(cursor, centerY + metrics.ascent() / 2), QString(character));
        cursor += metrics.horizontalAdvance(character) + metrics::BRAND_TRACKING;
    }
}

/* 画标记方块、折线、疏排标题与副标题。 */
void BrandMark::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event)
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.fillRect(rect(), QColor(theme::getColor(QStringLiteral("nav_bg"))));
    const int pad = theme::SP_SM;
    const int markSize = metrics::BRAND_MARK_SIZE;
    /* 标题字号跟着导航栏宽度走：拖窄时自动缩小，不会出现半个字母被切掉。 */
    const int fitted = fittedTitlePointSize(width());
    if (fitted != m_titlePointSize)
    {
        m_titlePointSize = fitted;
    }
    QPainterPath markPath;
    markPath.addRoundedRect(QRectF(pad, pad, markSize, markSize), theme::RADIUS_MD,
                            theme::RADIUS_MD);
    painter.fillPath(markPath, QColor(theme::getColor(QStringLiteral("accent"))));

    painter.setPen(QPen(QColor(theme::getColor(QStringLiteral("accent_fg"))), PULSE_WIDTH,
                        Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    const double inner = markSize - 2 * PULSE_PAD;
    QPolygonF pulse;
    for (int index = 0; index < int(sizeof(PULSE_SHAPE) / sizeof(PULSE_SHAPE[0])); index += 2)
    {
        pulse << QPointF(pad + PULSE_PAD + PULSE_SHAPE[index] * inner,
                         pad + PULSE_PAD + PULSE_SHAPE[index + 1] * inner);
    }
    painter.drawPolyline(pulse);

    const QFont titleFont = theme::uiFont(m_titlePointSize, true);
    const QFont tagFont = theme::uiFont(theme::FS_XS);
    const QFontMetrics titleMetrics(titleFont);
    const QFontMetrics tagMetrics(tagFont);
    const int textX = pad + markSize + theme::SP_SM;
    const int titleCenterY = pad + markSize / 2 - theme::SP_XS / 2;
    drawTrackedText(&painter, textX, titleCenterY, QString::fromLatin1(APP_NAME), titleFont,
                    QColor(theme::getColor(QStringLiteral("text"))));
    const int tagCenterY = titleCenterY + titleMetrics.height() / 2 + theme::SP_XS
                           + tagMetrics.height() / 2;
    painter.setFont(tagFont);
    painter.setPen(QColor(theme::getColor(QStringLiteral("faint"))));
    painter.drawText(QPoint(textX, tagCenterY + tagMetrics.ascent() / 2),
                     QString::fromUtf8(APP_TAGLINE));
}

/*
 * 造导航项。
 * 参数：key 页面键；label 显示文字；parent 父控件。
 * 返回：无。
 */
NavItem::NavItem(const QString &key, const QString &label, QWidget *parent)
    : QWidget(parent)
    , m_key(key)
    , m_label(label)
    , m_active(false)
    , m_hover(false)
{
    setFocusPolicy(Qt::StrongFocus);
    setCursor(Qt::PointingHandCursor);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    const QFontMetrics metrics(font());
    setFixedHeight(metrics.height() + 2 * NAV_ITEM_PADDING_Y);
    connect(theme::Theme::instance(), &theme::Theme::changed, this,
            [this]()
            {
                const QFontMetrics updated(font());
                setFixedHeight(updated.height() + 2 * NAV_ITEM_PADDING_Y);
                update();
            });
}

/* 页面键。 */
QString NavItem::key() const
{
    return m_key;
}

/* 显示文字。 */
QString NavItem::label() const
{
    return m_label;
}

/* 是否当前页。 */
bool NavItem::isActive() const
{
    return m_active;
}

/* 设置选中态。 */
void NavItem::setActive(bool active)
{
    m_active = active;
    update();
}

/* 鼠标是否停在上面。 */
bool NavItem::isHovered() const
{
    return m_hover;
}

/* 选中竖条颜色 token。 */
QString NavItem::indicatorColor() const
{
    return m_active ? QStringLiteral("accent") : QString();
}

/* 选中竖条宽度。 */
int NavItem::indicatorWidth() const
{
    return metrics::INDICATOR_WIDTH;
}

/* 画选中/悬停底色、竖条与文字。 */
void NavItem::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event)
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    /* 三态底色：选中 nav_active、悬停 elevated、常规不填（透出导航栏底色）。 */
    QString fillKey;
    if (m_active)
    {
        fillKey = QStringLiteral("nav_active");
    }
    else if (m_hover)
    {
        fillKey = QStringLiteral("elevated");
    }
    if (!fillKey.isEmpty())
    {
        QPainterPath path;
        path.addRoundedRect(QRectF(rect()), theme::RADIUS_MD, theme::RADIUS_MD);
        painter.fillPath(path, QColor(theme::getColor(fillKey)));
    }
    const QFontMetrics fontMetrics(font());
    /* 业务条件：选中时在左边缘画竖条；竖条上下留白按文字行高居中，形如书签。 */
    if (m_active)
    {
        const int inset = qMax(3, (height() - fontMetrics.height()) / 2);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(theme::getColor(QStringLiteral("accent"))));
        painter.drawRoundedRect(
            QRectF(0, inset, metrics::INDICATOR_WIDTH, height() - inset),
            metrics::INDICATOR_WIDTH / 2.0, metrics::INDICATOR_WIDTH / 2.0);
    }
    const QString textKey = (m_active || m_hover) ? QStringLiteral("text")
                                                  : QStringLiteral("muted");
    painter.setPen(QColor(theme::getColor(textKey)));
    painter.setFont(font());
    painter.drawText(QRect(theme::SP_MD, 0, width() - theme::SP_MD, height()),
                     Qt::AlignVCenter | Qt::AlignLeft, m_label);
}

/* 移入：加浅底。 */
void NavItem::enterEvent(QEnterEvent *event)
{
    QWidget::enterEvent(event);
    m_hover = true;
    update();
}

/* 移出：取消浅底。 */
void NavItem::leaveEvent(QEvent *event)
{
    QWidget::leaveEvent(event);
    m_hover = false;
    update();
}

/* 左键单击切页。 */
void NavItem::mousePressEvent(QMouseEvent *event)
{
    Q_UNUSED(event)
    emit clicked(m_key);
}

/* 空格或回车切页。 */
void NavItem::keyPressEvent(QKeyEvent *event)
{
    /* 业务条件：只接空格与回车，其余按键交给基类，避免吞掉 Tab 焦点切换。 */
    if (event->key() == Qt::Key_Space || event->key() == Qt::Key_Return
        || event->key() == Qt::Key_Enter)
    {
        emit clicked(m_key);
        return;
    }
    QWidget::keyPressEvent(event);
}

/*
 * 造配色按钮。
 * 参数：parent 父控件。
 * 返回：无。
 */
PaletteButton::PaletteButton(QWidget *parent)
    : QWidget(parent)
    , m_hover(false)
{
    setCursor(Qt::PointingHandCursor);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setFocusPolicy(Qt::StrongFocus);
    /* 高度按文字行高加两倍内边距算，与导航项保持同一节奏（main.py:269）。 */
    const QFontMetrics fontMetrics(theme::uiFont(theme::FS_SM));
    setFixedHeight(fontMetrics.height() + 2 * theme::SP_SM);
    connect(theme::Theme::instance(), &theme::Theme::changed, this,
            [this]()
            {
                const QFontMetrics updated(theme::uiFont(theme::FS_SM));
                setFixedHeight(updated.height() + 2 * theme::SP_SM);
                update();
            });
}

/* 按钮上显示的配色名。 */
QString PaletteButton::labelText() const
{
    return theme::Theme::instance()->label();
}

/* 菜单 10 项文案。 */
QStringList PaletteButton::menuLabels() const
{
    QStringList labels;
    for (const theme::PaletteInfo &info : theme::palettes())
    {
        const QString suffix = (info.mode == QStringLiteral("dark"))
                                   ? QString::fromUtf8(MODE_DARK)
                                   : QString::fromUtf8(MODE_LIGHT);
        labels << QStringLiteral("%1 · %2").arg(info.label, suffix);
    }
    return labels;
}

/* 建配色菜单：每次重建，菜单颜色取自建立时的配色。 */
QMenu *PaletteButton::createMenu(QWidget *menuParent)
{
    QMenu *menu = new QMenu(menuParent);
    menu->setObjectName(QStringLiteral("paletteMenu"));
    menu->setFont(theme::uiFont(theme::FS_SM));
    for (const theme::PaletteInfo &info : theme::palettes())
    {
        const QString suffix = (info.mode == QStringLiteral("dark"))
                                   ? QString::fromUtf8(MODE_DARK)
                                   : QString::fromUtf8(MODE_LIGHT);
        QAction *action = menu->addAction(QStringLiteral("%1 · %2").arg(info.label, suffix));
        action->setData(info.key);
        action->setCheckable(true);
        action->setChecked(info.key == theme::Theme::instance()->palette());
        connect(action, &QAction::triggered, this,
                [this, key = info.key]() { emit palettePicked(key); });
    }
    return menu;
}

/* 画小方块、配色名与右端箭头。 */
void PaletteButton::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event)
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    /* 业务条件：只在悬停时画浅底，常规态与导航栏底色融为一体。 */
    if (m_hover)
    {
        QPainterPath path;
        path.addRoundedRect(QRectF(rect()), theme::RADIUS_MD, theme::RADIUS_MD);
        painter.fillPath(path, QColor(theme::getColor(QStringLiteral("elevated"))));
    }
    const int middle = height() / 2;
    QPainterPath swatch;
    swatch.addRoundedRect(QRectF(theme::SP_MD, middle - SWATCH_SIZE / 2.0, SWATCH_SIZE,
                                 SWATCH_SIZE),
                          theme::RADIUS_SM, theme::RADIUS_SM);
    painter.fillPath(swatch, QColor(theme::getColor(QStringLiteral("accent"))));
    painter.setPen(QColor(theme::getColor(QStringLiteral("muted"))));
    painter.setFont(theme::uiFont(theme::FS_SM));
    painter.drawText(QRect(theme::SP_MD + SWATCH_SIZE + theme::SP_SM, 0, width(), height()),
                     Qt::AlignVCenter | Qt::AlignLeft, labelText());
    painter.setPen(QColor(theme::getColor(QStringLiteral("faint"))));
    painter.drawText(QRect(0, 0, width() - theme::SP_MD, height()),
                     Qt::AlignVCenter | Qt::AlignRight, QStringLiteral("▾"));
}

/* 点击在按钮上方弹出菜单。 */
void PaletteButton::mousePressEvent(QMouseEvent *event)
{
    Q_UNUSED(event)
    QMenu *menu = createMenu(this);
    /* 业务条件：菜单往上弹，避免贴底按钮弹出后超出窗口底部（main.py:356-357）。 */
    const QPoint anchor = mapToGlobal(QPoint(0, 0));
    menu->exec(QPoint(anchor.x(), anchor.y() - menu->sizeHint().height()));
    menu->deleteLater();
}

/* 移入加浅底。 */
void PaletteButton::enterEvent(QEnterEvent *event)
{
    QWidget::enterEvent(event);
    m_hover = true;
    update();
}

/* 移出取消浅底。 */
void PaletteButton::leaveEvent(QEvent *event)
{
    QWidget::leaveEvent(event);
    m_hover = false;
    update();
}

/*
 * 造导航栏。
 * 参数：parent 父控件。
 * 返回：无。
 */
NavBar::NavBar(QWidget *parent)
    : QWidget(parent)
    , m_palette(nullptr)
{
    setObjectName(QStringLiteral("navigationPanel"));
    /* 普通 QWidget 默认不画样式表里的背景色：不打开这个属性，导航栏在导航项之间会露出窗口底色。 */
    setAttribute(Qt::WA_StyledBackground, true);
    QVBoxLayout *layout = new QVBoxLayout(this);
    layout->setContentsMargins(theme::SP_SM, theme::SP_MD, theme::SP_SM, theme::SP_SM);
    layout->setSpacing(theme::SP_XS);
    layout->addWidget(new BrandMark(this));
    layout->addWidget(separator(Qt::Horizontal, this));
    /* 导航项顺序即页面栈行号：串口助手、JOYINSIDE（main.py:58）。 */
    const QVector<QPair<QString, QString>> entries = {
        {QStringLiteral("serial"), QStringLiteral("串口助手")},
        {QStringLiteral("cloud"), QStringLiteral("JOYINSIDE")},
    };
    for (const QPair<QString, QString> &entry : entries)
    {
        NavItem *item = new NavItem(entry.first, entry.second, this);
        connect(item, &NavItem::clicked, this, &NavBar::pageRequested);
        layout->addWidget(item);
        m_items.append(item);
    }
    layout->addStretch(1);
    m_palette = new PaletteButton(this);
    connect(m_palette, &PaletteButton::palettePicked, this, &NavBar::palettePicked);
    layout->addWidget(m_palette);
    connect(theme::Theme::instance(), &theme::Theme::changed, this, [this]() { update(); });
}

/* 全部导航项。 */
QVector<NavItem *> NavBar::items() const
{
    return m_items;
}

/* 取第 index 个导航项。 */
NavItem *NavBar::itemAt(int index) const
{
    /* 业务条件：行号越界返回空，调用方据此跳过。 */
    if (index < 0 || index >= m_items.size())
    {
        return nullptr;
    }
    return m_items.at(index);
}

/* 当前页键。 */
QString NavBar::activeKey() const
{
    return m_activeKey;
}

/* 按页键同步高亮。 */
void NavBar::setActivePage(const QString &key)
{
    m_activeKey = key;
    for (NavItem *item : m_items)
    {
        item->setActive(item->key() == key);
    }
}

/* 底部配色按钮。 */
PaletteButton *NavBar::paletteButton() const
{
    return m_palette;
}

/*
 * 造左侧细轨。
 * 参数：parent 父控件。
 * 返回：无。
 */
ToggleRail::ToggleRail(QWidget *parent)
    : QWidget(parent)
    , m_expanded(true)
{
    setObjectName(QStringLiteral("toggleRail"));
    setFixedWidth(metrics::RAIL_WIDTH);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::StrongFocus);
    connect(theme::Theme::instance(), &theme::Theme::changed, this,
            [this]() { update(); });
}

/* 导航栏当前是否展开。 */
bool ToggleRail::expanded() const
{
    return m_expanded;
}

/* 设置展开状态。 */
void ToggleRail::setExpanded(bool expanded)
{
    m_expanded = expanded;
    update();
}

/* 按钮文字。 */
QString ToggleRail::glyph() const
{
    return m_expanded ? QStringLiteral("◀") : QStringLiteral("☰");
}

/* 画细轨底色与按钮文字。 */
void ToggleRail::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event)
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.fillRect(rect(), QColor(theme::getColor(QStringLiteral("nav_bg"))));
    QFont glyphFont(QStringLiteral("Segoe UI Symbol"), theme::FS_MD);
    painter.setFont(glyphFont);
    painter.setPen(QColor(theme::getColor(QStringLiteral("muted"))));
    painter.drawText(QRect(0, theme::SP_SM, width(), height() - theme::SP_SM),
                     Qt::AlignHCenter | Qt::AlignTop, glyph());
}

/* 点击翻转。 */
void ToggleRail::mousePressEvent(QMouseEvent *event)
{
    Q_UNUSED(event)
    emit toggleRequested();
}

/* 空格或回车翻转。 */
void ToggleRail::keyPressEvent(QKeyEvent *event)
{
    /* 业务条件：只接空格与回车，其余按键交给基类。 */
    if (event->key() == Qt::Key_Space || event->key() == Qt::Key_Return
        || event->key() == Qt::Key_Enter)
    {
        emit toggleRequested();
        return;
    }
    QWidget::keyPressEvent(event);
}
}
