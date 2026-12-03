#include "transport/joy_json.h"

#include <QJsonDocument>

namespace transport
{
namespace
{
// 有声书下行帧摘要：PLAY 带书名与章节，其它事件只报事件名。
QString summarizeBook(const QString &eventType, const QJsonObject &content)
{
    if (eventType != QLatin1String("AUDIO_BOOK_PLAY"))
    {
        return eventType;
    }
    const QJsonObject eventData = content.value(QStringLiteral("eventData")).toObject();
    return QStringLiteral("PLAY book=%1 chapter=%2")
        .arg(jsonScalarText(eventData.value(QStringLiteral("bookId"))))
        .arg(jsonScalarText(eventData.value(QStringLiteral("chapterId"))));
}
}

// 功能：把对象压成紧凑 JSON 文本。
// 参数说明：object 是要序列化的对象。
// 返回：UTF-8 解码后的文本，没有换行。
QString jsonCompactText(const QJsonObject &object)
{
    return QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact));
}

// 功能：把对象序列化成缩进 JSON 文本，给原始帧标签显示。
// 参数说明：object 是要序列化的对象。
// 返回：两空格缩进的多行文本。
QString jsonIndentedText(const QJsonObject &object)
{
    return QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Indented));
}

// 功能：把 JSON 标量打成 Python %s 的文本，缺失与 null 都打 None。
// 参数说明：value 是待转的 JSON 值。
// 返回：给日志或摘要用的文本。
QString jsonScalarText(const QJsonValue &value)
{
    if (value.isUndefined() || value.isNull())
    {
        return QStringLiteral("None");
    }
    if (value.isBool())
    {
        return value.toBool() ? QStringLiteral("True") : QStringLiteral("False");
    }
    if (value.isDouble())
    {
        return QString::number(value.toDouble(), 'g', 15);
    }
    return value.toString();
}

// 功能：判断回包里的 code 是否为 0。
// 参数说明：value 是回包的 code 字段。
// 返回：true 表示成功码；缺失或非数值都算失败。
bool isZeroCode(const QJsonValue &value)
{
    return value.isDouble() && value.toDouble() == 0.0;
}

// 功能：按帧类型生成摘要，规则照 joyinside_client.py:426-443。
// 参数说明：contentType 帧类型，content 帧内容对象。
// 返回：帧列表里显示的一行摘要。
QString summarizeRx(const QString &contentType, const QJsonObject &content)
{
    const QString eventType = content.value(QStringLiteral("eventType")).toString();
    if (contentType == QLatin1String("EVENT"))
    {
        return eventType;
    }
    if (contentType == QLatin1String("ASR"))
    {
        return QStringLiteral("%1 %2: %3")
            .arg(content.value(QStringLiteral("textType")).toString())
            .arg(eventType)
            .arg(content.value(QStringLiteral("text")).toString());
    }
    if (contentType == QLatin1String("AUDIO_BOOK"))
    {
        return summarizeBook(eventType, content);
    }
    if (contentType == QLatin1String("TTS"))
    {
        return QStringLiteral("audioBase64 len=%1")
            .arg(content.value(QStringLiteral("audioBase64")).toString().size());
    }
    return contentType;
}
}
