#include "pages/serial/AudioPlaybackServer.h"

#include <QFile>
#include <QHostAddress>
#include <QTcpServer>
#include <QTcpSocket>

/* 局域网播放 HTTP 服务：只公开本轮随机路径，按 64KB 分块发 WAV (audio_record_controller.py:72-108)。 */
namespace pages
{
namespace
{
constexpr int kHttpChunkBytes = 64 * 1024;   /* HTTP 下载每次发送的字节数 */
constexpr int kHttpRequestLimitBytes = 8192; /* 请求头最大字节数，超了按坏请求处理 */
}

/*
 * 造服务。
 * 参数：parent 父对象。
 * 返回：无。
 */
PlaybackHttpServer::PlaybackHttpServer(QObject *parent)
    : QObject(parent)
    , m_server(new QTcpServer(this))
{
    QObject::connect(m_server, &QTcpServer::newConnection, this, [this]() { acceptSockets(); });
}

/* 监听 0.0.0.0 的随机端口。参数：无。返回：监听成功为真。 */
bool PlaybackHttpServer::start()
{
    if (!m_server->listen(QHostAddress::AnyIPv4, 0))
    {
        m_error = m_server->errorString();
        return false;
    }
    return true;
}

/* 监听失败的原文。参数：无。返回：错误文本。 */
QString PlaybackHttpServer::errorString() const
{
    return m_error;
}

/* 系统分配的端口。参数：无。返回：端口号。 */
quint16 PlaybackHttpServer::port() const
{
    return m_server->serverPort();
}

/* 设置本轮随机路径。参数：path 路径。返回：无。 */
void PlaybackHttpServer::setPath(const QString &path)
{
    m_path = path;
}

/* 设置本轮提供的 WAV。参数：file 路径。返回：无。 */
void PlaybackHttpServer::setFile(const QString &file)
{
    m_file = file;
}

/* 设备已下载的字节数。参数：无。返回：字节数。 */
qint64 PlaybackHttpServer::downloadedBytes() const
{
    return m_downloaded;
}

/* 关掉监听与全部连接。参数：无。返回：无。 */
void PlaybackHttpServer::stop()
{
    const QList<QTcpSocket *> sockets = m_downloads.keys();
    for (QTcpSocket *socket : sockets)
    {
        socket->disconnect(this);
        socket->abort();
        release(socket);
    }
    m_server->close();
}

/* 收下所有待处理的连接。参数：无。返回：无。 */
void PlaybackHttpServer::acceptSockets()
{
    while (m_server->hasPendingConnections())
    {
        QTcpSocket *socket = m_server->nextPendingConnection();
        m_downloads.insert(socket, new Download);
        QObject::connect(socket, &QTcpSocket::readyRead, this,
                         [this, socket]() { readRequest(socket); });
        QObject::connect(socket, &QTcpSocket::disconnected, this,
                         [this, socket]() { release(socket); });
    }
}

/* 读到请求头后决定 404 还是开始发文件 (FB-344)。参数：socket 连接。返回：无。 */
void PlaybackHttpServer::readRequest(QTcpSocket *socket)
{
    Download *download = m_downloads.value(socket, nullptr);
    /* 业务条件：没有下载状态，或响应头已发出（设备不会再发请求）时不处理 */
    if (download == nullptr || download->headersSent)
    {
        return;
    }
    download->request += socket->readAll();
    if (download->request.indexOf("\r\n\r\n") < 0)
    {
        /* 业务条件：请求头超过上限还没结束，按坏请求关掉，避免无限攒内存 */
        if (download->request.size() > kHttpRequestLimitBytes)
        {
            sendStatusAndClose(socket, QStringLiteral("400 Bad Request"));
        }
        return;
    }
    const QByteArray requestLine = download->request.left(download->request.indexOf("\r\n"));
    const QList<QByteArray> parts = requestLine.split(' ');
    const QByteArray path = parts.size() >= 2 ? parts.at(1) : QByteArray();
    /* 业务条件：路径不是本轮随机路径，或还没准备播放文件时拒绝下载 */
    if (path != m_path.toUtf8() || m_file.isEmpty())
    {
        sendStatusAndClose(socket, QStringLiteral("404 Not Found"));
        return;
    }
    startDownload(socket, download);
}

/* 写 200 响应头并把文件接上流 (FB-343)。参数：socket 连接，download 下载状态。返回：无。 */
void PlaybackHttpServer::startDownload(QTcpSocket *socket, Download *download)
{
    download->file = new QFile(m_file);
    if (!download->file->open(QIODevice::ReadOnly))
    {
        sendStatusAndClose(socket, QStringLiteral("500 Internal Server Error"));
        return;
    }
    const QByteArray header =
        QStringLiteral("HTTP/1.1 200 OK\r\nContent-Type: audio/wav\r\nContent-Length: %1\r\n"
                       "Cache-Control: no-store\r\nConnection: close\r\n\r\n")
            .arg(download->file->size())
            .toUtf8();
    socket->write(header);
    download->headersSent = true;
    QObject::connect(socket, &QTcpSocket::bytesWritten, this, [this, socket]() { pump(socket); });
    pump(socket);
}

/* 按 64KB 分块写；积压超过一块时等 bytesWritten 再继续。参数：socket 连接。返回：无。 */
void PlaybackHttpServer::pump(QTcpSocket *socket)
{
    Download *download = m_downloads.value(socket, nullptr);
    /* 业务条件：没有下载状态、还没发响应头或已经发完时不再写 */
    if (download == nullptr || !download->headersSent || download->finished)
    {
        return;
    }
    while (socket->bytesToWrite() < kHttpChunkBytes && !download->file->atEnd())
    {
        const QByteArray chunk = download->file->read(kHttpChunkBytes);
        if (chunk.isEmpty())
        {
            break;
        }
        socket->write(chunk);
        m_downloaded += chunk.size();
    }
    if (download->file->atEnd())
    {
        download->finished = true;
        download->file->close();
        socket->disconnectFromHost();
    }
}

/* 写一条无正文的状态行并关连接。参数：socket 连接，status 状态行。返回：无。 */
void PlaybackHttpServer::sendStatusAndClose(QTcpSocket *socket, const QString &status)
{
    socket->write(QStringLiteral("HTTP/1.1 %1\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
                      .arg(status)
                      .toUtf8());
    socket->disconnectFromHost();
}

/* 摘掉一条连接的状态与文件句柄。参数：socket 连接。返回：无。 */
void PlaybackHttpServer::release(QTcpSocket *socket)
{
    Download *download = m_downloads.take(socket);
    if (download != nullptr)
    {
        if (download->file != nullptr)
        {
            download->file->close();
            delete download->file;
        }
        delete download;
    }
    socket->deleteLater();
}
}
