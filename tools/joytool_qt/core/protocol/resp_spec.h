#pragma once

#include <QHash>
#include <QString>
#include <QVector>
#include <QtGlobal>

#include "protocol/fmt.h"

// 回包命令字到「名称 + 解码类型」的对照表，规则与 Python 的 _build_rsp_spec 一致：
// 只有带 fmt 的命令参与；回包命令字 = 请求命令字 | 0x8000；
// 同一个回包命令字被多条不同名命令占用时名称置空，回包行只显示命令字。
// 纯计算：不读文件、不打日志、不持有状态，任意线程可调用。

namespace protocol
{
// 一条命令里建表要用到的字段，与命令表 JSON 的这一项对应。
struct RespSpecSource
{
    QString data;               // 发送数据文本，用来取请求命令字
    bool isHex = true;          // data 是否按十六进制解释
    QString formatName;         // fmt 字段，空表示这条命令不解析回包
    QString name;               // 回包名，取 response_label，没有就用 label
};

// 建表结果的一行。
struct RespSpecEntry
{
    quint16 commandId = 0;          // 回包命令字
    QString name;                   // 回包名，多条不同名命令共用时为空
    FmtKind kind = FmtKind::Auto;   // 负载解码类型
};

// 按命令表建对照表，返回 回包命令字 → 名称与解码类型。
QHash<quint16, RespSpecEntry> buildResponseSpec(const QVector<RespSpecSource> &sources);
}
