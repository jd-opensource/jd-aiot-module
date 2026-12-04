#include "transport/qserial_port_port.h"

#include <QSerialPort>
#include <QSerialPortInfo>

namespace transport
{
namespace
{
// 串口的固定参数：8 数据位、无校验、1 停止位、无流控，与 Python 打开串口时一致。
constexpr QSerialPort::DataBits kSerialDataBits = QSerialPort::Data8;
constexpr QSerialPort::Parity kSerialParity = QSerialPort::NoParity;
constexpr QSerialPort::StopBits kSerialStopBits = QSerialPort::OneStop;
constexpr QSerialPort::FlowControl kSerialFlowControl = QSerialPort::NoFlowControl;
}

// 功能：建立真实串口对象并接上 Qt 的读通知与错误通知。
// 参数说明：parent 是 Qt 父对象，负责释放。
// 返回：无。
QSerialPortPort::QSerialPortPort(QObject *parent)
    : BytePort(parent)
    , m_serial(new QSerialPort(this))
{
    // 有字节就转发给会话，会话再按自己的上限有界读取。
    connect(m_serial, &QSerialPort::readyRead, this, &BytePort::readyRead);
    // Qt 的错误码是枚举，这里先转成整数再交给翻译函数，避免头文件暴露 Qt 类型。
    connect(m_serial, &QSerialPort::errorOccurred, this, [this](QSerialPort::SerialPortError error)
    {
        onSerialError(static_cast<int>(error));
    });
}

QSerialPortPort::~QSerialPortPort()
{
    closePort();
}

// 功能：按会话给的端口名与波特率打开真实串口。
// 参数说明：portName 是系统串口名，baudRate 是波特率。
// 返回：true 表示已打开；参数不合法或设备被占用返回 false。
bool QSerialPortPort::openPort(const QString &portName, int baudRate)
{
    if (m_serial->isOpen())
    {
        m_serial->close();
    }
    m_serial->setPortName(portName);
    m_serial->setBaudRate(baudRate);
    m_serial->setDataBits(kSerialDataBits);
    m_serial->setParity(kSerialParity);
    m_serial->setStopBits(kSerialStopBits);
    m_serial->setFlowControl(kSerialFlowControl);
    return m_serial->open(QIODevice::ReadWrite);
}

// 功能：关闭真实串口。重复关闭不报错。
// 参数说明：无。
// 返回：无。
void QSerialPortPort::closePort()
{
    if (m_serial->isOpen())
    {
        m_serial->close();
    }
}

bool QSerialPortPort::isOpen() const
{
    return m_serial->isOpen();
}

// 功能：把字节写到串口。
// 参数说明：bytes 是待写字节。
// 返回：写入字节数，失败返回 -1。
qint64 QSerialPortPort::writeBytes(const QByteArray &bytes)
{
    if (!m_serial->isOpen())
    {
        return -1;
    }
    return m_serial->write(bytes);
}

// 功能：拉 DTR 线。Qt 在串口关闭时会忽略该设置，调用方保证已打开。
// 参数说明：high 为 true 置高。
// 返回：无。
void QSerialPortPort::setDtr(bool high)
{
    if (m_serial->isOpen())
    {
        m_serial->setDataTerminalReady(high);
    }
}

// 功能：拉 RTS 线，规则同 setDtr。
// 参数说明：high 为 true 置高。
// 返回：无。
void QSerialPortPort::setRts(bool high)
{
    if (m_serial->isOpen())
    {
        m_serial->setRequestToSend(high);
    }
}

int QSerialPortPort::bytesAvailable() const
{
    return static_cast<int>(m_serial->bytesAvailable());
}

// 功能：读走当前可读字节。
// 参数说明：maxBytes 是本次最多取走的字节数。
// 返回：读到的字节；没有数据返回空。
QByteArray QSerialPortPort::readBytes(int maxBytes)
{
    if (maxBytes <= 0)
    {
        return QByteArray();
    }
    return m_serial->read(maxBytes);
}

// 功能：查端口 VID，复位时序按它区分原生 USB-Serial/JTAG 与普通桥。
// 参数说明：无。
// 返回：USB VID；查不到返回 0。
quint16 QSerialPortPort::vendorId() const
{
    const QSerialPortInfo info(m_serial->portName());
    return info.vendorIdentifier();
}

int QSerialPortPort::readTimeoutMs() const
{
    return kSerialReadTimeoutMs;
}

// 功能：把 Qt 记录的最近一次错误文本交给界面，用在「打开失败」的日志里。
// 参数说明：无。
// 返回：错误描述；没有错误时返回空串。
QString QSerialPortPort::lastError() const
{
    return m_serial->errorString();
}

// 功能：把 Qt 串口错误翻成一句掉线原因，只在设备真的断了时才向上报。
// 参数说明：errorCode 是 QSerialPort::SerialPortError 的整数值。
// 返回：无，可能发出 readFailed。
void QSerialPortPort::onSerialError(int errorCode)
{
    if (errorCode != static_cast<int>(QSerialPort::ResourceError))
    {
        return;
    }
    emit readFailed(m_serial->errorString());
}
}
