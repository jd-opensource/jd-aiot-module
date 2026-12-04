#include "pages/serial/AudioCurveCanvas.h"

#include <QPainter>
#include <QPolygonF>
#include <QResizeEvent>

#include <cmath>

#include "model/pcm.h"
#include "widgets/theme.h"

/* 曲线画布：网格、刻度、上限虚线、折线与非法的提示文字 (serial_page.py:1662-1735)。 */
namespace pages
{
namespace
{
/* 曲线画布内边距与纵轴范围，取值对齐 serial_page.py:1676-1682 */
constexpr int kCanvasLeft = 34;
constexpr int kCanvasRight = 10;
constexpr int kCanvasTop = 10;
constexpr int kCanvasBottom = 18;
constexpr double kCanvasDbTop = 0.0;
constexpr double kCanvasDbBottom = -70.0;
/* dB 上限 -1.00dB (serial_page.py:761)，超过会被模组截断，所以在图上画成虚线 */
constexpr double kCurveLimitDb = -1.0;
/* 网格线混色比例：把文字色按这个比例混进画布底色，浅色配色下网格才不会糊成白底 */
constexpr double kGridMixRatio = 0.22;

/* 把 overlay 按比例混进 base，用于让网格线在深浅两套配色下都看得见 */
QColor blendColor(const QColor &base, const QColor &overlay, double ratio)
{
    const auto mix = [ratio](int from, int to)
    { return int(std::lround(from + (to - from) * ratio)); };
    return QColor(mix(base.red(), overlay.red()), mix(base.green(), overlay.green()),
                  mix(base.blue(), overlay.blue()));
}
}

/*
 * 造画布。
 * 参数：parent 父控件。
 * 返回：无。
 */
CurveCanvas::CurveCanvas(QWidget *parent)
    : QWidget(parent)
{
    setMinimumSize(320, 150);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    /* 画布每次重绘都按当前 token 取色，换配色时收到通知重画即可 (theme-audit 锚点 23) */
    connect(widgets::theme::Theme::instance(), &widgets::theme::Theme::changed, this,
            [this]() { update(); });
}

/* 换折线。参数：points 101 档 dB，sampleVolumes 打点档位。返回：无。 */
void CurveCanvas::setPoints(const QList<double> &points, const QList<int> &sampleVolumes)
{
    m_points = points;
    m_sampleVolumes = sampleVolumes;
    update();
}

/* 换中央提示文字。参数：message 文字，warning 是否警示色。返回：无。 */
void CurveCanvas::setMessage(const QString &message, bool warning)
{
    m_message = message;
    m_messageWarning = warning;
    update();
}

/* 重画整幅：底色、网格、提示或折线。参数：event 绘制事件。返回：无。 */
void CurveCanvas::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event)
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.fillRect(rect(), QColor(widgets::theme::getColor(QStringLiteral("terminal_bg"))));
    paintGrid(&painter);
    if (!m_message.isEmpty())
    {
        painter.setPen(QColor(widgets::theme::getColor(
            m_messageWarning ? QStringLiteral("warn") : QStringLiteral("muted"))));
        painter.setFont(widgets::theme::uiFont(widgets::theme::FS_BASE));
        painter.drawText(contentsRect(), Qt::AlignCenter | Qt::TextWordWrap, m_message);
        return;
    }
    if (m_points.size() == joytool::kVolumeSteps)
    {
        paintCurve(&painter);
    }
}

/* 尺寸变化重绘；宽高不足 1 像素或尺寸未变时跳过 (FB-321)。参数：event 尺寸事件。返回：无。 */
void CurveCanvas::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    if (width() <= 1 || height() <= 1)
    {
        return;
    }
    if (m_paintedSize == size())
    {
        return;
    }
    m_paintedSize = size();
    update();
}

