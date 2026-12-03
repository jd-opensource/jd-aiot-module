#pragma once

#include <QByteArray>
#include <QString>

// AT 回包负载按命令表声明的类型转成可读文本，规则与 Python 的 fmt_at_payload 一致。
// 支持的写法只有 str/u8/u16/u32/status/audio_test/raw，认不出的写法按自动规则转换。
// 纯计算：不读文件、不打日志、不持有状态，任意线程可同时调用。

namespace protocol
{
// 负载解码类型，与命令表 fmt 字段的取值一一对应；Auto 是认不出时的兜底规则。
enum class FmtKind
{
    Auto,
    Str,
    U8,
    U16,
    U32,
    Status,
    AudioTest,
    Raw
};

// 把命令表 fmt 字段的文本转成枚举，空串或认不出的写法一律归 Auto。
FmtKind fmtKindFromName(const QString &name);

// 按类型把负载转成可读文本，负载长度不够该类型时退回自动规则。
QString formatPayload(const QByteArray &payload, FmtKind kind);
}
