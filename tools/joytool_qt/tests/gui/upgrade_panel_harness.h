#pragma once

// 升级页界面单测的共用夹具：假串口 + 最小运行环境 + 帧/日志断言小工具。
// 两个用例文件分开包含它（test_upgrade_panel.cpp 管界面、前置校验与取消/失败收尾，
// test_upgrade_panel_lota.cpp 管进入桥接与 CIAS 分片协议），内容都放在匿名命名空间里，
// 每个用例进程各得一份，不会跨文件产生重复定义。
// 注意：CMake 只把 tests/gui/*.cpp 当用例，本头不会单独编成可执行文件。

#include <QFile>
#include <QLabel>
#include <QMutex>
#include <QMutexLocker>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>

#include "model/log_buffer.h"
#include "pages/serial/SerialBus.h"
#include "pages/serial/UpgradePanel.h"
#include "protocol/at.h"
#include "protocol/cias.h"
#include "transport/byte_port.h"

namespace
{
/* 假串口：会话在工作线程读写，用例在测试线程喂字节，全部加锁。 */
class FakeBytePort : public transport::BytePort
{
public:
    explicit FakeBytePort(QObject *parent = nullptr)
        : transport::BytePort(parent)
    {
    }

    bool openPort(const QString &portName, int baudRate) override
    {
        Q_UNUSED(portName)
        Q_UNUSED(baudRate)
        QMutexLocker locker(&m_lock);
        m_open = true;
        return true;
    }

    void closePort() override
    {
        QMutexLocker locker(&m_lock);
        m_open = false;
    }

    bool isOpen() const override
    {
        QMutexLocker locker(&m_lock);
        return m_open;
    }

    qint64 writeBytes(const QByteArray &bytes) override
    {
        QMutexLocker locker(&m_lock);
        m_written += bytes;
        return bytes.size();
    }

    void setDtr(bool high) override
    {
        Q_UNUSED(high)
    }

    void setRts(bool high) override
    {
        Q_UNUSED(high)
    }

    int bytesAvailable() const override
    {
        QMutexLocker locker(&m_lock);
        return m_pending.size();
    }

    QByteArray readBytes(int maxBytes) override
    {
        QMutexLocker locker(&m_lock);
        const QByteArray out = m_pending.left(maxBytes);
        m_pending.remove(0, out.size());
        return out;
    }

    quint16 vendorId() const override
    {
        return 0x303A;
    }

    int readTimeoutMs() const override
    {
        return transport::kSerialReadTimeoutMs;
    }

    /* 喂一段设备字节并通知会话可读。参数说明：bytes 设备输出。返回：无。 */
    void feed(const QByteArray &bytes)
    {
        {
            QMutexLocker locker(&m_lock);
            m_pending += bytes;
        }
        emit readyRead();
    }

    /* 会话写出的全部字节。参数说明：无。返回：字节串副本。 */
    QByteArray written() const
    {
        QMutexLocker locker(&m_lock);
        return m_written;
    }

private:
    mutable QMutex m_lock;   /* 保护下面全部字段：读写跨两个线程 */
    QByteArray m_pending;    /* 还没被会话读走的字节 */
    QByteArray m_written;    /* 会话写出的字节 */
    bool m_open = false;     /* 端口是否打开 */
};

/* 一套跑升级流程的最小环境：假端口 + 真实总线 + 升级页（时间参数压到毫秒级）。 */
struct Rig
{
    FakeBytePort port;
    pages::SerialBus bus;
    pages::UpgradePanel panel;

    Rig()
        : panel(&bus)
    {
        panel.setTiming({100, 100, 5, 5});
    }

