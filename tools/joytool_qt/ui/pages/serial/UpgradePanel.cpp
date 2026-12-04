#include "pages/serial/UpgradePanel.h"

#include <QLabel>
#include <QVBoxLayout>

#include "pages/serial/SerialBus.h"

/* 升级页当前实现：Gate 3 M0 只落接口与占位文字，功能由 serial-upgrade 补。冻结接口见 UpgradePanel.h。 */
namespace pages
{
/*
 * 构造升级页。参数：bus 串口总线，parent 父控件。返回：无。
 */
UpgradePanel::UpgradePanel(SerialBus *bus, QWidget *parent)
    : QWidget(parent)
{
    Q_UNUSED(bus);
    setObjectName(QStringLiteral("upgradePanel"));

    QVBoxLayout *layout = new QVBoxLayout(this);
    QLabel *label = new QLabel(QStringLiteral("升级 · 页面待实现"), this);
    label->setObjectName(QStringLiteral("placeholderText"));
    label->setAlignment(Qt::AlignCenter);
    layout->addWidget(label);
}
}
