#include "pages/serial/XmodePanel.h"

#include <QLabel>
#include <QVBoxLayout>

/* MCU 升级页当前实现：Gate 3 M0 只落接口与占位文字，功能由 serial-xmode 补。冻结接口见 XmodePanel.h。 */
namespace pages
{
/*
 * 构造 MCU 升级页。参数：parent 父控件。返回：无。
 */
XmodePanel::XmodePanel(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("xmodePanel"));

    QVBoxLayout *layout = new QVBoxLayout(this);
    QLabel *label = new QLabel(QStringLiteral("MCU 升级 · 页面待实现"), this);
    label->setObjectName(QStringLiteral("placeholderText"));
    label->setAlignment(Qt::AlignCenter);
    layout->addWidget(label);
}
}
