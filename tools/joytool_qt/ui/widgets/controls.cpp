#include "controls.h"

#include "theme.h"

#include <QApplication>
#include <QColor>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QPainter>
#include <QPainterPath>
#include <QScrollBar>
#include <QWheelEvent>

namespace widgets
{
namespace
{
/* 按钮最小高度：保证有舒适的可点面积（controls.py:20）。 */
constexpr int BUTTON_MIN_HEIGHT = 27;
/* 小标签最小高度与左右内边距（controls.py:21、controls.py:291-292）。 */
constexpr int CHIP_MIN_HEIGHT = 24;
constexpr int CHIP_PAD_X = 9;
/* 状态点直径（controls.py:25）。 */
constexpr int PILL_DOT = 8;
/* 分组标题左侧竖条宽度（controls.py:22）。 */
constexpr int TITLE_BAR_WIDTH = 3;
/* 滚动容器每格滚轮的位移，单位像素（scroll_frame.py:9）。 */
constexpr int WHEEL_STEP_PIXELS = 20;

/* 配色变化后让控件重画；所有自绘控件在构造时都接一遍。 */
void repaintOnThemeChange(QWidget *widget)
{
    QObject::connect(theme::Theme::instance(), &theme::Theme::changed, widget,
                     [widget]() { widget->update(); });
}

/* 取语义色的 QColor；取不到时用洋红继续画，界面上一眼能看出用错色名。 */
QColor colorOf(const QString &token)
{
    return QColor(theme::getColor(token));
}

/* 圆角底：统一用 QPainterPath 抗锯齿填充，半径与 theme 刻度一致。 */
void paintPlate(QPainter *painter, const QRectF &rect, int radius, const QColor &fill,
                const QColor &border)
{
    QPainterPath path;
    path.addRoundedRect(rect.adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
    if (fill.isValid())
    {
        painter->fillPath(path, fill);
    }
    if (border.isValid())
    {
        painter->setPen(QPen(border, 1));
        painter->setBrush(Qt::NoBrush);
        painter->drawPath(path);
    }
}
}

/*
 * 造圆角按钮。
 * 参数：text 按钮文字；kind 外观风格；parent 父控件，交给 Qt 管生命周期。
 * 返回：无。
 */
RoundedButton::RoundedButton(const QString &text, Kind kind, QWidget *parent)
    : QPushButton(text, parent)
    , m_kind(kind)
    , m_padX(11)
    , m_padY(5)
    , m_anchorLeft(false)
{
    setFocusPolicy(Qt::StrongFocus);
    setCursor(Qt::PointingHandCursor);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    repaintOnThemeChange(this);
    connect(theme::Theme::instance(), &theme::Theme::changed, this, [this]()
    {
        setCursor(isEnabled() ? Qt::PointingHandCursor : Qt::ArrowCursor);
    });
}

/* 当前风格。 */
RoundedButton::Kind RoundedButton::kind() const
{
    return m_kind;
}

/* 切换风格。 */
void RoundedButton::setKind(Kind kind)
{
    m_kind = kind;
    update();
}

/* 当前视觉状态：0 常规、1 悬停、2 按下、3 禁用。 */
int RoundedButton::visualState() const
{
    /* 业务条件：禁用优先于一切，禁用按钮不显示悬停与按下色。 */
    if (!isEnabled())
    {
        return 3;
    }
    /* 业务条件：鼠标按住时显示按下色，即使指针已经滑出按钮。 */
    if (isDown())
    {
        return 2;
    }
    return underMouse() ? 1 : 0;
}

/* 当前填充色；空串表示透出父容器底色。 */
QString RoundedButton::fillColor() const
{
    const int state = visualState();
    if (state == 3)
    {
        return QString();
    }
    switch (m_kind)
    {
    case Primary:
        return QStringList{QStringLiteral("accent"), QStringLiteral("accent_hover"),
                           QStringLiteral("accent_press")}.at(state);
    case Ghost:
        return QStringList{QStringLiteral("elevated"), QStringLiteral("border"),
                           QStringLiteral("border_soft")}.at(state);
    case Subtle:
        return state == 0 ? QString() : QStringLiteral("elevated");
    case Danger:
        return QStringList{QStringLiteral("danger_soft"), QStringLiteral("danger"),
                           QStringLiteral("danger")}.at(state);
    }
    return QString();
}

/* 当前文字色。 */
QString RoundedButton::textColor() const
{
    const int state = visualState();
    if (state == 3)
    {
        return QStringLiteral("faint");
    }
    /* 业务条件：danger 悬停/按下时底色变成实心红，文字要换成 on_danger 才看得清。 */
    if (m_kind == Danger)
    {
        return state > 0 ? QStringLiteral("on_danger") : QStringLiteral("danger");
    }
    if (m_kind == Primary)
    {
        return QStringLiteral("accent_fg");
    }
    return QStringLiteral("text");
}

/* 当前描边色；空串表示不描边。 */
QString RoundedButton::borderColor() const
{
    const int state = visualState();
    if (state == 3)
    {
        return QString();
    }
    switch (m_kind)
    {
    case Ghost:
        return QStringList{QStringLiteral("border"), QStringLiteral("border"),
                           QStringLiteral("border_soft")}.at(state);
    case Danger:
        return QStringList{QStringLiteral("danger_soft"), QStringLiteral("danger"),
                           QStringLiteral("danger")}.at(state);
    default:
        return QString();
    }
}

/* 当前鼠标指针名。 */
QString RoundedButton::cursorName() const
{
    return isEnabled() ? QStringLiteral("hand") : QStringLiteral("arrow");
}

/* 文字左对齐。 */
void RoundedButton::setTextAnchorLeft(bool left)
{
    m_anchorLeft = left;
    update();
}

/* 按钮尺寸。 */
QSize RoundedButton::sizeHint() const
{
    const QFontMetrics metrics(font());
    const int width = metrics.horizontalAdvance(text()) + 2 * m_padX;
    const int height = qMax(BUTTON_MIN_HEIGHT, metrics.height() + 2 * m_padY);
    return QSize(width, height);
}

/* 最小尺寸。 */
QSize RoundedButton::minimumSizeHint() const
{
    return sizeHint();
}

/* 自绘圆角底、描边与文字。 */
void RoundedButton::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event)
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    const QString fillKey = fillColor();
    const QString borderKey = borderColor();
    paintPlate(&painter, QRectF(rect()), theme::RADIUS_MD,
               fillKey.isEmpty() ? QColor() : colorOf(fillKey),
               borderKey.isEmpty() ? QColor() : colorOf(borderKey));
    painter.setPen(colorOf(textColor()));
    painter.setFont(font());
    const int flags = Qt::AlignVCenter | (m_anchorLeft ? Qt::AlignLeft : Qt::AlignHCenter);
    const QRect textRect = m_anchorLeft ? rect().adjusted(m_padX, 0, -m_padX, 0) : rect();
    painter.drawText(textRect, flags, text());
}