    /* 起监视并等端口打开。参数说明：无。返回：true 表示串口已打开。 */
    bool connectPort()
    {
        bus.setPortOverride(&port);
        const bool started = bus.startMonitor(QStringLiteral("COM7"), QStringLiteral("115200"), false);
        return started && QTest::qWaitFor([this]()
        {
            return bus.isOpen();
        }, 2000);
    }
};

/* 4 字节小端整数，用来造设备 ack 与比对分片序号。参数说明：value 数值。返回：4 字节。 */
inline QByteArray littleEndian32(quint32 value)
{
    QByteArray bytes(sizeof(quint32), '\0');
    qToLittleEndian(value, reinterpret_cast<uchar *>(bytes.data()));
    return bytes;
}

/* 写一份固件文件。参数说明：dir 临时目录，size 字节数。返回：文件路径。 */
inline QString writeFirmware(const QTemporaryDir &dir, int size)
{
    const QString path = dir.filePath(QStringLiteral("fw_ota.bin"));
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
    {
        return QString();
    }
    QByteArray content(size, '\0');
    for (int index = 0; index < size; ++index)
    {
        content[index] = static_cast<char>(index % 251);
    }
    file.write(content);
    file.close();
    return path;
}

/* 按 CIAS 帧头逐个走过写出流，找第 index 个指定命令字的帧。 */
/* 参数说明：written 写的字节，commandId 命令字，index 第几个（0 起），payloadOut 负载出口。 */
/* 返回：true 表示找到了这一帧（负载可能为空，例如 OTA_START 的确认）。 */
inline bool findCiasPayload(const QByteArray &written, quint16 commandId, int index,
                            QByteArray *payloadOut)
{
    const QByteArray magic = QByteArray::fromHex("A5A55A5A");
    int matched = 0;
    int offset = written.indexOf(magic);
    while (offset >= 0 && offset + protocol::kCiasHeaderSize <= written.size())
    {
        const char *base = written.constData() + offset;
        const quint16 cmd = qFromLittleEndian<quint16>(reinterpret_cast<const uchar *>(base + 6));
        const quint16 length = qFromLittleEndian<quint16>(reinterpret_cast<const uchar *>(base + 8));
        if (cmd == commandId)
        {
            if (matched == index)
            {
                if (payloadOut != nullptr)
                {
                    *payloadOut = written.mid(offset + protocol::kCiasHeaderSize, length);
                }
                return true;
            }
            matched += 1;
        }
        offset = written.indexOf(magic, offset + protocol::kCiasHeaderSize + length);
    }
    return false;
}

/* 写出流里出现了几个指定命令字的 CIAS 帧。参数说明：written 写的字节，commandId 命令字。返回：个数。 */
inline int countCiasFrames(const QByteArray &written, quint16 commandId)
{
    int count = 0;
    while (findCiasPayload(written, commandId, count, nullptr))
    {
        count += 1;
    }
    return count;
}

/* 日志缓冲里是否已经有一模一样的行（先替视图把待取行搬进存储）。 */
/* 参数说明：bus 串口总线，text 行文本。返回：命中为真。 */
inline bool hasLogLine(pages::SerialBus &bus, const QString &text)
{
    joytool::LogBuffer *buffer = bus.logBuffer();
    buffer->takeVisibleBatch();
    for (int index = 0; index < buffer->totalCount(); ++index)
    {
        if (buffer->lineAt(index).text == text)
        {
            return true;
        }
    }
    return false;
}

/* 状态行当前文字。参数说明：panel 升级页。返回：标签文本。 */
inline QString statusText(pages::UpgradePanel &panel)
{
    QLabel *label = panel.findChild<QLabel *>(QStringLiteral("upgradeStatusLabel"));
    return label == nullptr ? QString() : label->text();
}

/* 等状态行变成指定文案。参数说明：panel 升级页，text 期望文案，timeoutMs 超时。返回：true 表示等到了。 */
inline bool waitForStatus(pages::UpgradePanel &panel, const QString &text, int timeoutMs = 3000)
{
    return QTest::qWaitFor([&panel, &text]()
    {
        return statusText(panel) == text;
    }, timeoutMs);
}

/* 等端口写出里某个命令字的 CIAS 帧达到指定个数。 */
/* 参数说明：port 假端口，commandId 命令字，atLeast 至少几个，timeoutMs 超时。返回：true 表示等到了。 */
inline bool waitForCiasFrames(FakeBytePort &port, quint16 commandId, int atLeast,
                              int timeoutMs = 3000)
{
    return QTest::qWaitFor([&port, commandId, atLeast]()
    {
        return countCiasFrames(port.written(), commandId) >= atLeast;
    }, timeoutMs);
}
}
