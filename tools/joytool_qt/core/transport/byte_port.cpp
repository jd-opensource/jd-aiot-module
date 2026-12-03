#include "transport/byte_port.h"

namespace transport
{
// 功能：接口类的构造与析构，只为让子类通过 QObject 派生。
// 参数说明：parent 是 Qt 父对象，负责释放。
// 返回：无。
BytePort::BytePort(QObject *parent)
    : QObject(parent)
{
}

BytePort::~BytePort() = default;
}
