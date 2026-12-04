#include "pages/serial/SerialPage.h"

#include <QLabel>
#include <QVBoxLayout>

namespace pages
{
/*
 * 构造串口页：先搭出子标签栏与五个子页容器，子页内容由各自 owner 填。
 * 参数：
 *     parent: 父控件，交给 Qt 管理生命周期。
 * 返回：
 *     无。
 */
SerialPage::SerialPage(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("serialPage"));

    QVBoxLayout *layout = new QVBoxLayout(this);
    QLabel *label = new QLabel(QStringLiteral("串口助手 · 页面待实现"), this);
    label->setObjectName(QStringLiteral("placeholderText"));
    label->setAlignment(Qt::AlignCenter);
    layout->addWidget(label);
}
}