/* 移入重绘。 */
void RoundedButton::enterEvent(QEnterEvent *event)
{
    QPushButton::enterEvent(event);
    update();
}

/* 移出重绘。 */
void RoundedButton::leaveEvent(QEvent *event)
{
    QPushButton::leaveEvent(event);
    update();
}

/*
 * 造小标签。
 * 参数：text 标签文字；level 日志等级码（空串表示普通标签）；parent 父控件。
 * 返回：无。
 */
Chip::Chip(const QString &text, const QString &level, QWidget *parent)
    : QWidget(parent)
    , m_text(text)
    , m_level(level)
    , m_active(false)
    , m_hover(false)
{
    setFocusPolicy(Qt::StrongFocus);
    setCursor(Qt::PointingHandCursor);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    repaintOnThemeChange(this);
}

/* 当前激活态。 */
bool Chip::isActive() const
{
    return m_active;
}

/* 设置激活态。 */
void Chip::setActive(bool active)
{
    m_active = active;
    update();
}

/* 设置点击回调。 */
void Chip::setCommand(const std::function<void()> &command)
{
    m_command = command;
}

/* 标签文字。 */
QString Chip::text() const
{
    return m_text;
}

/* 标签尺寸。 */
QSize Chip::sizeHint() const
{
    const QFontMetrics metrics(font());
    return QSize(metrics.horizontalAdvance(m_text) + 2 * CHIP_PAD_X,
                 qMax(CHIP_MIN_HEIGHT, metrics.height() + 6));
}

/* 激活态文字色：有等级码用该等级色，否则用 accent_text。 */
QString Chip::foregroundColor() const
{
    /* 业务条件：激活态里带等级码的标签用等级色，普通标签用 accent_text。 */
    if (m_active)
    {
        return m_level.isEmpty() ? QStringLiteral("accent_text") : theme::levelColor(m_level);
    }
    return m_hover ? QStringLiteral("text") : QStringLiteral("faint");
}

