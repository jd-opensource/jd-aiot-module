#include "protocol/crc16.h"

#include <array>
#include <cstddef>

namespace protocol
{
namespace
{
// 一个字节的位数：生成查表时每个入口项要移 8 次。
constexpr int kBitsPerByte = 8;
// XMODEM-CRC16 固定多项式。
constexpr quint16 kPolynomial = 0x1021;
// 16 位最高位掩码，用来判断移位前的最高位是否为 1。
constexpr quint16 kTopBitMask = 0x8000;
// 查表项数：一个字节有 256 种取值。
constexpr int kTableEntryCount = 256;

// 按源码同一算法预先算好 256 项查表：运行时每字节一次查表，取代逐位 8 次循环。
constexpr std::array<quint16, kTableEntryCount> makeCrcTable()
{
    std::array<quint16, kTableEntryCount> table{};
    for (int entry = 0; entry < kTableEntryCount; ++entry)
    {
        quint16 remainder = static_cast<quint16>(entry << kBitsPerByte);
        for (int bit = 0; bit < kBitsPerByte; ++bit)
        {
            const bool topBitSet = (remainder & kTopBitMask) != 0;
            remainder = static_cast<quint16>(remainder << 1);
            if (topBitSet)
            {
                remainder = static_cast<quint16>(remainder ^ kPolynomial);
            }
        }
        table[static_cast<std::size_t>(entry)] = remainder;
    }
    return table;
}

constexpr std::array<quint16, kTableEntryCount> kCrcTable = makeCrcTable();
}

// 把累加值恢复成初值 0，供下一条数据从头开始算。无参数、无返回值。
void Crc16Xmodem::reset()
{
    m_crc = 0;
}

// 把 data 这段字节接到已算过的数据后面继续算。
// data 为本次新到的字节，可以是任意长度；分几次喂与一次喂完结果相同。无返回值。
void Crc16Xmodem::update(const QByteArray &data)
{
    for (const char rawByte : data)
    {
        const quint8 tableIndex = static_cast<quint8>((m_crc >> 8) ^ static_cast<quint8>(rawByte));
        m_crc = static_cast<quint16>((m_crc << 8) ^ kCrcTable[tableIndex]);
    }
}

// 返回当前累计的 16 位 CRC。无参数；一个字节都没喂过时返回初值 0。
quint16 Crc16Xmodem::value() const
{
    return m_crc;
}

// 一次算完 data 整段的 CRC16-XMODEM。
// data 为待校验字节；返回 16 位 CRC，空输入返回 0。
quint16 crc16Xmodem(const QByteArray &data)
{
    Crc16Xmodem crc;
    crc.update(data);
    return crc.value();
}
}
