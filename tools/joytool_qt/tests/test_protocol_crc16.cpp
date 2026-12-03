#include <QtTest>

#include "protocol/crc16.h"

// CRC16-XMODEM 单测：覆盖基线表 FB-192、FB-203。
// 向量不是抄来的常数，全部按源码算法推算：
//   表项规则：c = b<<8；重复 8 次 { c 最高位为 1 时 c = ((c<<1) & 0xFFFF) ^ 0x1021，否则 c = (c<<1) & 0xFFFF }。
//   逐字节规则：crc = ((crc<<8) & 0xFFFF) ^ 表[(crc>>8) ^ 当前字节]。
// 0x31("1") 表项推算：0x3100 → 0x6200 → 0xC400 → 0x9821 → 0x2063 → 0x40C6 → 0x818C → 0x1339 → 0x2672。
// 0x41("A") 表项推算：0x4100 → 0x8200 → 0x1421 → 0x2842 → 0x5084 → 0xA108 → 0x5231 → 0xA462 → 0x58E5。
// 0x0C 表项推算：0x0C00 → 0x1800 → 0x3000 → 0x6000 → 0xC000 → 0x9021 → 0x3063 → 0x60C6 → 0xC18C。
// 于是 crc("A") = 0x58E5，crc("AT") = (0x58E5<<8 & 0xFFFF=0xE500) ^ 表[0x58^0x54=0x0C] = 0xE500^0xC18C = 0x248C。

class TestProtocolCrc16 : public QObject
{
    Q_OBJECT

private slots:
    // FB-203：空输入回到初值 0。
    void emptyInputKeepsInitialValue();
    // FB-203：ASCII "123456789" 得 0x31C3。
    void knownNineByteVector();
    // 单字节 "1"(0x31) 得表项 0x2672，推算过程见文件头。
    void singleByteVector();
    // 两字节 "AT" 得 0x248C，推算过程见文件头。
    void twoByteVector();
    // 4 个 0xFF 得 0x99CF。
    void allOnesVector();
    // XModem 128 字节全 0 载荷得 0，说明全 0 块不会误判成坏包。
    void zeroBlockVector();
    // 分段喂与一次喂结果相同。
    void incrementalMatchesOneShot();
    // reset 后重新开始算，不带上一次的残值。
    void resetStartsOver();
    // 改动任一字节都会让 CRC 变化，坏包能被认出来。
    void corruptedPayloadChangesCrc();
};

void TestProtocolCrc16::emptyInputKeepsInitialValue()
{
    QCOMPARE(protocol::crc16Xmodem(QByteArray()), quint16(0x0000));
    QCOMPARE(protocol::crc16Xmodem(QByteArray()), quint16(0));
}

void TestProtocolCrc16::knownNineByteVector()
{
    QCOMPARE(protocol::crc16Xmodem(QByteArray("123456789")), quint16(0x31C3));
}

void TestProtocolCrc16::singleByteVector()
{
    QCOMPARE(protocol::crc16Xmodem(QByteArray("1")), quint16(0x2672));
}

void TestProtocolCrc16::twoByteVector()
{
    QCOMPARE(protocol::crc16Xmodem(QByteArray("AT")), quint16(0x248C));
}

void TestProtocolCrc16::allOnesVector()
{
    const QByteArray payload = QByteArray(4, static_cast<char>(0xFF));
    QCOMPARE(protocol::crc16Xmodem(payload), quint16(0x99CF));
}

void TestProtocolCrc16::zeroBlockVector()
{
    QCOMPARE(protocol::crc16Xmodem(QByteArray(128, static_cast<char>(0x00))), quint16(0x0000));
}

void TestProtocolCrc16::incrementalMatchesOneShot()
{
    const QByteArray whole("123456789");
    protocol::Crc16Xmodem crc;
    crc.update(whole.left(4));
    crc.update(whole.mid(4, 3));
    crc.update(whole.mid(7));
    QCOMPARE(crc.value(), quint16(0x31C3));
    QCOMPARE(crc.value(), protocol::crc16Xmodem(whole));
    // 空段不影响结果。
    crc.update(QByteArray());
    QCOMPARE(crc.value(), quint16(0x31C3));
}

void TestProtocolCrc16::resetStartsOver()
{
    protocol::Crc16Xmodem crc;
    crc.update(QByteArray("123456789"));
    crc.reset();
    QCOMPARE(crc.value(), quint16(0));
    crc.update(QByteArray("AT"));
    QCOMPARE(crc.value(), quint16(0x248C));
}

void TestProtocolCrc16::corruptedPayloadChangesCrc()
{
    QVERIFY(protocol::crc16Xmodem(QByteArray("123456789"))
        != protocol::crc16Xmodem(QByteArray("123456780")));
}

QTEST_GUILESS_MAIN(TestProtocolCrc16)

#include "test_protocol_crc16.moc"
