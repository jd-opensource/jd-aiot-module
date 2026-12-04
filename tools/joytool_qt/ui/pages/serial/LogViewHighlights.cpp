#include <QEvent>
#include <QKeyEvent>
#include <QMap>
#include <QStringList>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextEdit>

#include "pages/serial/LogView.h"
#include "pages/serial/LogViewImpl.h"
#include "widgets/theme.h"

/*
 * 日志视图的高亮槽实现：数字键 1~9 把选中文本放进槽，0 清全部，9 个颜色槽按主题取色，
 * 高亮区文字反色成黑色，跨行选区逐行着色。私有实现见 LogViewImpl.h。
 * 数据流（箭头向右是数据方向）：
 *   选中文本 ─► 数字键 ─► applyHighlightSlot ─► highlightTerms ─► extendHighlights
 *           ─► slotSelections（按块分组） ─► ExtraSelections ─► 正文重绘
 * 依据：logview.py:36-45（九色与反色）、98-102（数字键绑定）、559-600（跨行匹配与高亮区间）、
 *       648-660（着色与反色重绘）、803-825（槽位开关语义）。
 */
namespace pages
{
namespace
{
/* 高亮区文字统一反色成黑色，保证彩底上的对比度（logview.py:45） */
const char kHighlightForeground[] = "#000000";

/* 从 firstBlock 起的连续几行是否正好是跨行词的各段：首段在首行尾部、中间整行相等、末段在末行头部 */
bool isMultilineTermAt(QTextDocument *document, int firstBlock, const QStringList &parts)
{
    const int count = parts.size();
    if (!document->findBlockByNumber(firstBlock).text().endsWith(parts.first()))
    {
        return false;
    }
    for (int index = 1; index < count - 1; ++index)
    {
        if (document->findBlockByNumber(firstBlock + index).text() != parts.at(index))
        {
            return false;
        }
    }
    return document->findBlockByNumber(firstBlock + count - 1).text().startsWith(parts.last());
}

/* 把一处跨行命中拆成每行一段：首行取尾部、中间整行、末行取头部（logview.py:559-576） */
void appendMultilineSpans(QTextDocument *document, int firstBlock, const QStringList &parts,
                          QList<LogHighlightSpan> *spans)
{
    const int count = parts.size();
    for (int index = 0; index < count; ++index)
    {
        const QTextBlock current = document->findBlockByNumber(firstBlock + index);
        const int lineLength = static_cast<int>(current.text().size());
        if (index == 0)
        {
            const int tailLength = static_cast<int>(parts.first().size());
            spans->append(LogHighlightSpan{firstBlock, lineLength - tailLength, lineLength});
        }
        else if (index == count - 1)
        {
            spans->append(
                LogHighlightSpan{firstBlock + index, 0, static_cast<int>(parts.last().size())});
        }
        else
        {
            spans->append(LogHighlightSpan{firstBlock + index, 0, lineLength});
        }
    }
}
} // namespace

/* 槽号换成主题里的高亮底色；1~9 越界由 theme::highlightColor 自己夹取。参数：slot 槽号。返回：颜色串。 */
QString LogView::Impl::highlightColorOf(int slot) const
{
    return widgets::theme::highlightColor(slot);
}

/*
 * 把一条高亮词在正文里的出现区间收集出来。
 * 参数：term 是用户选中的原文（可能含换行）；fromBlock 从第几块开始找；spans 收集结果。
 * 返回：无。单行词逐块找全部出现（不重叠）；跨行词要求首行以首段结尾、中间整行相等、
 * 末行以末段开头，命中后逐行拆段（logview.py:559-576）。
 */
void LogView::Impl::collectSpans(const QString &term, int fromBlock, QList<LogHighlightSpan> *spans) const
{
    if (term.isEmpty())
    {
        return;
    }
    QTextDocument *document = text->document();
    const QStringList parts = term.split(QLatin1Char('\n'));
    const int blockCount = document->blockCount();
    if (parts.size() == 1)
    {
        for (int block = qMax(0, fromBlock); block < blockCount; ++block)
        {
            const QString line = document->findBlockByNumber(block).text();
            int pos = line.indexOf(term);
            const int termLength = static_cast<int>(term.size());
            while (pos >= 0)
            {
                spans->append(LogHighlightSpan{block, pos, pos + termLength});
                pos = line.indexOf(term, pos + termLength);
            }
        }
        return;
    }
    for (int block = qMax(0, fromBlock); block + parts.size() <= blockCount; ++block)
    {
        if (isMultilineTermAt(document, block, parts))
        {
            appendMultilineSpans(document, block, parts, spans);
            block += parts.size() - 1; /* 同一处只记一次，别让后面的块重复命中 */
        }
    }
}

/* 把「块号 + 块内起止」换成带选区的文本光标。参数：span 是一段高亮。返回：光标。 */
QTextCursor LogView::Impl::cursorForSpan(const LogHighlightSpan &span) const
{
    QTextCursor cursor(text->document()->findBlockByNumber(span.block));
    cursor.setPosition(cursor.position() + span.start);
    cursor.setPosition(cursor.position() + (span.end - span.start), QTextCursor::KeepAnchor);
    return cursor;
}

/*
 * 把一条高亮词在 [fromBlock, 末尾) 的所有命中段记到对应块上。
 * 参数：term 高亮词，color 槽位底色，fromBlock 起始块号。返回：无。
 */
void LogView::Impl::addSpanSelections(const QString &term, const QString &color, int fromBlock)
{
    QList<LogHighlightSpan> spans;
    collectSpans(term, fromBlock, &spans);
    for (const LogHighlightSpan &span : spans)
    {
        QTextEdit::ExtraSelection selection;
        selection.cursor = cursorForSpan(span);
        selection.format.setBackground(QColor(color));
        selection.format.setForeground(QColor(QLatin1String(kHighlightForeground)));
        slotSelections[span.block].append(selection);
    }
}

/* 丢掉 fromBlock 及之后各块已记的底色段：重算前先清旧，避免同一段叠两层。参数：fromBlock 起始块号。 */
void LogView::Impl::clearSlotSelections(int fromBlock)
{
    const QList<int> keys = slotSelections.keys();
    for (const int key : keys)
    {
        if (key >= fromBlock)
        {
            slotSelections.remove(key);
        }
    }
}

/*
 * 从 fromBlock 起重新算槽位底色。
 * 参数：fromBlock 起始块号。返回：无。
 * 新行追加时只重算尾部并回看几块，跨行词首段落在旧块里的命中也能重算出来。
 */
void LogView::Impl::extendHighlights(int fromBlock)
{
    const int begin = qMax(0, fromBlock);
    clearSlotSelections(begin);
    for (auto it = highlightTerms.constBegin(); it != highlightTerms.constEnd(); ++it)
    {
        addSpanSelections(it.value(), highlightColorOf(it.key()), begin);
    }
    scanFromBlock = text->document()->blockCount();
    rebuildExtraSelections();
}

/* 把槽位底色与命中行底色合成一次交给正文（后加的盖在上层）。参数：无。返回：无。 */
void LogView::Impl::rebuildExtraSelections()
{
    QList<QTextEdit::ExtraSelection> selections;
    for (const QList<QTextEdit::ExtraSelection> &bucket : slotSelections)
    {
        selections.append(bucket);
    }
    selections.append(matchSelection);
    text->setExtraSelections(selections);
}

/*
 * 重建整屏后重新铺底色。
 * 参数：无。返回：无。命中行跟着缓冲里的当前命中序号；槽位底色整屏重扫。
 */
void LogView::Impl::reapplyDecorations()
{
    const int matchIndex = buffer != nullptr ? buffer->matchPosition() - 1 : -1;
    rebuildMatchSelection(blockOfMatchRow(matchIndex));
    slotSelections.clear();
    scanFromBlock = 0;
    if (highlightTerms.isEmpty())
    {
        rebuildExtraSelections();
        return;
    }
    extendHighlights(0);
}

/* 槽位变了以后整屏重算底色。参数：无。返回：无。只有用户按键或换主题走这里，不跟每拍追加走。 */
void LogView::Impl::rebuildHighlights()
{
    slotSelections.clear();
    scanFromBlock = 0;
    extendHighlights(0);
}

/*
 * 跨行高亮词最长跨几行，追加新行时要回看这么多块。
 * 参数：无。返回：需要回看的块数（单行词返回 0）。
 */
int LogView::Impl::lookbackBlocks() const
{
    int lines = 1;
    for (const QString &term : highlightTerms)
    {
        lines = qMax(lines, term.count(QLatin1Char('\n')) + 1);
    }
    return lines - 1;
}

/*
 * 数字键 1~9：把当前选中文本放进该槽。
 * 参数：slot 是 1~9。返回：无。
 * 语义同 logview.py:807-819：有选区就入槽（同词再按取消），没选区就清掉该槽；
 * 跨行选区的段落分隔符先换成换行符再存（QPlainTextEdit 用 U+2029 分行）。
 */
void LogView::Impl::applyHighlightSlot(int slot)
{
    QString term = text->textCursor().selectedText();
    term.replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
    if (term.trimmed().isEmpty() || highlightTerms.value(slot) == term)
    {
        highlightTerms.remove(slot);
    }
    else
    {
        highlightTerms.insert(slot, term);
    }
    rebuildHighlights();
}

/* 数字键 0：清空全部高亮槽（FB-109）。参数：无。返回：无。 */
void LogView::Impl::clearHighlights()
{
    highlightTerms.clear();
    rebuildHighlights();
}

/*
 * 拦数字键：焦点在正文里时也要能按 1~9 / 0 设置或清除高亮槽（FB-108/FB-109）。
 * 参数：watched 是装过滤器的对象，event 是事件。返回：true 表示已消费。
 * Ctrl/Alt 组合不拦，留给系统快捷键；小键盘数字的 key() 同样是 Key_0..Key_9。
 */
bool LogView::Impl::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() != QEvent::KeyPress)
    {
        return QObject::eventFilter(watched, event);
    }
    QKeyEvent *key = static_cast<QKeyEvent *>(event);
    if (key->modifiers().testFlag(Qt::ControlModifier) || key->modifiers().testFlag(Qt::AltModifier))
    {
        return QObject::eventFilter(watched, event);
    }
    if (key->key() == Qt::Key_0)
    {
        clearHighlights();
        return true;
    }
    if (key->key() >= Qt::Key_1 && key->key() <= Qt::Key_9)
    {
        applyHighlightSlot(key->key() - Qt::Key_0);
        return true;
    }
    return QObject::eventFilter(watched, event);
}

/* 取高亮槽副本。参数：无。返回：槽号 → 词的副本，改它不影响内部状态（FB-110）。 */
QMap<int, QString> LogView::highlightTerms() const
{
    return m_impl->highlightTerms;
}
} // namespace pages
