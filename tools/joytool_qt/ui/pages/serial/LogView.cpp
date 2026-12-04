#include "pages/serial/LogView.h"

#include <QPlainTextEdit>
#include <QVBoxLayout>

/*
 * 日志视图的当前实现：Gate 3 M0 只落接口与一个空白只读框，具体行为由 serial-log 补。
 * 冻结的对外行为见 LogView.h。
 */
namespace pages
{
/* 私有实现：目前只有文本框，过滤/搜索/暂停控件由 serial-log 加。 */
class LogView::Impl
{
public:
    QPlainTextEdit *text = nullptr;   /* 日志正文，定容块数由 serial-log 设置 */
    joytool::LogBuffer *buffer = nullptr;  /* 日志缓冲，不接管所有权 */
};

/*
 * 构造日志视图。参数：buffer 日志缓冲，parent 父控件。返回：无。
 */
LogView::LogView(joytool::LogBuffer *buffer, QWidget *parent)
    : QWidget(parent)
    , m_impl(new Impl)
{
    m_impl->buffer = buffer;

    QVBoxLayout *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    m_impl->text = new QPlainTextEdit(this);
    m_impl->text->setObjectName(QStringLiteral("logText"));
    m_impl->text->setReadOnly(true);
    layout->addWidget(m_impl->text);
}

/* 取一批新到的行上屏。参数：无。返回：无。 */
void LogView::refreshFromBuffer()
{
}

/* 按缓冲重建整屏。参数：无。返回：无。 */
void LogView::rebuildFromBuffer()
{
}

/* 刷新淘汰计数。参数：dropped 累计淘汰行数。返回：无。 */
void LogView::setDroppedCount(int dropped)
{
    Q_UNUSED(dropped);
}

/* 刷新命中标签。参数：current 当前序号，total 总数。返回：无。 */
void LogView::setMatchLabel(int current, int total)
{
    Q_UNUSED(current);
    Q_UNUSED(total);
}
}