/* 自绘圆角底与文字。 */
void Chip::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event)
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    /* 三态底色：激活 accent_soft、悬停 elevated、常规不填（透出底板）。 */
    QString fillKey;
    QString borderKey;
    if (m_active)
    {
        fillKey = QStringLiteral("accent_soft");
    }
    else if (m_hover)
    {
        fillKey = QStringLiteral("elevated");
        borderKey = QStringLiteral("border");
    }
    else
    {
        borderKey = QStringLiteral("border_soft");
    }
    paintPlate(&painter, QRectF(rect()), theme::RADIUS_SM,
               fillKey.isEmpty() ? QColor() : colorOf(fillKey),
               borderKey.isEmpty() ? QColor() : colorOf(borderKey));
    painter.setPen(colorOf(foregroundColor()));
    painter.setFont(font());
    painter.drawText(rect(), Qt::AlignCenter, m_text);
}

/* 移入提亮。 */
void Chip::enterEvent(QEnterEvent *event)
{
    QWidget::enterEvent(event);
    m_hover = true;
    update();
}

/* 移出恢复。 */
void Chip::leaveEvent(QEvent *event)
{
    QWidget::leaveEvent(event);
    m_hover = false;
    update();
}

/* 键盘激活：空格或回车等同点击一次。 */
void Chip::keyPressEvent(QKeyEvent *event)
{
    /* 业务条件：只接空格与回车，其余按键交给基类，避免吞掉 Tab 焦点切换。 */
    if (event->key() == Qt::Key_Space || event->key() == Qt::Key_Return
        || event->key() == Qt::Key_Enter)
    {
        if (m_command)
        {
            m_command();
        }
        emit clicked();
        return;
    }
    QWidget::keyPressEvent(event);
}

/* 鼠标点击：交给外层分组决定切换后的状态。 */
void Chip::mousePressEvent(QMouseEvent *event)
{
    Q_UNUSED(event)
    if (m_command)
    {
        m_command();
    }
    emit clicked();
}

/*
 * 造标签组。
 * 参数：options 选项 (键, 文字) 列表；multiple 为真可多选；parent 父控件。
 * 返回：无。
 */
ChipGroup::ChipGroup(const QVector<QPair<QString, QString>> &options, bool multiple, QWidget *parent)
    : QWidget(parent)
    , m_multiple(multiple)
    , m_background(QStringLiteral("card"))
{
    QHBoxLayout *layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(theme::SP_XS);
    for (const QPair<QString, QString> &option : options)
    {
        Chip *chip = new Chip(option.second, QString(), this);
        connect(chip, &Chip::clicked, this, [this, key = option.first]() { toggleChip(key); });
        layout->addWidget(chip);
        m_chips.insert(option.first, chip);
    }
    layout->addStretch(1);
    applyBackground();
    connect(theme::Theme::instance(), &theme::Theme::changed, this,
            [this]() { applyBackground(); });
}

/* 把 QSS 底色换成当前 token。 */
void ChipGroup::applyBackground()
{
    setStyleSheet(QStringLiteral("background-color: %1;").arg(theme::getColor(m_background)));
    update();
}

/* 设置选中集合。 */
void ChipGroup::setSelected(const QSet<QString> &keys, bool notify)
{
    for (auto it = m_chips.constBegin(); it != m_chips.constEnd(); ++it)
    {
        it.value()->setActive(keys.contains(it.key()));
    }
    /* 业务条件：构造时的初始选中只改显示，不回调；调用方要求通知时才发一次。 */
    if (notify && m_onChanged)
    {
        m_onChanged(selected());
    }
}

/* 当前选中集合。 */
QSet<QString> ChipGroup::selected() const
{
    QSet<QString> keys;
    for (auto it = m_chips.constBegin(); it != m_chips.constEnd(); ++it)
    {
        /* 业务条件：只收集处于激活态的标签。 */
        if (it.value()->isActive())
        {
            keys.insert(it.key());
        }
    }
    return keys;
}

/* 设置底板颜色 token。 */
void ChipGroup::setBackground(const QString &token)
{
    m_background = token;
    applyBackground();
}

/* 键到标签的映射副本。 */
QMap<QString, Chip *> ChipGroup::chips() const
{
    return m_chips;
}

/* 选中集合变化回调。 */
void ChipGroup::setOnChanged(const std::function<void(const QSet<QString> &)> &handler)
{
    m_onChanged = handler;
}

/* 点击某个标签：多选翻转，单选先清空再选中。 */
void ChipGroup::toggleChip(const QString &key)
{
    Chip *chip = m_chips.value(key);
    if (chip == nullptr)
    {
        return;
    }
    /* 业务条件：多选时再点一次取消；单选时点已选中的保持不变。 */
    if (m_multiple)
    {
        chip->setActive(!chip->isActive());
    }
    else if (!chip->isActive())
    {
        for (Chip *other : m_chips)
        {
            other->setActive(false);
        }
        chip->setActive(true);
    }
    if (m_onChanged)
    {
        m_onChanged(selected());
    }
}

