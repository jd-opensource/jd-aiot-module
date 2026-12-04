#pragma once

#include "transport/byte_port.h"

class QSerialPort;

// 真实串口适配器：把 QSerialPort 包装成 BytePort，是 core/transport 里唯一 include
// QSerialPort 的地方，其余代码都不直接碰 Qt 的串口类。
// 线程约束：跟会话在同一个线程；QSerialPort 自己回调 readyRead 与 errorOccurred，
// 这里只做转发，不开线程。

namespace transport
{
class QSerialPortPort : public BytePort
{
    Q_OBJECT

public:
    explicit QSerialPortPort(QObject *parent = nullptr);
    ~QSerialPortPort() override;

    bool openPort(const QString &portName, int baudRate) override;
    void closePort() override;
    bool isOpen() const override;
    qint64 writeBytes(const QByteArray &bytes) override;
    void setDtr(bool high) override;
    void setRts(bool high) override;
    int bytesAvailable() const override;
    QByteArray readBytes(int maxBytes) override;
    quint16 vendorId() const override;
    int readTimeoutMs() const override;
    // 最近一次打开失败的原因，取 Qt 的 errorString；打开成功后可能是空串。
    QString lastError() const override;

private:
    // 把 QSerialPort 的错误码翻成一句给人看的掉线原因。
    void onSerialError(int errorCode);

    QSerialPort *m_serial = nullptr;   // 真实串口对象，构造时建、析构时销毁
};
}
