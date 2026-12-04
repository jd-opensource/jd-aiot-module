#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QtGlobal>

// 串口设备的窄接口：把「真实串口」抽成一个可替换的对象，会话状态机只认这个接口，
// 单测就能用假端口驱动真实会话逻辑，不必接硬件。
// 线程约束：创建、打开、读写都必须在同一个线程里做；实现不自己起线程，
// 有字节就发 readyRead，读失败或掉线发 readFailed。
//
// 打开 ──► 写字节 / 拉控制线 ──► readyRead ──► 会话读走字节
//                        └─ readFailed ──► 会话进入等待重连

namespace transport
{
// 源码里串口读超时固定 0.2 秒 (serial_page.py:2605)，会话按它做无数据轮询间隔。
constexpr int kSerialReadTimeoutMs = 200;
// 一次读回调最多取走的字节数，避免大流量时把界面线程拖住。
constexpr int kSerialMaxReadBytes = 4096;

// 串口端口接口：真实实现见 QSerialPortPort，单测用假实现。
class BytePort : public QObject
{
    Q_OBJECT

public:
    explicit BytePort(QObject *parent = nullptr);
    ~BytePort() override;

    // 打开端口。参数说明：portName 是系统串口名，baudRate 是波特率。
    // 返回 true 表示已打开；设备不存在或参数不合法返回 false。
    virtual bool openPort(const QString &portName, int baudRate) = 0;
    // 关闭端口。重复调用安全，调用方不必先判断是否打开。
    virtual void closePort() = 0;
    // 端口是否已打开。
    virtual bool isOpen() const = 0;
    // 写字节。返回写入的字节数，失败返回 -1。
    virtual qint64 writeBytes(const QByteArray &bytes) = 0;
    // 拉 DTR 控制线。参数说明：high 为 true 表示置高。
    virtual void setDtr(bool high) = 0;
    // 拉 RTS 控制线。参数说明：high 为 true 表示置高。
    virtual void setRts(bool high) = 0;
    // 当前可读字节数，0 表示还没有数据。
    virtual int bytesAvailable() const = 0;
    // 读走最多 maxBytes 个字节；无数据返回空字节串。
    virtual QByteArray readBytes(int maxBytes) = 0;
    // 端口的 USB VID，用来选复位时序；读不到返回 0。
    virtual quint16 vendorId() const = 0;
    // 本端口的读超时毫秒数，会话用它决定无数据轮询间隔。
    virtual int readTimeoutMs() const = 0;
    // 最近一次打开失败的原因，给界面日志用；不需要原因的实现保持默认空串。
    virtual QString lastError() const
    {
        return QString();
    }

signals:
    // 端口有新字节，会话收到后自己调 readBytes 取走。
    void readyRead();
    // 读失败或掉线。参数说明：reason 是给日志用的原因文本。
    void readFailed(const QString &reason);

private:
    Q_DISABLE_COPY(BytePort)
};
}
