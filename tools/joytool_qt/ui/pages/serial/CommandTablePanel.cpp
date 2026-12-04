#include "pages/serial/CommandTablePanel.h"

#include <QLabel>
#include <QVBoxLayout>

#include "pages/serial/SerialBus.h"

/* 命令表面板当前实现：Gate 3 M0 只落接口与占位文字，功能由 serial-panels 补。冻结接口见 CommandTablePanel.h。 */
namespace pages
{
/*
 * 构造命令表面板。参数：bus 串口总线，table 命令表，parent 父控件。返回：无。
 */
CommandTablePanel::CommandTablePanel(SerialBus *bus, joytool::CommandTable *table, QWidget *parent)
    : QWidget(parent)
{
    Q_UNUSED(bus);
    Q_UNUSED(table);
    setObjectName(QStringLiteral("commandTablePanel"));

    QVBoxLayout *layout = new QVBoxLayout(this);
    QLabel *label = new QLabel(QStringLiteral("命令表 · 待实现"), this);
    label->setObjectName(QStringLiteral("placeholderText"));
    layout->addWidget(label);
}
}
