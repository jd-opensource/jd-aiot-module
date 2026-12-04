#include "pages/serial/ConnectionBar.h"

#include <QLabel>
#include <QHBoxLayout>

#include "pages/serial/SerialBus.h"

/* 连接控制条当前实现：Gate 3 M0 只落接口与占位文字，功能由 serial-core 补。冻结接口见 ConnectionBar.h。 */
namespace pages
{
/*
 * 构造控制条。参数：bus 串口总线，parent 父控件。返回：无。
 */
ConnectionBar::ConnectionBar(SerialBus *bus, QWidget *parent)
    : QWidget(parent)
{
    Q_UNUSED(bus);
    setObjectName(QStringLiteral("connectionBar"));

    QHBoxLayout *layout = new QHBoxLayout(this);
    QLabel *label = new QLabel(QStringLiteral("连接控制 · 待实现"), this);
    label->setObjectName(QStringLiteral("placeholderText"));
    layout->addWidget(label);
}
}
