#include "pages/serial/AudioPanel.h"

#include <QLabel>
#include <QVBoxLayout>

#include "pages/serial/SerialBus.h"

/* 音频页当前实现：Gate 3 M0 只落接口与占位文字，功能由 serial-audio 补。冻结接口见 AudioPanel.h。 */
namespace pages
{
/*
 * 构造音频页。参数：bus 串口总线，parent 父控件。返回：无。
 */
AudioPanel::AudioPanel(SerialBus *bus, QWidget *parent)
    : QWidget(parent)
{
    Q_UNUSED(bus);
    setObjectName(QStringLiteral("audioPanel"));

    QVBoxLayout *layout = new QVBoxLayout(this);
    QLabel *label = new QLabel(QStringLiteral("音频 · 页面待实现"), this);
    label->setObjectName(QStringLiteral("placeholderText"));
    label->setAlignment(Qt::AlignCenter);
    layout->addWidget(label);
}
}