/*
 * 造状态标签。
 * 参数：text 文字；state 状态名；parent 父控件。
 * 返回：无。
 */
StatusPill::StatusPill(const QString &text, const QString &state, QWidget *parent)
    : QWidget(parent)
    , m_text(text)
    , m_state(state)
{
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    repaintOnThemeChange(this);
}

/* 同时更新文字与状态。 */
void StatusPill::set(const QString &text, const QString &state)
{
    m_text = text;
    m_state = state;
    updateGeometry();
    update();
}

/* 当前文字。 */
QString StatusPill::text() const
{
    return m_text;
}

/* 当前状态的圆点颜色。 */
QString StatusPill::dotColor() const
{
    if (m_state == QStringLiteral("ok"))
    {
        return QStringLiteral("ok");
    }
    if (m_state == QStringLiteral("warn"))
    {
        return QStringLiteral("warn");
    }
    if (m_state == QStringLiteral("danger"))
    {
        return QStringLiteral("danger");
    }
    if (m_state == QStringLiteral("info"))
    {
        return QStringLiteral("info");
    }
    return QStringLiteral("faint");
}

/* 状态标签尺寸。 */
QSize StatusPill::sizeHint() const
{
    const QFontMetrics metrics(font());
    return QSize(PILL_DOT + theme::SP_XS + metrics.horizontalAdvance(m_text),
                 qMax(PILL_DOT + 2, metrics.height()));
}

/* 自绘圆点与文字。 */
void StatusPill::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event)
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    const double middle = height() / 2.0;
    painter.setPen(Qt::NoPen);
    painter.setBrush(colorOf(dotColor()));
    painter.drawEllipse(QRectF(0, middle - PILL_DOT / 2.0, PILL_DOT, PILL_DOT));
    painter.setPen(colorOf(QStringLiteral("muted")));
    painter.setFont(font());
    painter.drawText(QRect(PILL_DOT + theme::SP_XS, 0, width() - PILL_DOT - theme::SP_XS, height()),
                     Qt::AlignVCenter | Qt::AlignLeft, m_text);
}

/*
 * 造卡片。
 * 参数：bg 卡片底色 token；border 描边 token（空串不描边）；parent 父控件。
 * 返回：无。
 */
Card::Card(const QString &bg, const QString &border, QWidget *parent)
    : QFrame(parent)
    , m_bg(bg)
    , m_border(border)
{
    repaintOnThemeChange(this);
}

/* 自绘圆角底、顶部亮线与底部深线。 */
void Card::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event)
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    paintPlate(&painter, QRectF(rect()), theme::RADIUS_LG, colorOf(m_bg),
               m_border.isEmpty() ? QColor() : colorOf(m_border));
    /* 业务条件：宽高足够时才画内高光与落影，小卡片画上去会糊成一团（controls.py:625-631）。 */
    if (width() > 2 * theme::RADIUS_LG + 8 && height() > 24)
    {
        painter.setPen(QPen(colorOf(QStringLiteral("elevated")), 1));
        painter.drawLine(theme::RADIUS_LG, 2, width() - theme::RADIUS_LG, 2);
        /* 业务条件：只有描边卡片才画落影，无描边的卡片用落影会显得脏。 */
        if (!m_border.isEmpty())
        {
            painter.setPen(QPen(colorOf(QStringLiteral("shadow")), 1));
            painter.drawLine(theme::RADIUS_LG, height() - 2, width() - theme::RADIUS_LG,
                             height() - 2);
        }
    }
}

/*
 * 造分组标题。
 * 参数：text 标题文字；bg 底板 token；parent 父控件。
 * 返回：无。
 */
SectionTitle::SectionTitle(const QString &text, const QString &bg, QWidget *parent)
    : QWidget(parent)
    , m_text(text)
    , m_bg(bg)
{
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    repaintOnThemeChange(this);
}

/* 标题文字。 */
QString SectionTitle::text() const
{
    return m_text;
}

/* 标题尺寸。 */
QSize SectionTitle::sizeHint() const
{
    QFont titleFont = font();
    titleFont.setBold(true);
    const QFontMetrics metrics(titleFont);
    return QSize(TITLE_BAR_WIDTH + theme::SP_SM + metrics.horizontalAdvance(m_text),
                 metrics.height());
}

