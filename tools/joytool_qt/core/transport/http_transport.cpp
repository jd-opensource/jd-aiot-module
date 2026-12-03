#include "transport/http_transport.h"

namespace transport
{
// 功能：接口类的构造，只为了让子类能挂到 Qt 对象树上。
// 参数说明：parent 是 Qt 父对象，负责释放。
// 返回：无。
HttpTransport::HttpTransport(QObject *parent)
    : QObject(parent)
{
}

HttpTransport::~HttpTransport() = default;
}
