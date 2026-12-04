#pragma once

#include <QList>
#include <QString>
#include <QWidget>

class QPainter;
class QResizeEvent;

namespace pages
{
/* 曲线画布：网格、刻度、上限虚线、折线与非法的提示文字 (serial_page.py:1662-1735)。 */
class CurveCanvas : public QWidget
{
public:
    /* 造画布：最小 320x150，随容器拉伸。参数：parent 父控件。返回：无。 */
    explicit CurveCanvas(QWidget *parent = nullptr);

    /* 换折线。参数：points 是 101 档 dB，sampleVolumes 是要打点的音量档位。返回：无。 */
    void setPoints(const QList<double> &points, const QList<int> &sampleVolumes);
    /* 换中央提示文字。参数：message 文字，warning 为真时用警示色。返回：无。 */
    void setMessage(const QString &message, bool warning);

protected:
    /* 重画整幅：底色、网格、提示或折线。参数：event 绘制事件。返回：无。 */
    void paintEvent(QPaintEvent *event) override;
    /* 尺寸变化重绘；宽高不足 1 像素或尺寸未变时跳过 (FB-321)。参数：event 尺寸事件。返回：无。 */
    void resizeEvent(QResizeEvent *event) override;

private:
    /* 音量档位换算成画布横坐标。参数：volume 0~100。返回：横坐标。 */
    double xOf(int volume) const;
    /* dB 换算成画布纵坐标，超出 0~-70 显示范围时贴边。参数：db 电平。返回：纵坐标。 */
    double yOf(double db) const;
    /* 画纵轴每 10dB 横线、横轴每 20 档竖线与上限虚线 (FB-320)。参数：painter 画笔。返回：无。 */
    void paintGrid(QPainter *painter);
    /* 画折线并按需标出采样点 (FB-320)。参数：painter 画笔。返回：无。 */
    void paintCurve(QPainter *painter);

    QList<double> m_points;      /* 101 档 dB 值，空表示没有折线 */
    QList<int> m_sampleVolumes;  /* 需要打点的音量档位 */
    QString m_message;           /* 中央提示文字，非空时只画提示 */
    bool m_messageWarning = false; /* 提示是否用警示色 */
    QSize m_paintedSize;         /* 上次画过的尺寸，避免同尺寸重复重绘 */
};
}
