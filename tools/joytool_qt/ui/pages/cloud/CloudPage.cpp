#include "pages/cloud/CloudPage.h"

#include <QLabel>
#include <QVBoxLayout>

namespace pages
{
/*
 * 构造云端页：先只放占位文字，内容由云端页 owner 填。
 * 参数：
 *     parent: 父控件，交给 Qt 管理生命周期。
 * 返回：
 *     无。
 */
CloudPage::CloudPage(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("cloudPage"));

    QVBoxLayout *layout = new QVBoxLayout(this);
    QLabel *label = new QLabel(QStringLiteral("JOYINSIDE · 页面待实现"), this);
    label->setObjectName(QStringLiteral("placeholderText"));
    label->setAlignment(Qt::AlignCenter);
    layout->addWidget(label);
}
}
