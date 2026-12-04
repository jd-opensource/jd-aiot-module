#include "pages/serial/FactoryPanel.h"

#include <QLabel>
#include <QVBoxLayout>

#include "pages/serial/SerialBus.h"

/* 产测页当前实现：Gate 3 M0 只落接口与占位文字，功能由 serial-factory 补。冻结接口见 FactoryPanel.h。 */
namespace pages
{
/*
 * 构造产测页。参数：bus 串口总线，parent 父控件。返回：无。
 */
FactoryPanel::FactoryPanel(SerialBus *bus, QWidget *parent)
    : QWidget(parent)
{
    Q_UNUSED(bus);
    setObjectName(QStringLiteral("factoryPanel"));

    QVBoxLayout *layout = new QVBoxLayout(this);
    QLabel *label = new QLabel(QStringLiteral("产测 · 页面待实现"), this);
    label->setObjectName(QStringLiteral("placeholderText"));
    label->setAlignment(Qt::AlignCenter);
    layout->addWidget(label);
}
}