/* 自绘竖条与文字。 */
void SectionTitle::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event)
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.fillRect(rect(), colorOf(m_bg));
    QFont titleFont = font();
    titleFont.setBold(true);
    const QFontMetrics metrics(titleFont);
    const int barHeight = qMax(1, metrics.height() - 4);
    painter.setPen(Qt::NoPen);
    painter.setBrush(colorOf(QStringLiteral("accent")));
    painter.drawRoundedRect(QRectF(0, 2, TITLE_BAR_WIDTH, barHeight), TITLE_BAR_WIDTH / 2.0,
                            TITLE_BAR_WIDTH / 2.0);
    painter.setPen(colorOf(QStringLiteral("text")));
    painter.setFont(titleFont);
    painter.drawText(QRect(TITLE_BAR_WIDTH + theme::SP_SM, 0,
                           width() - TITLE_BAR_WIDTH - theme::SP_SM, height()),
                     Qt::AlignVCenter | Qt::AlignLeft, m_text);
}

/*
 * 造分隔线。
 * 参数：orientation 横线或竖线；parent 父控件。
 * 返回：无。
 */
Separator::Separator(Qt::Orientation orientation, QWidget *parent)
    : QWidget(parent)
{
    /* 业务条件：横线固定高 1，竖线固定宽 1，另一个方向随布局拉伸。 */
    if (orientation == Qt::Horizontal)
    {
        setFixedHeight(1);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }
    else
    {
        setFixedWidth(1);
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
    }
    repaintOnThemeChange(this);
}

/* 画一条 1 像素线。 */
void Separator::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event)
    QPainter painter(this);
    painter.fillRect(rect(), colorOf(QStringLiteral("border_soft")));
}

/*
 * 造圆角输入框。
 * 参数：parent 父控件。
 * 返回：无。
 */
RoundedLineEdit::RoundedLineEdit(QWidget *parent)
    : QLineEdit(parent)
{
    setObjectName(QStringLiteral("roundedEntry"));
}

/*
 * 造滚动容器。
 * 参数：parent 父控件。
 * 返回：无。
 */
ScrollFrame::ScrollFrame(QWidget *parent)
    : QScrollArea(parent)
    , m_body(new QWidget)
{
    m_body->setObjectName(QStringLiteral("scrollBody"));
    /* 普通 QWidget 不打开这个属性就画不出 QSS 里的底色，滚动区会露出窗口色。 */
    m_body->setAttribute(Qt::WA_StyledBackground, true);
    setWidget(m_body);
    setWidgetResizable(true);
    setFrameShape(QFrame::NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    verticalScrollBar()->setSingleStep(WHEEL_STEP_PIXELS);
    /* 视口自己就是接收滚轮的控件，装过滤器才能稳定拦到（QScrollArea 的默认路径
       对不同 Qt 版本行为不一致，测试无法锁死）。 */
    viewport()->installEventFilter(this);
}

/* 内容容器。 */
QWidget *ScrollFrame::body() const
{
    return m_body;
}

/* 滚轮：每格 3 行 × 20 像素 = 60 像素，内容放得下时不拦事件。 */
bool ScrollFrame::eventFilter(QObject *watched, QEvent *event)
{
    /* 业务条件：只处理内容区上的滚轮，其它事件原样交回。 */
    if (watched != viewport() || event->type() != QEvent::Wheel)
    {
        return QScrollArea::eventFilter(watched, event);
    }
    QScrollBar *bar = verticalScrollBar();
    /* 业务条件：内容全部放得下（没有可滚范围）时不吃滚轮，交给外层容器。 */
    if (bar->maximum() <= bar->minimum())
    {
        return false;
    }
    auto *wheel = static_cast<QWheelEvent *>(event);
    const int steps = QApplication::wheelScrollLines() * WHEEL_STEP_PIXELS;
    const int direction = wheel->angleDelta().y() > 0 ? -1 : 1;
    bar->setValue(bar->value() + direction * steps);
    return true;
}

/* 工厂：分隔线。 */
Separator *separator(Qt::Orientation orientation, QWidget *parent)
{
    return new Separator(orientation, parent);
}

/* 工厂：分组标题。 */
SectionTitle *sectionTitle(const QString &text, const QString &bg, QWidget *parent)
{
    return new SectionTitle(text, bg, parent);
}

/* 工厂：圆角输入框。 */
RoundedLineEdit *entry(QWidget *parent)
{
    return new RoundedLineEdit(parent);
}

/* 工厂：开关式小标签。 */
Chip *toggleChip(const QString &text, bool active, const std::function<void(bool)> &onChange,
                 QWidget *parent)
{
    Chip *chip = new Chip(text, QString(), parent);
    chip->setActive(active);
    chip->setCommand([chip, onChange]()
    {
        const bool next = !chip->isActive();
        chip->setActive(next);
        if (onChange)
        {
            onChange(next);
        }
    });
    return chip;
}
}
