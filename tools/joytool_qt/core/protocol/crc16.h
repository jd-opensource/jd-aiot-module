#pragma once

#include <QByteArray>
#include <QtGlobal>

// CRC16-XMODEM：多项式 0x1021、初值 0、输入输出都不翻转，与 XModem 收包使用的算法一致。
// 只做计算，不持有全局状态、不读文件、不打日志，任意线程可同时调用。
// 分段喂数据用 Crc16Xmodem 小对象：它只保存一个 16 位累加值，不缓存输入字节。

namespace protocol
{
quint16 crc16Xmodem(const QByteArray &data);

class Crc16Xmodem
{
public:
    void reset();
    void update(const QByteArray &data);
    quint16 value() const;

private:
    quint16 m_crc = 0;
};
}
