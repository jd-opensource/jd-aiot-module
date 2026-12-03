#pragma once

#include <QByteArray>
#include <QVector>
#include <QtGlobal>

// CIAS 帧：PC 经 ESP32 桥接直连 US673 时使用，帧头 16 字节全部小端，依次是
// magic + 校验和 + 命令字 + 负载长度 + 版本 + 固定填充，帧头后紧跟负载。
// 线程约束：CiasStreamSplitter 不线程安全，只允许同一个读取线程 append/takeFrames；其余函数纯计算。
//
// 字节流 ──► CiasStreamSplitter::append ──► takeFrames() ──► 命令字 + 负载
//                       └─ magic 前的杂字节丢弃，magic 被读切断时留末尾 3 字节

namespace protocol
{
// 帧开头固定的 magic，小端落盘成 A5 A5 5A 5A。
constexpr quint32 kCiasMagic = 0x5A5AA5A5;
// 帧头里携带的协议版本。
constexpr quint16 kCiasVersion = 0x0001;
// 帧头里固定填充值。
constexpr quint32 kCiasDefaultFill = 0x12345678;
// 帧头固定 16 字节。
constexpr int kCiasHeaderSize = 16;

// 一帧 CIAS 回包拆出来的字段。
struct CiasFrame
{
    quint16 commandId = 0;      // 命令字，帧头偏移 6 处的小端 2 字节
    quint16 checksum = 0;       // 帧头里带来的校验和，可交给 hasValidCiasChecksum 核对
    QByteArray payload;         // 负载，长度取自帧头偏移 8 处
};

// 按 Python 的 CIAS 帧格式组一帧，校验和只算负载字节和。
QByteArray buildCiasFrame(quint16 commandId, const QByteArray &payload = QByteArray());

// 负载字节求和取低 16 位，空负载得到 0。
quint16 ciasChecksumOf(const QByteArray &payload);

// 核对帧头带来的校验和与负载重新算出的值是否一致。
bool hasValidCiasChecksum(const CiasFrame &frame);

// 从字节流里按 magic 抽帧，半个帧留在内部等下次 append 拼回。
class CiasStreamSplitter
{
public:
    void append(const QByteArray &bytes);
    QVector<CiasFrame> takeFrames();
    int pendingByteCount() const;
    void clear();

private:
    QByteArray m_buffer;
    QVector<CiasFrame> m_frames;
};
}
