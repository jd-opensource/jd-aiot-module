#include "pages/serial/DebugPanel.h"

#include <QLabel>
#include <QVBoxLayout>

#include "pages/serial/SerialBus.h"

/* 监视页当前实现：Gate 3 M0 只落接口与占位文字，功能由 serial-core 补。冻结接口见 DebugPanel.h。 */
namespace pages
{
/*
 * 构造监视页。参数：bus 串口总线，parent 父控件。返回：无。
 */
DebugPanel::DebugPanel(SerialBus *bus, QWidget *parent)
    : QWidget(parent)
{
    Q_UNUSED(bus);
    setObjectName(QStringLiteral("debugPanel"));

    QVBoxLayout *layout = new QVBoxLayout(this);
    QLabel *label = new QLabel(QStringLiteral("监视 · 页面待实现"), this);
    label->setObjectName(QStringLiteral("placeholderText"));
    label->setAlignment(Qt::AlignCenter);
    layout->addWidget(label);
}
}
