#include "protocol/resp_spec.h"

#include <optional>

#include "protocol/at.h"

namespace protocol
{
namespace
{
// 回包命令字在请求命令字上按位或这一位，是固件约定。
constexpr quint16 kResponseCommandBit = 0x8000;

// 同一回包命令字已被别的命令占用时按名字决定留不留名：同名留，不同名清空。
QString resolveName(const QHash<quint16, RespSpecEntry> &spec, quint16 commandId, const QString &name)
{
    const auto existing = spec.constFind(commandId);
    if (existing == spec.constEnd())
    {
        return name;
    }
    if (existing->name == name)
    {
        return name;
    }
    return QString();
}
}

// 按命令表重建回包对照表，规则与 Python 的 _build_rsp_spec 逐条对应。
// sources 为命令表里的每一条命令，顺序与表格一致。
// 返回 回包命令字 → 名称与解码类型；没有 fmt 或解析不出请求命令字的命令不参与。
QHash<quint16, RespSpecEntry> buildResponseSpec(const QVector<RespSpecSource> &sources)
{
    QHash<quint16, RespSpecEntry> spec;
    for (const RespSpecSource &source : sources)
    {
        if (source.formatName.isEmpty())
        {
            continue;
        }
        const std::optional<quint16> requestAid = requestAidOf(source.data, source.isHex);
        if (!requestAid.has_value())
        {
            continue;
        }
        const quint16 responseAid = static_cast<quint16>(*requestAid | kResponseCommandBit);
        RespSpecEntry entry;
        entry.commandId = responseAid;
        entry.name = resolveName(spec, responseAid, source.name);
        entry.kind = fmtKindFromName(source.formatName);
        spec.insert(responseAid, entry);
    }
    return spec;
}
}
