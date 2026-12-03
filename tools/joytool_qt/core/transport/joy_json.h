#pragma once

#include <QJsonObject>
#include <QJsonValue>
#include <QString>

// 云端帧的 JSON 文本与摘要：紧凑/缩进文本、标量转文本、code 判定、下行帧摘要。
// 纯计算：不读文件、不打日志、不持有状态，任意线程可调用。
//
// 对象 ──► jsonCompactText / jsonIndentedText ──► 上行帧文本 / 原始帧标签
// 下行帧 ──► summarizeRx ──► 帧列表里的摘要文字

namespace transport
{
// 紧凑 JSON，字段名与源码一致；键序由 QJsonObject 排序，与 Python 的插入顺序不同。
QString jsonCompactText(const QJsonObject &object);

// 缩进 JSON，给原始帧标签显示用。
QString jsonIndentedText(const QJsonObject &object);

// 把 JSON 标量打成 Python %s 的文本；缺失或 null 打成 None。
QString jsonScalarText(const QJsonValue &value);

// 服务端用 code==0 表示成功。
bool isZeroCode(const QJsonValue &value);

// 按 contentType 与 content 生成下行帧摘要，规则照 joyinside_client.py:426-443。
QString summarizeRx(const QString &contentType, const QJsonObject &content);
}
