#pragma once

#include <QByteArray>
#include <QHash>
#include <QObject>
#include <QString>

class QFile;
class QTcpServer;
class QTcpSocket;

namespace pages
{
/* 局域网播放 HTTP 服务：只公开本轮随机路径，按 64KB 分块发 WAV (audio_record_controller.py:72-108)。 */
class PlaybackHttpServer : public QObject
{
public:
    /* 造服务，只建监听对象不监听。参数：parent 父对象。返回：无。 */
    explicit PlaybackHttpServer(QObject *parent = nullptr);

    /* 监听 0.0.0.0 的随机端口。返回：监听成功为真。 */
    bool start();
    /* 监听失败的原文，用于界面错误提示。返回：错误文本。 */
    QString errorString() const;
    /* 系统分配的端口。返回：端口号。 */
    quint16 port() const;
    /* 设置本轮播放独占的随机路径。参数：path 形如 /<32 位十六进制>.wav。返回：无。 */
    void setPath(const QString &path);
    /* 设置本轮实际提供的 WAV。参数：file 路径，空串表示还没准备。返回：无。 */
    void setFile(const QString &file);
    /* 设备已下载的字节数。返回：字节数。 */
    qint64 downloadedBytes() const;
    /* 关掉监听与全部连接，重复调用安全。返回：无。 */
    void stop();

private:
    /* 一条连接上的下载状态 */
    struct Download
    {
        QByteArray request;    /* 还没凑满请求头的字节 */
        QFile *file = nullptr; /* 正在发送的 WAV 文件 */
        bool headersSent = false; /* 响应头是否已写出 */
        bool finished = false;    /* 文件是否已发完 */
    };

    /* 收下所有待处理的连接，各自建一条下载状态。返回：无。 */
    void acceptSockets();
    /* 读到请求头后决定 404 还是开始发文件 (FB-344)。参数：socket 连接。返回：无。 */
    void readRequest(QTcpSocket *socket);
    /* 写 200 响应头并把文件接上流 (FB-343)。参数：socket 连接，download 下载状态。返回：无。 */
    void startDownload(QTcpSocket *socket, Download *download);
    /* 按 64KB 分块写，积压超过一块时等 bytesWritten。参数：socket 连接。返回：无。 */
    void pump(QTcpSocket *socket);
    /* 写一条无正文的状态行并关连接。参数：socket 连接，status 状态行。返回：无。 */
    void sendStatusAndClose(QTcpSocket *socket, const QString &status);
    /* 摘掉一条连接的状态与文件句柄。参数：socket 连接。返回：无。 */
    void release(QTcpSocket *socket);

    QTcpServer *m_server = nullptr;              /* 监听随机端口的 TCP 服务 */
    QString m_path;                              /* 本轮随机路径 */
    QString m_file;                              /* 本轮提供的 WAV */
    QString m_error;                             /* 监听失败原因 */
    QHash<QTcpSocket *, Download *> m_downloads; /* 每条连接一份下载状态 */
    qint64 m_downloaded = 0;                     /* 已下载字节数 */
};
}
