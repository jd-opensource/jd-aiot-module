#include "protocol/cias.h"

namespace protocol
{
namespace
{
// 帧头里校验和的偏移。
constexpr int kCiasChecksumOffset = 4;
// 帧头里命令字的偏移。
constexpr int kCiasCommandIdOffset = 6;
// 帧头里负载长度的偏移。
constexpr int kCiasLengthOffset = 8;
// magic 占 4 个字节。
constexpr int kCiasMagicSize = 4;
// 找帧时允许的最大负载长度：超过它的候选 magic 是假的，前移一字节重找。
constexpr quint16 kCiasSearchPayloadLimit = 2048;
// 一个字节的位数，按小端拼数值时用。
constexpr int kBitsPerByte = 8;
// 低 8 位掩码。
constexpr quint32 kByteMask = 0xFF;
// 低 16 位掩码，求和取低 16 位当校验和。
constexpr quint32 kWordMask = 0xFFFF;

// 帧 magic 的原始字节，小端所以是 A5 A5 5A 5A。
const QByteArray &ciasMagicBytes()
{
    static const QByteArray magic = QByteArray::fromHex("A5A55A5A");
    return magic;
}

// 从 offset 处按小端读 2 字节，调用方保证 offset+1 在范围内。
quint16 readLittleEndian16At(const QByteArray &data, int offset)
{
    const int low = static_cast<quint8>(data.at(offset));
    const int high = static_cast<quint8>(data.at(offset + 1));
    return static_cast<quint16>((high << kBitsPerByte) | low);
}

// 按小端往 out 末尾追加 2 字节。
void appendLittleEndian16(QByteArray &out, quint16 value)
{
    out.append(static_cast<char>(value & kByteMask));
    out.append(static_cast<char>((value >> kBitsPerByte) & kByteMask));
}

// 按小端往 out 末尾追加 4 字节。
void appendLittleEndian32(QByteArray &out, quint32 value)
{
    out.append(static_cast<char>(value & kByteMask));
    out.append(static_cast<char>((value >> kBitsPerByte) & kByteMask));
    out.append(static_cast<char>((value >> (kBitsPerByte * 2)) & kByteMask));
    out.append(static_cast<char>((value >> (kBitsPerByte * 3)) & kByteMask));
}

// 把一整帧 CIAS 字节拆成命令字、校验和与负载，调用方保证帧长与帧头声明一致。
CiasFrame parseFrame(const QByteArray &raw)
{
    CiasFrame frame;
    frame.checksum = readLittleEndian16At(raw, kCiasChecksumOffset);
    frame.commandId = readLittleEndian16At(raw, kCiasCommandIdOffset);
    frame.payload = raw.mid(kCiasHeaderSize);
    return frame;
}

// 没找到 magic 时只留末尾 3 字节，防止 magic 被这次读取切断。
void trimToMagicTail(QByteArray &buffer)
{
    const int keepBytes = kCiasMagicSize - 1;
    if (buffer.size() > keepBytes)
    {
        buffer.remove(0, buffer.size() - keepBytes);
    }
}

// 处理一轮：定位 magic、校验长度、凑满就取走一帧。
// 返回 true 表示刚取走一帧，缓冲区里可能还有帧，调用方继续下一轮。
bool advanceSplit(QByteArray &buffer, QVector<CiasFrame> &frames)
{
    const int magicIndex = buffer.indexOf(ciasMagicBytes());
    if (magicIndex < 0)
    {
        trimToMagicTail(buffer);
        return false;
    }
    if (magicIndex > 0)
    {
        buffer.remove(0, magicIndex);
    }
    if (buffer.size() < kCiasHeaderSize)
    {
        return false;
    }
    const quint16 payloadLength = readLittleEndian16At(buffer, kCiasLengthOffset);
    if (payloadLength > kCiasSearchPayloadLimit)
    {
        buffer.remove(0, 1);
        return true;
    }
    const int frameLength = kCiasHeaderSize + payloadLength;
    if (buffer.size() < frameLength)
    {
        return false;
    }
    frames.append(parseFrame(buffer.left(frameLength)));
    buffer.remove(0, frameLength);
    return true;
}
}

// 负载字节求和取低 16 位，与 Python 组帧时的 checksum 算法一致。
// payload 为负载原始字节；返回 16 位校验和，空负载回到 0。
quint16 ciasChecksumOf(const QByteArray &payload)
{
    quint32 sum = 0;
    for (const char rawByte : payload)
    {
        sum += static_cast<quint8>(rawByte);
    }
    return static_cast<quint16>(sum & kWordMask);
}

// 按 Python 的 CIAS 帧格式组一帧，头部 16 字节小端。
// commandId 为命令字；payload 为负载字节，可为空。
// 返回整帧字节，校验和只覆盖负载部分(帧头里的校验和字段本身不参与)。
QByteArray buildCiasFrame(quint16 commandId, const QByteArray &payload)
{
    QByteArray frame;
    frame.reserve(kCiasHeaderSize + payload.size());
    appendLittleEndian32(frame, kCiasMagic);
    appendLittleEndian16(frame, ciasChecksumOf(payload));
    appendLittleEndian16(frame, commandId);
    appendLittleEndian16(frame, static_cast<quint16>(payload.size()));
    appendLittleEndian16(frame, kCiasVersion);
    appendLittleEndian32(frame, kCiasDefaultFill);
    frame.append(payload);
    return frame;
}

// 核对帧头带来的校验和与负载重算的值是否一致。
// frame 为拆好的帧；返回 true 表示一致，false 表示这一帧负载被改过或帧头不可信。
bool hasValidCiasChecksum(const CiasFrame &frame)
{
    return ciasChecksumOf(frame.payload) == frame.checksum;
}

// 把新到的字节接到缓冲里，按 magic 抽出所有完整的 CIAS 帧。
// bytes 为本次读到的原始字节，长度任意；抽出的帧先堆在内部，等 takeFrames 取走。无返回值。
void CiasStreamSplitter::append(const QByteArray &bytes)
{
    m_buffer.append(bytes);
    bool hasMoreFrames = true;
    while (hasMoreFrames)
    {
        hasMoreFrames = advanceSplit(m_buffer, m_frames);
    }
}

// 取走目前已抽出的全部帧，顺序与字节到达顺序一致。
// 无参数；返回帧列表并清空内部帧队列，没凑满的字节继续留在缓冲里。
QVector<CiasFrame> CiasStreamSplitter::takeFrames()
{
    QVector<CiasFrame> frames = m_frames;
    m_frames.clear();
    return frames;
}

// 返回缓冲里还没凑成整帧的字节数，供上层判断是否有半帧挂着。无参数。
int CiasStreamSplitter::pendingByteCount() const
{
    return m_buffer.size();
}

// 丢掉缓冲里的残余字节与还没取走的帧，退出透传时用。无参数、无返回值。
void CiasStreamSplitter::clear()
{
    m_buffer.clear();
    m_frames.clear();
}
}
