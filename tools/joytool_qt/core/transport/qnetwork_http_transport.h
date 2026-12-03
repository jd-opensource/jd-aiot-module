#pragma once

#include "transport/http_transport.h"

class QNetworkAccessManager;

// 真实 HTTP 适配器：用 QtNetwork 发 POST，是 core/transport 里唯一碰 QNetworkAccessManager 的地方。
// 线程约束：跟客户端在同一个线程；请求异步发出，结果经 responded / failed 回来，不阻塞调用方。
//
// post ──► QNetworkAccessManager ──► 完成 ──► responded / failed ──► 客户端

namespace transport
{
class QNetworkHttpTransport : public HttpTransport
{
    Q_OBJECT

public:
    explicit QNetworkHttpTransport(QObject *parent = nullptr);
    ~QNetworkHttpTransport() override;

    void post(quint64 requestId, const HttpRequest &request) override;

private:
    QNetworkAccessManager *m_manager = nullptr;   // Qt 的网络管理器，构造时建
};
}
