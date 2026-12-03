#pragma once

#include <QByteArray>
#include <QString>
#include <QVector>
#include <QtGlobal>

#include <optional>

// AT 帧与设备文本行：从一条混合字节流里切出 AT 回包帧和普通日志行，并解析帧里的字段。
// 帧格式 = 41 54 00 01 + 命令字(2B 大端) + 负载长度(2B 大端) + 负载 + 校验和(前面全部字节和 & 0xFF)。
// 线程约束：AtStreamSplitter 不线程安全，只允许同一个读取线程调用 append/takeEvents。
// 其余函数都是纯计算，任意线程可同时调用，不读文件、不打日志。
//
// 字节流 ──► AtStreamSplitter::append ──► takeEvents() ──► 文本行
//                       │                              └─► 回包帧(命令字+负载)
//                       └─ 没凑成整行/整帧的字节留在内部缓冲

namespace protocol
{
// 一整帧 AT 回包拆出来的字段。
struct AtFrame
{
    quint16 commandId = 0;      // 命令字，帧字节 4-5 大端拼成
    QByteArray payload;         // 负载，长度取自帧字节 6-7
    QByteArray raw;             // 整帧原始字节，含末尾校验和
};

// findAtFrame 的查找结果。
struct AtFrameSearch
{
    int index = -1;             // 帧头在缓冲区里的下标；-1 表示没有可信帧头
    int totalLength = 0;        // 整帧字节数(帧头到校验和)；index 为 -1 时无意义
    bool complete = false;      // true=字节到齐且校验和正确；false=帧头可信但字节还不够
};

// 事件类型：一行设备日志，或一整帧 AT 回包。
enum class AtEventKind
{
    TextLine,
    Frame
};

// append 之后从 takeEvents 取走的一条事件。
struct AtEvent
{
    AtEventKind kind = AtEventKind::TextLine;   // 这条事件是文本行还是回包帧
    QString text;                               // kind=TextLine 时有效：去掉行尾 \r 与颜色码
    AtFrame frame;                              // kind=Frame 时有效：拆好的回包字段
};

// 从混流里切出文本行与回包帧，没凑整的半帧留在内部等下次 append 拼回。
class AtStreamSplitter
{
public:
    void append(const QByteArray &bytes);
    QVector<AtEvent> takeEvents();
    int pendingByteCount() const;
    void clear();

private:
    QByteArray m_buffer;
    QVector<AtEvent> m_events;
};

// 从缓冲区里找第一个可信 AT 帧，判定规则与 Python 的 _find_at_frame 一致。
AtFrameSearch findAtFrame(const QByteArray &buffer);

// 按 Python 的帧格式组一帧：名称表里的命令字 + 负载 + 全帧字节和低 8 位。
QByteArray buildAtFrame(quint16 commandId, const QByteArray &payload = QByteArray());

// 把 findAtFrame 判定为完整的一帧拆成命令字/负载/原始字节。
AtFrame parseAtFrame(const QByteArray &frame);

// 从一行日志开头取等级字母 V/D/I/W/E，认不出返回 "RAW"。
QString parseLevel(const QString &line);

// 从命令表的 data 文本取请求命令字；非 HEX、文本非法、不足 8 字节或帧头不对都返回空。
std::optional<quint16> requestAidOf(const QString &data, bool isHex);
}