/* 音量档位换算成画布横坐标。参数：volume 0~100。返回：横坐标。 */
double CurveCanvas::xOf(int volume) const
{
    return kCanvasLeft + (width() - kCanvasLeft - kCanvasRight) * volume / 100.0;
}

/* dB 换算成画布纵坐标，超出 0~-70 显示范围时贴边。参数：db 电平。返回：纵坐标。 */
double CurveCanvas::yOf(double db) const
{
    const double clamped = qBound(kCanvasDbBottom, db, kCanvasDbTop);
    return kCanvasTop + (height() - kCanvasTop - kCanvasBottom) * (kCanvasDbTop - clamped)
                            / (kCanvasDbTop - kCanvasDbBottom);
}

/* 画纵轴每 10dB 横线、横轴每 20 档竖线与上限虚线 (FB-320)。参数：painter 画笔。返回：无。 */
void CurveCanvas::paintGrid(QPainter *painter)
{
    painter->setFont(widgets::theme::uiFont(widgets::theme::FS_XS));
    /* 网格色由画布底色与文字色混出来：纯 border_soft 在 ivory 下几乎等于白底，看不见网格 */
    const QColor gridColor = blendColor(
        QColor(widgets::theme::getColor(QStringLiteral("terminal_bg"))),
        QColor(widgets::theme::getColor(QStringLiteral("text"))), kGridMixRatio);
    const QColor mutedColor(widgets::theme::getColor(QStringLiteral("muted")));
    for (int db = 0; db >= -70; db -= 10)
    {
        const double y = yOf(db);
        painter->setPen(gridColor);
        painter->drawLine(QPointF(kCanvasLeft, y), QPointF(width() - kCanvasRight, y));
        painter->setPen(mutedColor);
        painter->drawText(QRectF(0, y - 7, kCanvasLeft - 4, 14), Qt::AlignRight | Qt::AlignVCenter,
                          QString::number(db));
    }
    for (int volume = 0; volume <= 100; volume += 20)
    {
        const double x = xOf(volume);
        painter->setPen(gridColor);
        painter->drawLine(QPointF(x, kCanvasTop), QPointF(x, height() - kCanvasBottom));
        painter->setPen(mutedColor);
        painter->drawText(QRectF(x - 16, height() - kCanvasBottom + 1, 32, 14),
                          Qt::AlignHCenter | Qt::AlignTop, QString::number(volume));
    }
    const QColor warnColor(widgets::theme::getColor(QStringLiteral("warn")));
    QPen limitPen(warnColor, 1, Qt::DashLine);
    const double limitY = yOf(kCurveLimitDb);
    painter->setPen(limitPen);
    painter->drawLine(QPointF(kCanvasLeft, limitY), QPointF(width() - kCanvasRight, limitY));
    painter->setPen(warnColor);
    painter->drawText(QRectF(0, limitY - 15, width() - kCanvasRight - 2, 13),
                      Qt::AlignRight | Qt::AlignVCenter, QStringLiteral("上限 -1.00dB"));
}

/* 画折线并按需标出采样点 (FB-320)。参数：painter 画笔。返回：无。 */
void CurveCanvas::paintCurve(QPainter *painter)
{
    const QColor lineColor(widgets::theme::getColor(QStringLiteral("accent")));
    QPolygonF polyline;
    for (int volume = 0; volume < m_points.size(); ++volume)
    {
        polyline.append(QPointF(xOf(volume), yOf(m_points.at(volume))));
    }
    painter->setPen(QPen(lineColor, 2));
    painter->setBrush(Qt::NoBrush);
    painter->drawPolyline(polyline);
    painter->setPen(Qt::NoPen);
    painter->setBrush(lineColor);
    for (int volume : m_sampleVolumes)
    {
        /* 业务条件：音量档位落在点表范围内才画采样点 */
        if (volume >= 0 && volume < m_points.size())
        {
            painter->drawEllipse(QPointF(xOf(volume), yOf(m_points.at(volume))), 2.5, 2.5);
        }
    }
}
}
