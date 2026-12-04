#include "pages/serial/AudioPanel.h"

#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSlider>
#include <QSplitter>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTextDocument>
#include <QTextOption>
#include <QTimer>
#include <QUdpSocket>
#include <QUuid>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <cmath>
#include <cstring>
#include <functional>

#include "model/paths.h"
#include "model/pcm.h"
#include "model/wav.h"
#include "pages/serial/SerialBus.h"
#include "transport/qwebsocket_transport.h"
#include "transport/ws_transport.h"
#include "widgets/controls.h"
#include "widgets/theme.h"

/*
 * 音频页模块：控制区五卡 + 曲线预览 + 设备回包只读区 + 录音/播放控制器。
 * 职责：控件与组包下发、把设备回包映射成只读文字、跑通局域网录音与 WAV 播放的完整流程。
 * 文件内分工：常量与组包工具 ─► CurveCanvas(曲线画布) ─► PlaybackHttpServer(临时 WAV 服务)
 *             ─► AudioRecordController(WS/HTTP/PCM/WAV 的状态所有者) ─► AudioPanel(界面)。
 * 数据流向（箭头表示调用或数据方向）：
 *   滑条/按钮 ─► 组 AT 帧 ─► SerialBus::writeAt ─► 串口
 *   串口 ─► atFrameReceived ─► AudioPanel::handleAtFrame ─► 只读状态文本
 *   录音卡 ─► 控制器 ─► 0x0FEE=1 AT ─► 设备服务端点 ─► WS 建链 ─► configure
 *   设备 WS 文本 ─► RPC 响应/事件 ─► 录音状态、设备 JSON、播放状态
 *   设备 WS 二进制 ─► 4 声道抽 2 声道 ─► WavWriter ─► wav/<时间戳>_<模式>.wav
 *   设备 HTTP GET ─► PlaybackHttpServer ─► 选中 WAV 的 200 分段响应
 *   控制器回调 ─► 录音指标/文件/播放/错误文字
 * 关键时序：进入=0x0FEE=1 → WS → configure；开始=configure → 建 WAV → start_recording；
 *           停止=stop_recording → 最终指标 → 关文件 → record(完整性)；
 *           退出=停止录音 → exit_recording → 0x0FEE=0 → 关 WS/HTTP。
 * 依据：serial_page.py:730-2120、audio_record_controller.py 全文；基线 FB-290..FB-374。
 */

namespace pages
{
namespace
{
/* 音频控制命令字与回包命令字 (serial_page.py:733-740) */
constexpr quint16 kVolSetCmd = 0x0402;        /* 设置音量，负载 1 字节 */
constexpr quint16 kVolGetCmd = 0x0401;        /* 读取音量 */
constexpr quint16 kVoiceParamSetCmd = 0x0204; /* MIC/AEC 增益 + RMS + 音量曲线 */
constexpr quint16 kKwsSensCmd = 0x041E;       /* 唤醒词/命令词灵敏度偏移 */
constexpr quint16 kVolRsp = 0x8401;           /* 音量回包 */
constexpr quint16 kVoiceParamRsp = 0x8204;    /* 增益/曲线回包 */
constexpr quint16 kKwsSensRsp = 0x841E;       /* 灵敏度回包 */

/* 灵敏度与曲线常量 (serial_page.py:743-768) */
constexpr double kKwsSensLimit = 10.0;        /* 偏移上下限 ±10.0 */
constexpr int kKwsSensScale = 10;             /* 偏移按 0.1 为单位转整数 */
constexpr double kKwsSensWakeupThreshold = -4.0; /* US673 唤醒词默认阈值 */
constexpr double kKwsSensCmdThreshold = -4.0;    /* US673 命令词默认阈值 */
constexpr int kRmsTypeDefault = 1;            /* RMS 参数类型 */
constexpr int kRmsP1Default = 120900;         /* RMS 参数 1 */
constexpr int kRmsP2Default = -168956;        /* RMS 参数 2 */
constexpr int kRmsP3Default = 0;              /* RMS 参数 3 */
constexpr int kCurveTypeDefault = 0;          /* 模组内置曲线 */
constexpr int kCurveTypeLog = 1;              /* 对数曲线 */
constexpr int kCurveTypeCustom = 2;           /* 自定义曲线 */
constexpr int kCurveDbLimit = -100;           /* dB 上限 -1.00dB，超过会被模组截断 */
constexpr int kCurveLogDefault[3] = {-100, -3000, 300}; /* 最大/最小 dB 与系数 K，dB×100 */
constexpr int kCurvePointsDefault[11] = {-3000, -1694, -1301, -1061, -908, -781,
                                         -678, -590, -514, -448, -388};
constexpr int kCurvePointVols[11] = {1, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100};

/* 录音协议常量 (audio_record_controller.py:37-66) */
constexpr quint16 kRecordEnableCmd = 0x0FEE;   /* 开关设备录音测试服务 */
constexpr int kRecordEnableTimeoutMs = 10000;  /* 等 0x0FEE=1 应答的超时 */
constexpr int kRecordEnableRetryGapMs = 1500;  /* 开启超时后重试前的等待 */
constexpr int kDeviceRebootGuardMs = 3000;     /* 0x0FEE=0 触发重启后的保护期 */
constexpr int kPcmQueueMax = 512;              /* PC 侧 PCM 待处理帧上限，约 8 秒 */
constexpr int kMetricsThrottleMs = 250;        /* 录音指标最多每 250ms 刷新一次 */
constexpr int kHttpChunkBytes = 64 * 1024;     /* HTTP 下载每次发送的字节数 */
constexpr int kHttpRequestLimitBytes = 8192;   /* 请求头最大字节数，超了按坏请求处理 */
constexpr int kWheelUnitsPerNotch = 3;         /* 滚轮一格滚 3 个单位 (FB-290) */
constexpr int kWheelPixelsPerUnit = 20;        /* 一个单位 20 像素 */

/* 曲线画布内边距与纵轴范围，取值对齐 serial_page.py:1676-1682 */
constexpr int kCanvasLeft = 34;
constexpr int kCanvasRight = 10;
constexpr int kCanvasTop = 10;
constexpr int kCanvasBottom = 18;
constexpr double kCanvasDbTop = 0.0;
constexpr double kCanvasDbBottom = -70.0;

/* 录音模式对应的文件名后缀 (audio_record_controller.py:63-66) */
const QHash<int, QString> kModeNames = {
    {1, QStringLiteral("mic_raw_aec_ref")},
    {2, QStringLiteral("mic_raw_aec_out")},
};

/* 成功的 RPC 命令对应的录音状态文字 (serial_page.py:2038-2042) */
const QHash<QString, QString> kRecordCommandLabels = {
    {QStringLiteral("enter_recording"), QStringLiteral("已进入录音模式")},
    {QStringLiteral("configure"), QStringLiteral("模式配置完成")},
    {QStringLiteral("exit_recording"), QStringLiteral("已退出录音模式")},
};

/* 按大端写 1~4 字节原始位模式，与 struct.pack(">...") 对齐 */
void appendBigEndian(QByteArray *out, quint32 raw, int byteCount)
{
    for (int shift = (byteCount - 1) * 8; shift >= 0; shift -= 8)
    {
        out->append(char((raw >> shift) & 0xFF));
    }
}

/* 追加一个大端 float：按 IEEE754 位模式原样写出，与 struct.pack(">f") 一致 */
void appendBigEndianFloat(QByteArray *out, float value)
{
    quint32 raw = 0;
    std::memcpy(&raw, &value, sizeof(raw));
    appendBigEndian(out, raw, 4);
}

/* 与 Python round() 一致的四舍六入五取偶：nearbyint 用默认的偶数舍入 */
int roundHalfEven(double value)
{
    return int(std::nearbyint(value));
}

/* 32 位十六进制随机串，用作 WS request_id 与播放路径 (audio_record_controller.py:871、1519) */
QString randomHex32()
{
    return QUuid::createUuid().toString(QUuid::WithoutBraces).remove(QLatin1Char('-'));
}

/* 把设备线路 IP+端口解析成可建链的端点 (audio_record_controller.py:455-492) */
bool parseEndpoint(const QByteArray &payload, QString *host, quint16 *port, QString *error)
{
    if (payload.size() != 8)
    {
        *error = QStringLiteral("8FEE 长度错误：%1，应为8").arg(payload.size());
        return false;
    }
    const int result = quint8(payload.at(0));
    const int enabled = quint8(payload.at(1));
    const QString ip = QStringLiteral("%1.%2.%3.%4")
                           .arg(quint8(payload.at(2)))
                           .arg(quint8(payload.at(3)))
                           .arg(quint8(payload.at(4)))
                           .arg(quint8(payload.at(5)));
    const quint16 portValue = quint16((quint8(payload.at(6)) << 8) | quint8(payload.at(7)));
    /* 业务条件：结果码非零、服务未启用、IP 未分配或端口为零都拒绝端点 */
    if (result != 0 || enabled != 1 || ip == QStringLiteral("0.0.0.0") || portValue == 0)
    {
        *error = QStringLiteral("录音服务未开启：result=%1, enabled=%2, %3:%4")
                     .arg(result)
                     .arg(enabled)
                     .arg(ip)
                     .arg(portValue);
        return false;
    }
    *host = ip;
    *port = portValue;
    return true;
}

/* 校验播放文件并读出格式与时长 (audio_record_controller.py:1298-1336) */
bool inspectWav(const QString &path, joytool::WavInfo *info, qint64 *frames, QString *error)
{
    joytool::WavReader reader;
    QString readerError;
    if (!reader.open(path, &readerError))
    {
        /* 读取器先做未压缩判断；把它的报错换成界面文案，保证提示与源码逐字一致 (FB-367) */
        *error = readerError == QStringLiteral("WAV 不是未压缩 PCM")
                     ? QStringLiteral("播放仅支持未压缩 PCM WAV")
                     : readerError;
        return false;
    }
    *info = reader.info();
    /* 业务条件：声道数不是 1 时拒绝播放 */
    if (info->channels != 1)
    {
        *error = QStringLiteral("播放仅支持单声道 WAV；当前文件为 %1 声道，请先转换为单声道")
                     .arg(info->channels);
        return false;
    }
    /* 业务条件：采样宽度不是 2 字节（16bit）时拒绝播放 */
    if (info->sampleWidth != joytool::kSampleWidth)
    {
        *error = QStringLiteral("播放仅支持16bit PCM WAV；当前文件为 %1bit")
                     .arg(info->sampleWidth * 8);
        return false;
    }
    /* 业务条件：采样率不为正数时拒绝播放 */
    if (info->sampleRate <= 0)
    {
        *error = QStringLiteral("WAV 采样率无效");
        return false;
    }
    *frames = info->dataBytes / (info->channels * info->sampleWidth);
    return true;
}
} // namespace

/* 曲线画布：网格、刻度、上限虚线、折线与非法的提示文字 (serial_page.py:1662-1735) */
class CurveCanvas : public QWidget
{
public:
    explicit CurveCanvas(QWidget *parent = nullptr)
        : QWidget(parent)
    {
        setMinimumSize(320, 150);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    }

    /* 换折线：points 是 101 档 dB，sampleVolumes 是要打点的音量档位（自定义曲线 11 个） */
    void setPoints(const QList<double> &points, const QList<int> &sampleVolumes)
    {
        m_points = points;
        m_sampleVolumes = sampleVolumes;
        update();
    }

    /* 换中央提示文字；warning 为真时用警示色 */
    void setMessage(const QString &message, bool warning)
    {
        m_message = message;
        m_messageWarning = warning;
        update();
    }

protected:
    /* 重画整幅：底色、网格、提示或折线 */
    void paintEvent(QPaintEvent *event) override
    {
        Q_UNUSED(event)
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.fillRect(rect(), QColor(widgets::theme::getColor(QStringLiteral("terminal_bg"))));
        paintGrid(&painter);
        if (!m_message.isEmpty())
        {
            painter.setPen(QColor(widgets::theme::getColor(
                m_messageWarning ? QStringLiteral("warn") : QStringLiteral("muted"))));
            painter.setFont(widgets::theme::uiFont(widgets::theme::FS_BASE));
            painter.drawText(contentsRect(), Qt::AlignCenter | Qt::TextWordWrap, m_message);
            return;
        }
        if (m_points.size() == joytool::kVolumeSteps)
        {
            paintCurve(&painter);
        }
    }

    /* 尺寸变化重绘：宽高不足 1 像素或尺寸未变时跳过 (FB-321) */
    void resizeEvent(QResizeEvent *event) override
    {
        QWidget::resizeEvent(event);
        if (width() <= 1 || height() <= 1)
        {
            return;
        }
        if (m_paintedSize == size())
        {
            return;
        }
        m_paintedSize = size();
        update();
    }

private:
    /* 音量档位换算成画布横坐标 */
    double xOf(int volume) const
    {
        return kCanvasLeft + (width() - kCanvasLeft - kCanvasRight) * volume / 100.0;
    }

    /* dB 换算成画布纵坐标，超出 0~-70 显示范围时贴边 */
    double yOf(double db) const
    {
        const double clamped = qBound(kCanvasDbBottom, db, kCanvasDbTop);
        return kCanvasTop + (height() - kCanvasTop - kCanvasBottom) * (kCanvasDbTop - clamped)
                                / (kCanvasDbTop - kCanvasDbBottom);
    }

    /* 画纵轴每 10dB 横线、横轴每 20 档竖线与上限虚线 (FB-320) */
    void paintGrid(QPainter *painter)
    {
        painter->setFont(widgets::theme::uiFont(widgets::theme::FS_XS));
        const QColor gridColor(widgets::theme::getColor(QStringLiteral("border_soft")));
        const QColor mutedColor(widgets::theme::getColor(QStringLiteral("muted")));
        for (int db = 0; db >= -70; db -= 10)
        {
            const double y = yOf(db);
            painter->setPen(gridColor);
            painter->drawLine(QPointF(kCanvasLeft, y), QPointF(width() - kCanvasRight, y));
            painter->setPen(mutedColor);
            painter->drawText(QRectF(0, y - 7, kCanvasLeft - 4, 14), Qt::AlignRight | Qt::AlignVCenter,
                              QString::number(db));
        }
        for (int volume = 0; volume <= 100; volume += 20)
        {
            const double x = xOf(volume);
            painter->setPen(gridColor);
            painter->drawLine(QPointF(x, kCanvasTop), QPointF(x, height() - kCanvasBottom));
            painter->setPen(mutedColor);
            painter->drawText(QRectF(x - 16, height() - kCanvasBottom + 1, 32, 14),
                              Qt::AlignHCenter | Qt::AlignTop, QString::number(volume));
        }
        const QColor warnColor(widgets::theme::getColor(QStringLiteral("warn")));
        QPen limitPen(warnColor, 1, Qt::DashLine);
        const double limitY = yOf(kCurveDbLimit / 100.0);
        painter->setPen(limitPen);
        painter->drawLine(QPointF(kCanvasLeft, limitY), QPointF(width() - kCanvasRight, limitY));
        painter->setPen(warnColor);
        painter->drawText(QRectF(0, limitY - 15, width() - kCanvasRight - 2, 13),
                          Qt::AlignRight | Qt::AlignVCenter, QStringLiteral("上限 -1.00dB"));
    }

    /* 画折线并按需标出 11 个采样点 (FB-320) */
    void paintCurve(QPainter *painter)
    {
        const QColor lineColor(widgets::theme::getColor(QStringLiteral("accent")));
        QPolygonF polyline;
        for (int volume = 0; volume < m_points.size(); ++volume)
        {
            polyline.append(QPointF(xOf(volume), yOf(m_points.at(volume))));
        }
        painter->setPen(QPen(lineColor, 2));
        painter->setBrush(Qt::NoBrush);
        painter->drawPolyline(polyline);
        painter->setPen(Qt::NoPen);
        painter->setBrush(lineColor);
        for (int volume : m_sampleVolumes)
        {
            /* 业务条件：音量档位落在点表范围内才画采样点 */
            if (volume >= 0 && volume < m_points.size())
            {
                painter->drawEllipse(QPointF(xOf(volume), yOf(m_points.at(volume))), 2.5, 2.5);
            }
        }
    }

    QList<double> m_points;      /* 101 档 dB 值，空表示没有折线 */
    QList<int> m_sampleVolumes;  /* 需要打点的音量档位 */
    QString m_message;           /* 中央提示文字，非空时只画提示 */
    bool m_messageWarning = false; /* 提示是否用警示色 */
    QSize m_paintedSize;         /* 上次画过的尺寸，避免同尺寸重复重绘 */
};

/* 播放用的临时 HTTP 服务：只公开本轮随机路径，按 64KB 分块发 WAV (audio_record_controller.py:72-108) */
class PlaybackHttpServer : public QObject
{
public:
    explicit PlaybackHttpServer(QObject *parent = nullptr)
        : QObject(parent)
        , m_server(new QTcpServer(this))
    {
        QObject::connect(m_server, &QTcpServer::newConnection, this, [this]() { acceptSockets(); });
    }

    /* 监听 0.0.0.0 的随机端口。返回：监听成功为真 */
    bool start()
    {
        if (!m_server->listen(QHostAddress::AnyIPv4, 0))
        {
            m_error = m_server->errorString();
            return false;
        }
        return true;
    }

    /* 监听失败的原文，用于界面错误提示 */
    QString errorString() const
    {
        return m_error;
    }

    /* 系统分配的端口 */
    quint16 port() const
    {
        return m_server->serverPort();
    }

    /* 本轮播放独占的随机路径 */
    void setPath(const QString &path)
    {
        m_path = path;
    }

    /* 本轮实际提供的 WAV 路径，空串表示还没准备 */
    void setFile(const QString &file)
    {
        m_file = file;
    }

    /* 设备已下载的字节数 */
    qint64 downloadedBytes() const
    {
        return m_downloaded;
    }

    /* 关掉监听与全部连接，重复调用安全 */
    void stop()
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

private:
    /* 一条连接上的下载状态 */
    struct Download
    {
        QByteArray request;   /* 还没凑满请求头的字节 */
        QFile *file = nullptr; /* 正在发送的 WAV 文件 */
        bool headersSent = false; /* 响应头是否已写出 */
        bool finished = false;    /* 文件是否已发完 */
    };

    /* 收下所有待处理的连接，各自建一条下载状态 */
    void acceptSockets()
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

    /* 读到请求头后决定 404 还是开始发文件 (FB-344) */
    void readRequest(QTcpSocket *socket)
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

    /* 写 200 响应头并把文件接上流 (FB-343) */
    void startDownload(QTcpSocket *socket, Download *download)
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

    /* 按 64KB 分块写；积压超过一块时等 bytesWritten 再继续 */
    void pump(QTcpSocket *socket)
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

    /* 写一条无正文的状态行并关连接 */
    void sendStatusAndClose(QTcpSocket *socket, const QString &status)
    {
        socket->write(QStringLiteral("HTTP/1.1 %1\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
                          .arg(status)
                          .toUtf8());
        socket->disconnectFromHost();
    }

    /* 摘掉一条连接的状态与文件句柄 */
    void release(QTcpSocket *socket)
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

    QTcpServer *m_server = nullptr;            /* 监听随机端口的 TCP 服务 */
    QString m_path;                            /* 本轮随机路径 */
    QString m_file;                            /* 本轮提供的 WAV */
    QString m_error;                           /* 监听失败原因 */
    QHash<QTcpSocket *, Download *> m_downloads; /* 每条连接一份下载状态 */
    qint64 m_downloaded = 0;                   /* 已下载字节数 */
};

/*
 * 录音/播放控制器：设备服务开关、WS RPC、PCM 落盘、临时 HTTP 与全部录音统计的唯一所有者。
 * 线程：与界面同线程，全部结果走回调；不用线程池也不用锁。
 */
class AudioRecordController : public QObject
{
public:
    /* 控制器对外的事件出口，由 AudioPanel 在构造时接上 */
    struct Callbacks
    {
        std::function<void(const QString &, const QString &)> wifi;          /* 热点文字 + IP */
        std::function<void(const QString &)> connection;                     /* WS 连接状态 */
        std::function<void(bool, bool, bool)> record;                        /* 活动/完整性/有无结论 */
        std::function<void(const QString &)> fileOpened;                     /* 新建录音文件 */
        std::function<void(const QString &, const QString &, bool)> fileClosed; /* 路径/原因/完整性 */
        std::function<void(const AudioPanel::RecordMetrics &)> metrics;      /* 指标快照 */
        std::function<void(const QJsonObject &, const QJsonObject &)> state; /* 设备状态与响应 */
        std::function<void(const QString &, const QJsonObject &)> playFile;  /* 选中 WAV 的信息 */
        std::function<void(bool, bool)> play;                                /* 播放活动/循环 */
        std::function<void(const QString &)> http;                           /* HTTP 监听描述 */
        std::function<void(const QString &)> error;                          /* 错误文字 */
    };

    explicit AudioRecordController(SerialBus *bus, QObject *parent = nullptr);
    ~AudioRecordController() override;

    void setCallbacks(const Callbacks &callbacks);
    void setWsTransport(transport::WsTransport *transport);
    void setAppDir(const QString &dir);

    bool isConnected() const;
    void enter();
    void startRecording(int mode);
    void stopRecording();
    void exitSession();
    void selectWav(const QString &path);
    void play(bool loop);
    void stopPlayback();
    void shutdown();
    void handleDeviceDisconnect();

private:
    /* 一条等待回包的 RPC 请求 */
    struct PendingCall
    {
        QString command;                                      /* 请求命令名 */
        QTimer *timer = nullptr;                              /* 超时定时器 */
        std::function<void(bool, const QJsonObject &)> handler; /* 回包回调 */
    };

    bool beginAction(const QString &name);
    void finishAction();
    void reportError(const QString &message);
    void sendAt(quint16 aid, const QByteArray &payload, int timeoutMs,
                const std::function<void(bool, const QByteArray &)> &handler);
    void requestDeviceEnable(int attempt);
    void handleEnableReply(bool ok, const QByteArray &payload, int attempt);
    void abandonEnter(const QString &message);
    void openDeviceSocket(const QString &host, quint16 port);
    void wireTransport();
    void closeSocket();
    void handleSocketClosed();
    void handleSocketError(const QString &error);
    void handleTextMessage(const QString &text);
    void handleResponse(const QJsonObject &data);
    void handleEventMessage(const QJsonObject &data);
    void handleStats(const QJsonObject &stats);
    void requestRpc(const QString &command, const QJsonObject &params, int timeoutMs,
                    const std::function<void(bool, const QJsonObject &)> &handler);
    void resolvePending(const QString &requestId, bool ok, const QJsonObject &response);
    void failPending(const QString &reason);
    void sendConfigure(int mode, bool forRecording);
    void openWav(int mode);
    bool openWavFile(int mode);
    void closeWav(const QString &reason);
    void enqueueWirePcm(const QByteArray &packet);
    void drainPcmQueue();
    void consumeWirePcm(const QByteArray &packet);
    void emitMetrics(bool force);
    void disableDeviceService(int timeoutMs, const std::function<void(bool, const QString &)> &done);
    void stopRecordingSteps(const std::function<void()> &next);
    void exitStepSocket();
    void exitStepService();
    QString lanIpFor(const QString &deviceIp, QString *error) const;
    bool convertWavTo16k(const QString &source, QString *path, QString *error);
    void cleanupConvertedWav();
    void startHttp(const QString &deviceIp);
    void stopHttp();

    SerialBus *m_bus = nullptr;                       /* 串口总线，不接管所有权 */
    Callbacks m_cb;                                   /* 事件出口 */
    transport::WsTransport *m_injected = nullptr;     /* 单测注入的 WS，归调用方所有 */
    transport::WsTransport *m_transport = nullptr;    /* 当前会话在用的 WS，可能是注入的 */
    bool m_ownsTransport = false;                     /* 当前 WS 是否由本控制器创建 */
    QString m_appDir;                                 /* 录音文件根目录 */
    QElapsedTimer m_clock;                            /* 单调时钟，替代 time.monotonic() */
    QString m_currentAction;                          /* 正在执行的动作名，空表示空闲 */
    QHash<QString, PendingCall> m_pending;            /* request_id -> 等待项 */
    QString m_socketUrl;                              /* 当前连接的 WS 地址 */
    std::function<void()> m_onOpened;                 /* 建链成功后要接着做的动作 */
    QString m_endpointHost;                           /* 设备服务 IP */
    quint16 m_endpointPort = 0;                       /* 设备服务端口 */
    bool m_hasEndpoint = false;                       /* 端点是否已知 */
    bool m_deviceEnabled = false;                     /* 本轮是否真的开过 0x0FEE=1 */
    qint64 m_rebootGuardUntilMs = 0;                  /* 设备重启保护期结束时刻 */
    QString m_exitError;                              /* 退出流程里收集的 WS 错误 */
    bool m_closing = false;                           /* 是否正在主动关闭 WS */
    bool m_recording = false;                         /* 设备 PCM 是否应写入当前录音 */
    bool m_aborted = false;                           /* 本轮是否异常中止 */
    int m_mode = 1;                                   /* 当前双通道录音模式 */
    joytool::WavWriter m_wav;                         /* 当前录音写入器 */
    QString m_wavPath;                                /* 当前录音文件路径 */
    qint64 m_startedAtMs = 0;                         /* 本轮录音起点（毫秒） */
    qint64 m_lastMetricsAtMs = 0;                     /* 上次指标发布时刻 */
    joytool::PcmStats m_stats;                        /* 本轮质量统计 */
    QJsonObject m_deviceStats;                        /* 设备上报的统计 */
    int m_lastSequence = -1;                          /* 设备最近一帧序号，-1 表示未知 */
    QList<QByteArray> m_pcmQueue;                     /* 待消费的 PCM 帧 */
    QString m_selectedWav;                            /* 用户选择的原始 WAV */
    QString m_playbackWav;                            /* HTTP 实际提供的 WAV */
    QString m_convertedWav;                           /* 本控制器生成的临时 WAV */
    QString m_httpPath;                               /* 本轮播放随机路径 */
    PlaybackHttpServer *m_http = nullptr;             /* 临时 HTTP 服务 */
};

/*
 * 构造控制器。
 * 参数：bus 串口总线；parent 父对象。
 * 返回：无。
 */
AudioRecordController::AudioRecordController(SerialBus *bus, QObject *parent)
    : QObject(parent)
    , m_bus(bus)
    , m_deviceStats(QJsonObject{{QStringLiteral("upFrames"), 0},
                                {QStringLiteral("sequenceGaps"), 0},
                                {QStringLiteral("queueDrops"), 0},
                                {QStringLiteral("wsErrors"), 0}})
{
    m_clock.start();
}

/* 析构控制器：释放 HTTP 与临时文件。参数：无。返回：无。 */
AudioRecordController::~AudioRecordController()
{
    stopHttp();
    cleanupConvertedWav();
}

/* 接上事件出口。参数：callbacks 回调集合。返回：无。 */
void AudioRecordController::setCallbacks(const Callbacks &callbacks)
{
    m_cb = callbacks;
}

/* 换 WS 实现（单测注入）。参数：transport 实现对象。返回：无。 */
void AudioRecordController::setWsTransport(transport::WsTransport *transport)
{
    if (m_transport != nullptr && m_ownsTransport)
    {
        m_transport->deleteLater();
    }
    m_transport = nullptr;
    m_ownsTransport = false;
    m_injected = transport;
}

/* 换录音根目录。参数：dir 目录路径。返回：无。 */
void AudioRecordController::setAppDir(const QString &dir)
{
    m_appDir = dir;
}

/* 当前是否持有可用 WS。参数：无。返回：链路开着为真。 */
bool AudioRecordController::isConnected() const
{
    return m_transport != nullptr && m_transport->isSocketOpen();
}

/* 进入录音模式：已连接时直接按成功回报，否则开设备服务再建链 (audio_record_controller.py:925-955) */
void AudioRecordController::enter()
{
    if (!beginAction(QStringLiteral("进入")))
    {
        return;
    }
    if (isConnected())
    {
        QJsonObject response{{QStringLiteral("ok"), true},
                             {QStringLiteral("command"), QStringLiteral("configure")}};
        if (m_cb.state)
        {
            m_cb.state(QJsonObject(), response);
        }
        finishAction();
        return;
    }
    requestDeviceEnable(0);
}

/* 动作互斥：同一时刻只允许一个完整控制流程。参数：name 动作名。返回：拿到执行权为真 */
bool AudioRecordController::beginAction(const QString &name)
{
    if (!m_currentAction.isEmpty())
    {
        reportError(QStringLiteral("上一个录音操作（%1）还没结束，请稍候").arg(m_currentAction));
        return false;
    }
    m_currentAction = name;
    return true;
}

/* 结束当前动作。参数：无。返回：无。 */
void AudioRecordController::finishAction()
{
    m_currentAction.clear();
}

/* 报一条错误事件。参数：message 文字。返回：无。 */
void AudioRecordController::reportError(const QString &message)
{
    if (m_cb.error)
    {
        m_cb.error(message);
    }
}

/* 发一帧 AT 并等回包；串口没开或写失败时按失败回调一次 (FB-340) */
void AudioRecordController::sendAt(quint16 aid, const QByteArray &payload, int timeoutMs,
                                   const std::function<void(bool, const QByteArray &)> &handler)
{
    if (m_bus == nullptr || !m_bus->isOpen())
    {
        handler(false, QByteArray());
        return;
    }
    const quint64 requestId = m_bus->sendAtRequest(
        aid, payload, timeoutMs, this,
        [handler](bool ok, const protocol::AtFrame &frame)
        { handler(ok, ok ? frame.payload : QByteArray()); });
    /* 业务条件：请求号 0 表示帧没写出去，立即按失败收尾，不让流程悬着 */
    if (requestId == 0)
    {
        m_bus->log(joytool::LogLevel::Monitor, QStringLiteral("!! 发送失败: 串口写入失败"));
        handler(false, QByteArray());
    }
}

/* 用 0x0FEE=1 打开设备录音服务，首次超时等 1.5 秒重试一次 (audio_record_controller.py:403-453) */
void AudioRecordController::requestDeviceEnable(int attempt)
{
    const qint64 remainMs = m_rebootGuardUntilMs - m_clock.elapsed();
    /* 业务条件：设备刚被 0x0FEE=0 重启过，保护期内先等，避免开启请求丢包 */
    if (remainMs > 0)
    {
        if (m_cb.wifi)
        {
            m_cb.wifi(QStringLiteral("设备正在重启，请稍候…"), QStringLiteral("--"));
        }
        QTimer::singleShot(int(remainMs), this, [this, attempt]()
        {
            m_rebootGuardUntilMs = 0;
            requestDeviceEnable(attempt);
        });
        return;
    }
    if (m_cb.wifi)
    {
        m_cb.wifi(QStringLiteral("正在连接 test1…"), QStringLiteral("--"));
    }
    sendAt(kRecordEnableCmd, QByteArray(1, '\x01'), kRecordEnableTimeoutMs,
           [this, attempt](bool ok, const QByteArray &payload)
           { handleEnableReply(ok, payload, attempt); });
}

/* 处理 0x8FEE 回包：解析端点后建 WS，超时按重试规则处理 */
void AudioRecordController::handleEnableReply(bool ok, const QByteArray &payload, int attempt)
{
    QString host;
    quint16 port = 0;
    QString error;
    /* 业务条件：回包成功且端点可用才算服务开启 */
    if (ok && parseEndpoint(payload, &host, &port, &error))
    {
        m_deviceEnabled = true;
        m_endpointHost = host;
        m_endpointPort = port;
        m_hasEndpoint = true;
        if (m_cb.wifi)
        {
            m_cb.wifi(QStringLiteral("test1 已连接 %1").arg(host), host);
        }
        openDeviceSocket(host, port);
        return;
    }
    /* 业务条件：第一次失败可能是设备重启窗口丢包，等一下重试；第二次才报错 */
    if (attempt == 0)
    {
        QTimer::singleShot(kRecordEnableRetryGapMs, this, [this]() { requestDeviceEnable(1); });
        return;
    }
    abandonEnter(ok ? error
                    : QStringLiteral("设备未响应录音服务开启请求：可能仍在重启，请等 3 秒后重试"));
}

/* 进入失败统一收尾：尽力关服务、清端点、报连接失败与原因 */
void AudioRecordController::abandonEnter(const QString &message)
{
    disableDeviceService(1000, [](bool, const QString &) {});
    closeSocket();
    m_hasEndpoint = false;
    if (m_cb.connection)
    {
        m_cb.connection(QStringLiteral("连接失败"));
    }
    reportError(message);
    finishAction();
}

/* 建 WS 并安排建链成功后的下一步 (audio_record_controller.py:551-582) */
void AudioRecordController::openDeviceSocket(const QString &host, quint16 port)
{
    closeSocket();
    m_socketUrl = QStringLiteral("ws://%1:%2/ws").arg(host).arg(port);
    if (m_cb.connection)
    {
        m_cb.connection(m_socketUrl);
    }
    /* 业务条件：没有在用的 WS 时先用注入的实现，没有注入才自己建真实的 QWebSocket */
    if (m_transport == nullptr)
    {
        if (m_injected != nullptr)
        {
            m_transport = m_injected;
            m_ownsTransport = false;
        }
        else
        {
            m_transport = new transport::QWebSocketTransport(this);
            m_ownsTransport = true;
        }
    }
    wireTransport();
    m_closing = false;
    m_onOpened = [this]() { sendConfigure(m_mode, false); };
    m_transport->openUrl(QUrl(m_socketUrl));
}

/* 把 WS 的五类信号接到控制器；注入的实现每次都重接，避免重复回调 */
void AudioRecordController::wireTransport()
{
    if (m_transport == nullptr)
    {
        return;
    }
    QObject::disconnect(m_transport, nullptr, this, nullptr);
    QObject::connect(m_transport, &transport::WsTransport::opened, this, [this]()
    {
        if (m_cb.connection)
        {
            m_cb.connection(m_socketUrl);
        }
        std::function<void()> next = m_onOpened;
        m_onOpened = nullptr;
        if (next)
        {
            next();
        }
    });
    QObject::connect(m_transport, &transport::WsTransport::textReceived, this,
                     [this](const QString &text) { handleTextMessage(text); });
    QObject::connect(m_transport, &transport::WsTransport::binaryReceived, this,
                     [this](const QByteArray &data) { enqueueWirePcm(data); });
    QObject::connect(m_transport, &transport::WsTransport::closed, this,
                     [this](int, const QString &) { handleSocketClosed(); });
    QObject::connect(m_transport, &transport::WsTransport::errorOccurred, this,
                     [this](const QString &error) { handleSocketError(error); });
}

/* 主动关 WS：先摘掉信号再关，收尾全部由这里做，避免与断线回调重复 */
void AudioRecordController::closeSocket()
{
    m_closing = true;
    failPending(QStringLiteral("WebSocket 已关闭"));
    if (m_transport != nullptr)
    {
        transport::WsTransport *transport = m_transport;
        m_transport = nullptr;
        QObject::disconnect(transport, nullptr, this, nullptr);
        transport->closeSocket();
        /* 业务条件：只有自己创建的 WS 才由自己回收，注入的假实现归调用方 */
        if (m_ownsTransport)
        {
            transport->deleteLater();
            m_ownsTransport = false;
        }
    }
    drainPcmQueue();
    m_recording = false;
    closeWav(QStringLiteral("连接关闭"));
}

/* 对端断线：锁存中止标记、冲完队列、按「连接断开」关文件并释放 HTTP (FB-365) */
void AudioRecordController::handleSocketClosed()
{
    if (m_transport == nullptr)
    {
        return;
    }
    transport::WsTransport *transport = m_transport;
    m_transport = nullptr;
    QObject::disconnect(transport, nullptr, this, nullptr);
    if (m_ownsTransport)
    {
        transport->deleteLater();
        m_ownsTransport = false;
    }
    failPending(QStringLiteral("WebSocket 已断开"));
    /* 业务条件：录音期间断线时本轮不能再判完整 */
    if (m_recording)
    {
        m_aborted = true;
    }
    drainPcmQueue();
    m_recording = false;
    closeWav(QStringLiteral("连接断开"));
    stopHttp();
    if (m_cb.connection)
    {
        m_cb.connection(QStringLiteral("WebSocket 已断开"));
    }
}

/* WS 报错：非主动关闭时报一条错误提示 */
void AudioRecordController::handleSocketError(const QString &error)
{
    if (m_closing)
    {
        return;
    }
    reportError(QStringLiteral("WebSocket 断开：") + error);
}

/*
 * 解析设备文本帧：先取统计，再按事件/响应分流 (audio_record_controller.py:771-853)。
 * 参数：text 一帧文本。返回：无。
 */
void AudioRecordController::handleTextMessage(const QString &text)
{
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(text.toUtf8(), &parseError);
    /* 业务条件：不是合法 JSON 对象时只报错，不猜内容 */
    if (parseError.error != QJsonParseError::NoError || !document.isObject())
    {
        reportError(QStringLiteral("收到无效 WebSocket JSON"));
        return;
    }
    const QJsonObject data = document.object();
    const QJsonObject state = data.value(QStringLiteral("state")).toObject();
    QJsonObject stats;
    /* 业务条件：事件名是 stats 时整条消息就是统计，否则取 stats 字段 */
    if (data.value(QStringLiteral("type")).toString() == QStringLiteral("event")
        && data.value(QStringLiteral("event")).toString() == QStringLiteral("stats"))
    {
        stats = data;
    }
    else
    {
        stats = data.value(QStringLiteral("stats")).toObject();
    }
    if (!stats.isEmpty())
    {
        handleStats(stats);
    }
    /* 业务条件：不是 RPC 响应就按事件处理，完成/停止/错误事件顺手释放 HTTP */
    if (data.value(QStringLiteral("type")).toString() != QStringLiteral("response"))
    {
        const QString event = data.value(QStringLiteral("event")).toString();
        const bool playbackOver = data.value(QStringLiteral("type")).toString()
                                      == QStringLiteral("event")
                                  && (event == QStringLiteral("completed")
                                      || event == QStringLiteral("stopped")
                                      || event == QStringLiteral("error"));
        if (playbackOver)
        {
            stopHttp();
        }
        if (m_cb.state)
        {
            m_cb.state(state, data);
        }
        return;
    }
    handleResponse(data);
}

/* 处理一条 RPC 响应：字段齐全且命令匹配才唤醒等待项 (FB-336) */
void AudioRecordController::handleResponse(const QJsonObject &data)
{
    const QStringList required = {QStringLiteral("request_id"), QStringLiteral("command"),
                                  QStringLiteral("ok"), QStringLiteral("state"),
                                  QStringLiteral("error")};
    bool complete = true;
    for (const QString &key : required)
    {
        /* 业务条件：任一必需字段缺失就不当可用响应 */
        if (!data.contains(key))
        {
            complete = false;
        }
    }
    /* 业务条件：ok 必须是布尔值，字符串或缺失都算不完整响应 */
    if (!complete || !data.value(QStringLiteral("ok")).isBool())
    {
        reportError(QStringLiteral("收到不完整的 WebSocket response"));
        return;
    }
    resolvePending(data.value(QStringLiteral("request_id")).toString(),
                   data.value(QStringLiteral("ok")).toBool(), data);
    if (m_cb.state)
    {
        m_cb.state(data.value(QStringLiteral("state")).toObject(), data);
    }
}

/* 按 request_id 与命令名唤醒等待项并停掉超时定时器 */
void AudioRecordController::resolvePending(const QString &requestId, bool ok,
                                           const QJsonObject &response)
{
    const auto iterator = m_pending.constFind(requestId);
    /* 业务条件：没有等待项或等待项命令与响应对不上时只更新界面 */
    if (iterator == m_pending.constEnd())
    {
        return;
    }
    PendingCall call = iterator.value();
    m_pending.remove(requestId);
    if (call.timer != nullptr)
    {
        call.timer->stop();
        call.timer->deleteLater();
    }
    if (call.handler)
    {
        call.handler(ok, response);
    }
}

/* 收设备统计：更新序号、丢帧与设备错误数，录音中顺带刷指标 (FB-363) */
void AudioRecordController::handleStats(const QJsonObject &stats)
{
    const QStringList keys = {QStringLiteral("upFrames"), QStringLiteral("sequenceGaps"),
                              QStringLiteral("queueDrops"), QStringLiteral("wsErrors")};
    for (const QString &key : keys)
    {
        /* 业务条件：设备只上报部分字段时，其余字段保留上次值 */
        if (stats.contains(key))
        {
            m_deviceStats[key] = stats.value(key);
        }
    }
    m_stats.sequenceGaps = m_deviceStats.value(QStringLiteral("sequenceGaps")).toInt();
    m_stats.deviceQueueDrops = m_deviceStats.value(QStringLiteral("queueDrops")).toInt();
    m_stats.deviceWsErrors = m_deviceStats.value(QStringLiteral("wsErrors")).toInt();
    /* 业务条件：设备上报已上传帧数时才更新序号显示（零基） */
    if (stats.contains(QStringLiteral("upFrames")))
    {
        m_lastSequence = qMax(0, m_deviceStats.value(QStringLiteral("upFrames")).toInt() - 1);
    }
    if (m_recording)
    {
        emitMetrics(false);
    }
}

/* 发一条 WS RPC：登记等待项与超时，命令名随负载一起发出 (audio_record_controller.py:855-904) */
void AudioRecordController::requestRpc(const QString &command, const QJsonObject &params,
                                       int timeoutMs,
                                       const std::function<void(bool, const QJsonObject &)> &handler)
{
    /* 业务条件：没有可用链路时直接按失败回调，不让流程等超时 */
    if (!isConnected())
    {
        handler(false, QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("command"), command},
                                   {QStringLiteral("error"), QStringLiteral("WebSocket 未连接")}});
        return;
    }
    const QString requestId = randomHex32();
    PendingCall call;
    call.command = command;
    call.handler = handler;
    call.timer = new QTimer(this);
    call.timer->setSingleShot(true);
    const QJsonObject payload{{QStringLiteral("request_id"), requestId},
                              {QStringLiteral("command"), command},
                              {QStringLiteral("params"), params}};
    QObject::connect(call.timer, &QTimer::timeout, this, [this, requestId, command]()
    {
        const auto iterator = m_pending.find(requestId);
        /* 业务条件：等待项已被回包摘掉时超时不再重复回调 */
        if (iterator == m_pending.end())
        {
            return;
        }
        std::function<void(bool, const QJsonObject &)> lateHandler = iterator.value().handler;
        if (iterator.value().timer != nullptr)
        {
            iterator.value().timer->deleteLater();
        }
        m_pending.erase(iterator);
        if (lateHandler)
        {
            lateHandler(false, QJsonObject{{QStringLiteral("ok"), false},
                                           {QStringLiteral("command"), command},
                                           {QStringLiteral("error"),
                                            command + QStringLiteral(" 响应超时")}});
        }
    });
    m_pending.insert(requestId, call);
    call.timer->start(timeoutMs);
    const QString text = QString::fromUtf8(QJsonDocument(payload).toJson(QJsonDocument::Compact));
    /* 业务条件：底层发不出去时按失败收尾，避免等待项永挂 */
    if (!m_transport->sendText(text))
    {
        resolvePending(requestId, false,
                       QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("command"), command},
                                   {QStringLiteral("error"), QStringLiteral("WebSocket 发送失败")}});
    }
}

/* 连接失效时唤醒全部等待项 (audio_record_controller.py:584-608) */
void AudioRecordController::failPending(const QString &reason)
{
    const QStringList requestIds = m_pending.keys();
    for (const QString &requestId : requestIds)
    {
        resolvePending(requestId, false,
                       QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), reason}});
    }
    m_pending.clear();
}

/* configure 参数字典，网站与工具共用 (FB-345) */
namespace
{
QJsonObject configureParams(int mode)
{
    return QJsonObject{{QStringLiteral("sample_rate"), joytool::kSampleRate},
                       {QStringLiteral("bits_per_sample"), joytool::kSampleWidth * 8},
                       {QStringLiteral("channels"), joytool::kWireChannels},
                       {QStringLiteral("mic_gain"), 34},
                       {QStringLiteral("channel_type"), QStringLiteral("MRNN")},
                       {QStringLiteral("joytool_mode"), mode}};
}
} // namespace

/* 发 configure；forRecording 为真时成功后再建 WAV 并请求设备开始 (FB-347) */
void AudioRecordController::sendConfigure(int mode, bool forRecording)
{
    requestRpc(QStringLiteral("configure"), configureParams(mode), 5000,
               [this, mode, forRecording](bool ok, const QJsonObject &response)
               {
                   /* 业务条件：configure 被设备拒绝时按启动失败收尾 */
                   if (!ok)
                   {
                       const QString reason =
                           response.value(QStringLiteral("error")).toString().isEmpty()
                               ? QStringLiteral("configure 失败")
                               : response.value(QStringLiteral("error")).toString();
                       reportError(reason);
                       finishAction();
                       return;
                   }
                   m_mode = mode;
                   if (!forRecording)
                   {
                       finishAction();
                       return;
                   }
                   if (!openWavFile(mode))
                   {
                       finishAction();
                       return;
                   }
                   m_recording = true;
                   requestRpc(QStringLiteral("start_recording"), QJsonObject(), 5000,
                              [this](bool started, const QJsonObject &startResponse)
                              {
                                  /* 业务条件：设备没确认启动时丢弃刚建的空文件 (FB-348) */
                                  if (!started)
                                  {
                                      m_recording = false;
                                      closeWav(QStringLiteral("启动失败"));
                                      reportError(startResponse.value(QStringLiteral("error"))
                                                      .toString());
                                      finishAction();
                                      return;
                                  }
                                  if (m_cb.record)
                                  {
                                      m_cb.record(true, false, false);
                                  }
                                  finishAction();
                              });
               });
}

/* 开始录音：校验模式号后走 configure→建 WAV→start_recording (FB-346/347) */
void AudioRecordController::startRecording(int mode)
{
    if (!beginAction(QStringLiteral("开始")))
    {
        return;
    }
    /* 业务条件：只接受模式 1 与 2 */
    if (!kModeNames.contains(mode))
    {
        reportError(QStringLiteral("录音模式仅支持1或2"));
        finishAction();
        return;
    }
    m_mode = mode;
    sendConfigure(mode, true);
}

/* 停止录音：请求设备停止后出最终指标、关文件并回报完整性 (FB-350) */
void AudioRecordController::stopRecording()
{
    if (!beginAction(QStringLiteral("停止")))
    {
        return;
    }
    stopRecordingSteps([this]() { finishAction(); });
}

/* 停止录音的实际步骤；next 用于退出流程接着往下走 */
void AudioRecordController::stopRecordingSteps(const std::function<void()> &next)
{
    requestRpc(QStringLiteral("stop_recording"), QJsonObject(), 5000,
               [this, next](bool ok, const QJsonObject &response)
               {
                   /* 业务条件：设备确认停止才算完整收尾，否则只报错并保留文件 */
                   if (ok)
                   {
                       emitMetrics(true);
                   }
                   else
                   {
                       reportError(response.value(QStringLiteral("error")).toString());
                   }
                   m_recording = false;
                   closeWav(QStringLiteral("停止"));
                   if (ok && m_cb.record)
                   {
                       m_cb.record(false, m_stats.isComplete(), true);
                   }
                   if (next)
                   {
                       next();
                   }
               });
}

/* 退出：录音→播放→WS→设备服务顺序 (FB-306) */
void AudioRecordController::exitSession()
{
    if (!beginAction(QStringLiteral("退出")))
    {
        return;
    }
    /* 业务条件：正在录音时先按停止流程收尾，再继续退出 */
    if (m_recording)
    {
        stopRecordingSteps([this]() { exitStepSocket(); });
        return;
    }
    exitStepSocket();
}

/* 退出第二步：有 WS 时请求 exit_recording，错误留到收尾统一报 */
void AudioRecordController::exitStepSocket()
{
    if (!isConnected())
    {
        exitStepService();
        return;
    }
    requestRpc(QStringLiteral("exit_recording"), QJsonObject(), 5000,
               [this](bool ok, const QJsonObject &response)
               {
                   if (!ok)
                   {
                       m_exitError = response.value(QStringLiteral("error")).toString();
                   }
                   exitStepService();
               });
}

/* 退出第三步：关设备服务、关 WS 与 HTTP，最后按优先级报错 (FB-306/340) */
void AudioRecordController::exitStepService()
{
    disableDeviceService(2000, [this](bool ok, const QString &serviceError)
    {
        closeSocket();
        stopHttp();
        m_hasEndpoint = false;
        if (m_cb.connection)
        {
            m_cb.connection(QStringLiteral("已断开"));
        }
        /* 业务条件：设备服务关闭失败优先报，其次才是退出时的 WS 错误 */
        if (!ok && !serviceError.isEmpty())
        {
            reportError(serviceError);
        }
        else if (!m_exitError.isEmpty())
        {
            reportError(m_exitError);
        }
        m_exitError.clear();
        finishAction();
    });
}

/* 以 0x0FEE=0 关设备服务；只有本轮真开过才下发，避免把退出变成设备重启 */
void AudioRecordController::disableDeviceService(int timeoutMs,
                                                const std::function<void(bool, const QString &)> &done)
{
    if (!m_deviceEnabled)
    {
        done(true, QString());
        return;
    }
    m_deviceEnabled = false;
    m_rebootGuardUntilMs = m_clock.elapsed() + kDeviceRebootGuardMs;
    sendAt(kRecordEnableCmd, QByteArray(1, '\x00'), timeoutMs,
           [done](bool ok, const QByteArray &payload)
           {
               const bool closed = ok && payload.size() == 8 && quint8(payload.at(0)) == 0
                                   && quint8(payload.at(1)) == 0;
               /* 业务条件：回包不是「已关闭」时按关闭失败回报 */
               if (!closed)
               {
                   done(false, QStringLiteral("录音测试服务关闭失败"));
                   return;
               }
               done(true, QString());
           });
}

/* 建本轮录音文件并清零统计 (FB-351/352) */
bool AudioRecordController::openWavFile(int mode)
{
    openWav(mode);
    return m_wav.isOpen();
}

/* 按模式名建 wav 目录下的新文件，并播报路径 */
void AudioRecordController::openWav(int mode)
{
    closeWav(QStringLiteral("切换"));
    const QString directory = QDir(m_appDir).filePath(QStringLiteral("wav"));
    QDir().mkpath(directory);
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss_zzz"));
    m_wavPath = QDir(directory).filePath(
        QStringLiteral("%1_%2.wav").arg(stamp, kModeNames.value(mode)));
    QString error;
    if (!m_wav.open(m_wavPath, joytool::kSampleRate, joytool::kChannels,
                    joytool::kSampleWidth, &error))
    {
        reportError(QStringLiteral("WAV 创建失败：") + error);
        m_wavPath.clear();
        return;
    }
    m_aborted = false;
    m_startedAtMs = m_clock.elapsed();
    /* 记成负的节流窗口：第一帧指标必须立即发出去，不能让开头的 250ms 被吞掉 */
    m_lastMetricsAtMs = -kMetricsThrottleMs;
    m_stats.reset();
    m_deviceStats = QJsonObject{{QStringLiteral("upFrames"), 0},
                                {QStringLiteral("sequenceGaps"), 0},
                                {QStringLiteral("queueDrops"), 0},
                                {QStringLiteral("wsErrors"), 0}};
    m_lastSequence = -1;
    if (m_cb.fileOpened)
    {
        m_cb.fileOpened(m_wavPath);
    }
}

/* 关当前录音文件并播报路径、原因与完整性 (FB-362) */
void AudioRecordController::closeWav(const QString &reason)
{
    if (!m_wav.isOpen())
    {
        m_wavPath.clear();
        return;
    }
    QString error;
    m_wav.close(&error);
    /* 业务条件：关文件失败时本轮按不完整处理，和写盘失败同一口径 */
    if (!error.isEmpty())
    {
        m_stats.countIncomplete();
    }
    const QString path = m_wavPath;
    m_wavPath.clear();
    if (m_cb.fileClosed)
    {
        m_cb.fileClosed(path, reason, m_stats.isComplete());
    }
}

/* WS 收线程的入口：先过队列上限再消费，避免积压把内存撑爆 (FB-358) */
void AudioRecordController::enqueueWirePcm(const QByteArray &packet)
{
    /* 业务条件：待处理帧已到 512 帧上限时直接丢弃并计数，不反压设备 */
    if (m_pcmQueue.size() >= kPcmQueueMax)
    {
        m_stats.countIncomplete();
        return;
    }
    m_pcmQueue.append(packet);
    drainPcmQueue();
}

/* 把队列里的帧全部消费掉（本实现消费不阻塞，入队后立即清空） */
void AudioRecordController::drainPcmQueue()
{
    while (!m_pcmQueue.isEmpty())
    {
        consumeWirePcm(m_pcmQueue.takeFirst());
    }
}

/* 一帧线路 PCM：校验→抽双声道→写文件→累计电平统计 (FB-353/354/355/356) */
void AudioRecordController::consumeWirePcm(const QByteArray &packet)
{
    QByteArray stereo;
    /* 业务条件：空包或长度不是四个 16bit 采样组的整数倍时只记不完整 (FB-353) */
    if (!joytool::extractStereoFromWire(packet, &stereo))
    {
        m_stats.countIncomplete();
        emitMetrics(false);
        return;
    }
    /* 业务条件：没在录音或文件已关闭时收到的包一律丢弃并计数 (FB-354) */
    if (!m_recording || !m_wav.isOpen())
    {
        m_stats.countIncomplete();
        emitMetrics(false);
        return;
    }
    int writtenFrames = 0;
    QString error;
    /* 业务条件：写盘失败时报错并计入不完整，本轮不再判完整 (FB-357) */
    if (!m_wav.writeFrames(stereo, &writtenFrames, &error))
    {
        m_stats.countIncomplete();
        reportError(QStringLiteral("WAV 写入失败：") + error);
        return;
    }
    m_stats.addFrame(stereo);
    emitMetrics(false);
}

/* 发布录音指标快照：录音中最多 250ms 一次，force 时立即发 (FB-359/360) */
void AudioRecordController::emitMetrics(bool force)
{
    const qint64 now = m_clock.elapsed();
    /* 业务条件：未强制且距上次发布不足 250 毫秒时按节流丢弃 */
    if (!force && now - m_lastMetricsAtMs < kMetricsThrottleMs)
    {
        return;
    }
    m_lastMetricsAtMs = now;
    AudioPanel::RecordMetrics metrics;
    metrics.frames = m_stats.frames;
    metrics.pcmBytes = m_stats.pcmBytes;
    metrics.seconds = m_stats.seconds();
    /* 业务条件：还没有录音起点时速率按 0 显示，避免除零 */
    const double elapsedSeconds =
        m_startedAtMs > 0 ? qMax(0.001, (now - m_startedAtMs) / 1000.0) : 0.0;
    metrics.rate = elapsedSeconds > 0.0 ? m_stats.pcmBytes / elapsedSeconds : 0.0;
    metrics.sequence = m_lastSequence;
    metrics.gaps = m_stats.sequenceGaps;
    metrics.incomplete = m_stats.incompletePackets;
    metrics.httpBytes = m_http != nullptr ? m_http->downloadedBytes() : 0;
    metrics.peaks[0] = m_stats.peaks[0];
    metrics.peaks[1] = m_stats.peaks[1];
    metrics.rms[0] = m_stats.rms(0);
    metrics.rms[1] = m_stats.rms(1);
    metrics.clips[0] = m_stats.clipCounts[0];
    metrics.clips[1] = m_stats.clipCounts[1];
    metrics.queueDrops = m_stats.deviceQueueDrops;
    metrics.wsErrors = m_stats.deviceWsErrors;
    metrics.complete = m_stats.isComplete();
    if (m_cb.metrics)
    {
        m_cb.metrics(metrics);
    }
}

/* 选择播放文件：校验、必要时转 16k，并把源文件信息播报出去 (FB-367/368/369) */
void AudioRecordController::selectWav(const QString &path)
{
    if (!beginAction(QStringLiteral("选择")))
    {
        return;
    }
    /* 业务条件：播放服务还在时拒绝切换文件，避免截断设备下载 (FB-366) */
    if (m_http != nullptr)
    {
        reportError(QStringLiteral("播放中请先停止，再选择新的 WAV"));
        finishAction();
        return;
    }
    joytool::WavInfo info;
    qint64 frames = 0;
    QString error;
    if (!inspectWav(path, &info, &frames, &error))
    {
        reportError(error);
        finishAction();
        return;
    }
    cleanupConvertedWav();
    m_selectedWav = QFileInfo(path).absoluteFilePath();
    m_playbackWav = m_selectedWav;
    QJsonObject infoJson{{QStringLiteral("channels"), info.channels},
                         {QStringLiteral("sample_width"), info.sampleWidth},
                         {QStringLiteral("sample_rate"), info.sampleRate},
                         {QStringLiteral("frames"), double(frames)},
                         {QStringLiteral("seconds"),
                          info.sampleRate > 0 ? double(frames) / info.sampleRate : 0.0}};
    /* 业务条件：采样率不是 16kHz 时生成一份临时 16k 单声道副本 (FB-368) */
    if (info.sampleRate != joytool::kSampleRate)
    {
        QString converted;
        QString convertError;
        if (!convertWavTo16k(m_selectedWav, &converted, &convertError))
        {
            reportError(convertError);
            finishAction();
            return;
        }
        m_playbackWav = converted;
        m_convertedWav = converted;
        infoJson.insert(QStringLiteral("converted_rate"), joytool::kSampleRate);
    }
    if (m_cb.playFile)
    {
        m_cb.playFile(m_selectedWav, infoJson);
    }
    finishAction();
}

/* 用核心的整数线性插值重采样出临时 16k 单声道 WAV (audio_record_controller.py:1358-1420) */
bool AudioRecordController::convertWavTo16k(const QString &source, QString *path, QString *error)
{
    joytool::WavReader reader;
    QString readerError;
    if (!reader.open(source, &readerError))
    {
        *error = readerError;
        return false;
    }
    const joytool::WavInfo info = reader.info();
    const QByteArray pcm = reader.readPcmData(&readerError);
    if (!readerError.isEmpty())
    {
        *error = readerError;
        return false;
    }
    const QByteArray converted = joytool::resampleLinear(pcm, info.sampleRate, joytool::kSampleRate);
    const QString outputPath = QDir(QDir::tempPath())
                                   .filePath(QStringLiteral("joytool_play_%1.wav").arg(randomHex32()));
    joytool::WavWriter writer;
    int writtenFrames = 0;
    /* 业务条件：临时文件建不起来或写失败时报错，不留下半截文件 */
    if (!writer.open(outputPath, joytool::kSampleRate, 1, joytool::kSampleWidth, error)
        || !writer.writeFrames(converted, &writtenFrames, error) || !writer.close(error))
    {
        writer.close(nullptr);
        QFile::remove(outputPath);
        return false;
    }
    *path = outputPath;
    return true;
}

/* 删掉本控制器生成的临时 16k 副本，用户原文件永不删除 (FB-368) */
void AudioRecordController::cleanupConvertedWav()
{
    const QString path = m_convertedWav;
    m_convertedWav.clear();
    if (!path.isEmpty())
    {
        QFile::remove(path);
    }
}

/* 播放：起临时 HTTP，把局域网 URL 与循环标志交给设备 (FB-370/371/372/373) */
void AudioRecordController::play(bool loop)
{
    if (!beginAction(QStringLiteral("播放")))
    {
        return;
    }
    /* 业务条件：已有播放服务时拒绝重复播放 */
    if (m_http != nullptr)
    {
        reportError(QStringLiteral("正在播放，请先停止"));
        finishAction();
        return;
    }
    /* 业务条件：还没选文件时拒绝播放 */
    if (m_selectedWav.isEmpty())
    {
        reportError(QStringLiteral("请先选择 WAV"));
        finishAction();
        return;
    }
    /* 业务条件：还没拿到设备端点时拒绝播放 */
    if (!m_hasEndpoint)
    {
        reportError(QStringLiteral("设备端点未知"));
        finishAction();
        return;
    }
    QString ipError;
    const QString lanIp = lanIpFor(m_endpointHost, &ipError);
    if (lanIp.isEmpty())
    {
        reportError(ipError);
        finishAction();
        return;
    }
    startHttp(m_endpointHost);
    if (m_http == nullptr)
    {
        reportError(QStringLiteral("HTTP 服务启动失败"));
        finishAction();
        return;
    }
    const QString url = QStringLiteral("http://%1:%2%3")
                            .arg(lanIp)
                            .arg(m_http->port())
                            .arg(m_httpPath);
    requestRpc(QStringLiteral("start_playback"),
               QJsonObject{{QStringLiteral("url"), url}, {QStringLiteral("loop"), loop}}, 10000,
               [this, loop](bool ok, const QJsonObject &response)
               {
                   /* 业务条件：设备拒绝播放时释放本地 HTTP 监听 (FB-373) */
                   if (!ok)
                   {
                       stopHttp();
                       reportError(response.value(QStringLiteral("error")).toString());
                       finishAction();
                       return;
                   }
                   if (m_cb.play)
                   {
                       m_cb.play(true, loop);
                   }
                   finishAction();
               });
}

/* 停止播放：请求设备停止，无论成败都关本地 HTTP (FB-374) */
void AudioRecordController::stopPlayback()
{
    if (!beginAction(QStringLiteral("停止播放")))
    {
        return;
    }
    requestRpc(QStringLiteral("stop_playback"), QJsonObject(), 5000,
               [this](bool ok, const QJsonObject &response)
               {
                   if (ok)
                   {
                       if (m_cb.play)
                       {
                           m_cb.play(false, false);
                       }
                   }
                   else
                   {
                       reportError(response.value(QStringLiteral("error")).toString());
                   }
                   stopHttp();
                   finishAction();
               });
}

/* 用 UDP 路由探测取访问设备时的本机 IPv4，不发任何数据 (audio_record_controller.py:1537-1558) */
QString AudioRecordController::lanIpFor(const QString &deviceIp, QString *error) const
{
    QUdpSocket probe;
    probe.connectToHost(QHostAddress(deviceIp), 9);
    const QString address = probe.localAddress().toString();
    probe.close();
    /* 业务条件：探测不到地址或只拿到回环地址时不能作为局域网地址 */
    if (address.isEmpty() || address.startsWith(QStringLiteral("127.")))
    {
        *error = QStringLiteral("无法确定设备可访问的电脑局域网 IPv4");
        return QString();
    }
    return address;
}

/* 起临时 HTTP 服务并生成本轮随机路径 (FB-371) */
void AudioRecordController::startHttp(const QString &deviceIp)
{
    Q_UNUSED(deviceIp)
    stopHttp();
    m_httpPath = QStringLiteral("/%1.wav").arg(randomHex32());
    m_http = new PlaybackHttpServer(this);
    m_http->setPath(m_httpPath);
    m_http->setFile(m_playbackWav);
    if (!m_http->start())
    {
        delete m_http;
        m_http = nullptr;
        return;
    }
    if (m_cb.http)
    {
        m_cb.http(QStringLiteral("0.0.0.0:%1").arg(m_http->port()));
    }
}

/* 停掉临时 HTTP 并释放端口，重复调用安全 (FB-364) */
void AudioRecordController::stopHttp()
{
    if (m_http == nullptr)
    {
        return;
    }
    PlaybackHttpServer *server = m_http;
    m_http = nullptr;
    server->stop();
    server->deleteLater();
}

/* 串口掉线：释放 WS/HTTP 并报离线 (audio_record_controller.py:1640-1652) */
void AudioRecordController::handleDeviceDisconnect()
{
    closeSocket();
    stopHttp();
    m_hasEndpoint = false;
    if (m_cb.wifi)
    {
        m_cb.wifi(QStringLiteral("ESP32 已离线"), QStringLiteral("--"));
    }
    if (m_cb.connection)
    {
        m_cb.connection(QStringLiteral("已断开"));
    }
}

/* 程序退出：尽力结束业务并释放本地资源，不阻塞退出 (audio_record_controller.py:1654-1675) */
void AudioRecordController::shutdown()
{
    m_closing = true;
    if (m_bus != nullptr && m_bus->isOpen() && m_deviceEnabled)
    {
        m_deviceEnabled = false;
        m_bus->writeAt(kRecordEnableCmd, QByteArray(1, '\x00'));
    }
    closeSocket();
    stopHttp();
    cleanupConvertedWav();
}

/*
 * 构造音频页：先建下半区（含曲线画布），再建控制区，最后接控制器回调。
 * 参数：bus 串口总线；parent 父控件。
 * 返回：无。
 */
AudioPanel::AudioPanel(SerialBus *bus, QWidget *parent)
    : QWidget(parent)
    , m_bus(bus)
{
    setObjectName(QStringLiteral("audioPanel"));
    m_recorder = new AudioRecordController(bus, this);
    m_recorder->setAppDir(paths::appDir());

    QVBoxLayout *layout = new QVBoxLayout(this);
    layout->setContentsMargins(widgets::theme::SP_LG, widgets::theme::SP_LG, widgets::theme::SP_LG,
                               widgets::theme::SP_LG);
    layout->setSpacing(widgets::theme::SP_MD);

    m_bodySplitter = new QSplitter(Qt::Vertical, this);
    m_bodySplitter->setObjectName(QStringLiteral("audioBodySplitter"));
    /* 源码上下分栏：上面是控制区（占 0.58），下面是曲线预览与设备回包 (serial_page.py:787-816) */
    m_bodySplitter->addWidget(buildControlArea());
    m_bodySplitter->addWidget(buildDisplayArea());
    m_bodySplitter->setStretchFactor(0, 58);
    m_bodySplitter->setStretchFactor(1, 42);
    m_bodySplitter->setSizes({580, 420});
    m_bodySplitter->setChildrenCollapsible(false);
    layout->addWidget(m_bodySplitter, 1);

    wireRecorder();
    if (m_bus != nullptr)
    {
        connect(m_bus, &SerialBus::atFrameReceived, this, &AudioPanel::handleAtFrame);
        connect(m_bus, &SerialBus::disconnected, this,
                [this]() { m_recorder->handleDeviceDisconnect(); });
    }
    refreshSensitivityActual();
    refreshCurveCanvas();
}

/* 析构音频页：停录音/播放/HTTP。参数：无。返回：无。 */
AudioPanel::~AudioPanel()
{
    if (m_recorder != nullptr)
    {
        m_recorder->shutdown();
    }
}

/* 单测注入 WS。参数：transport 假的 WS 实现。返回：无。 */
void AudioPanel::setWsTransport(transport::WsTransport *transport)
{
    m_recorder->setWsTransport(transport);
}

/* 单测改录音目录。参数：dir 目录。返回：无。 */
void AudioPanel::setAppDir(const QString &dir)
{
    m_recorder->setAppDir(dir);
}

/* 当前待下发曲线的 101 档 dB。参数：无。返回：dB 列表，空表表示没有折线。 */
QList<double> AudioPanel::curveDbPoints() const
{
    const CurveChoice choice = parseCurve();
    if (!choice.error.isEmpty())
    {
        return QList<double>();
    }
    return joytool::volumeCurveDbPoints(choice.type, choice.hundredths);
}

/* 收设备回包并刷新只读状态 (FB-329/330/331/342) */
void AudioPanel::handleAtFrame(const protocol::AtFrame &frame)
{
    if (frame.payload.isEmpty())
    {
        return;
    }
    const int status = quint8(frame.payload.at(0));
    /* 业务条件：0x8401 只看首字节音量；0x8204 首字节 0 表示成功；0x841E 首字节 0 表示成功 */
    if (frame.commandId == kVolRsp)
    {
        m_stVolumeLabel->setText(QString::number(status));
        return;
    }
    if (frame.commandId == kVoiceParamRsp)
    {
        const bool ok = status == 0;
        m_stMicLabel->setText(ok ? QString::number(m_mic) : QStringLiteral("失败"));
        m_stAecLabel->setText(ok ? QString::number(m_aec) : QStringLiteral("失败"));
        m_curveStateLabel->setText(ok ? QStringLiteral("已下发") : QStringLiteral("下发失败"));
        return;
    }
    if (frame.commandId == kKwsSensRsp)
    {
        m_sensStateLabel->setText(status == 0 ? QStringLiteral("已下发")
                                              : QStringLiteral("下发失败"));
    }
}

/* 控制区滚轮：指针停在滑条/按钮上也滚控制区，事件到此为止 (FB-290) */
bool AudioPanel::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() != QEvent::Wheel || m_audioScroll == nullptr)
    {
        return QWidget::eventFilter(watched, event);
    }
    QWidget *widget = qobject_cast<QWidget *>(watched);
    /* 业务条件：只处理控制区内容里的控件，其它控件照常收滚轮 */
    if (widget == nullptr || !m_audioScroll->isAncestorOf(widget))
    {
        return QWidget::eventFilter(watched, event);
    }
    QScrollBar *bar = m_audioScroll->verticalScrollBar();
    auto *wheel = static_cast<QWheelEvent *>(event);
    const int steps = int(wheel->angleDelta().y() / 120.0 * kWheelUnitsPerNotch);
    bar->setValue(bar->value() - steps * kWheelPixelsPerUnit);
    /* 源码返回 break 阻止外层容器再滚一次，这里同理吃掉事件 */
    return true;
}

/*
 * 造上半区：五张卡片放进滚动容器。
 * 参数：无。返回：滚动容器控件。
 */
QWidget *AudioPanel::buildControlArea()
{
    m_audioScroll = new widgets::ScrollFrame(this);
    m_audioScroll->setObjectName(QStringLiteral("audioScroll"));
    m_audioScroll->setMinimumHeight(260);
    /* 源码把滚动区刷成页面底色，卡片才会从背景里浮出来 (serial_page.py:891-902) */
    m_audioScroll->setStyleSheet(
        QStringLiteral("QScrollArea#audioScroll, QWidget#scrollBody { background-color: %1; }")
            .arg(widgets::theme::getColor(QStringLiteral("bg"))));
    QWidget *body = m_audioScroll->body();
    QVBoxLayout *layout = new QVBoxLayout(body);
    layout->setContentsMargins(widgets::theme::SP_SM, widgets::theme::SP_SM, widgets::theme::SP_SM,
                               widgets::theme::SP_SM);
    layout->setSpacing(widgets::theme::SP_MD);
    layout->addWidget(buildVolumeCard(body));
    layout->addWidget(buildGainCard(body));
    layout->addWidget(buildSensitivityCard(body));
    layout->addWidget(buildRecordCard(body));
    layout->addWidget(buildCurveCard(body));
    layout->addStretch(1);
    installWheelForwarding(body);
    return m_audioScroll;
}

/* 音量卡：大号数值 + 说明 + 滑条，拖动只改数值、松手下发 (FB-291) */
QWidget *AudioPanel::buildVolumeCard(QWidget *parent)
{
    widgets::Card *card = new widgets::Card(QStringLiteral("card"), QStringLiteral("border_soft"),
                                            parent);
    card->setObjectName(QStringLiteral("volumeCard"));
    QVBoxLayout *layout = new QVBoxLayout(card);
    layout->setContentsMargins(widgets::theme::SP_MD, widgets::theme::SP_MD,
                               widgets::theme::SP_MD, widgets::theme::SP_MD);
    layout->setSpacing(widgets::theme::SP_SM);
    layout->addWidget(widgets::sectionTitle(QStringLiteral("音量"), QStringLiteral("card"), card));

    QWidget *row = new QWidget(card);
    QHBoxLayout *rowLayout = new QHBoxLayout(row);
    rowLayout->setContentsMargins(0, 0, 0, 0);
    rowLayout->setSpacing(widgets::theme::SP_SM);
    m_volumeValueLabel = new QLabel(QString::number(m_volume), row);
    m_volumeValueLabel->setObjectName(QStringLiteral("volumeValueLabel"));
    m_volumeValueLabel->setFont(widgets::theme::monoFont(widgets::theme::FS_LG, true));
    m_volumeValueLabel->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("accent"))));
    m_volumeValueLabel->setFixedWidth(
        QFontMetrics(m_volumeValueLabel->font()).horizontalAdvance(QStringLiteral("000")) + 6);
    rowLayout->addWidget(m_volumeValueLabel);

    QLabel *caption = new QLabel(QStringLiteral("音量 0~100"), row);
    caption->setObjectName(QStringLiteral("volumeCaptionLabel"));
    caption->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("muted"))));
    rowLayout->addWidget(caption);

    m_volumeSlider = new QSlider(Qt::Horizontal, row);
    m_volumeSlider->setObjectName(QStringLiteral("volumeSlider"));
    m_volumeSlider->setRange(0, 100);
    m_volumeSlider->setValue(m_volume);
    rowLayout->addWidget(m_volumeSlider, 1);
    layout->addWidget(row);

    connect(m_volumeSlider, &QSlider::valueChanged, this, [this](int value)
    {
        m_volume = value;
        m_volumeValueLabel->setText(QString::number(value));
    });
    connect(m_volumeSlider, &QSlider::sliderReleased, this, [this]() { applyVolume(); });
    return card;
}

/* 增益卡：说明文字 + MIC/AEC 两行滑条，松手才下发 (FB-292/293) */
QWidget *AudioPanel::buildGainCard(QWidget *parent)
{
    widgets::Card *card = new widgets::Card(QStringLiteral("card"), QStringLiteral("border_soft"),
                                            parent);
    card->setObjectName(QStringLiteral("gainCard"));
    QVBoxLayout *layout = new QVBoxLayout(card);
    layout->setContentsMargins(widgets::theme::SP_MD, widgets::theme::SP_MD,
                               widgets::theme::SP_MD, widgets::theme::SP_MD);
    layout->setSpacing(widgets::theme::SP_SM);
    layout->addWidget(
        widgets::sectionTitle(QStringLiteral("MIC / AEC 增益"), QStringLiteral("card"), card));

    QLabel *caption = new QLabel(QStringLiteral("0~19, 4 = 0dB"), card);
    caption->setObjectName(QStringLiteral("gainCaptionLabel"));
    caption->setFont(widgets::theme::uiFont(widgets::theme::FS_XS));
    caption->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("muted"))));
    layout->addWidget(caption);

    m_micSlider = buildSliderRow(card, QStringLiteral("MIC"), 3, 0, 19, m_mic, &m_micValueLabel);
    m_micSlider->setObjectName(QStringLiteral("micGainSlider"));
    m_micValueLabel->setObjectName(QStringLiteral("micGainValueLabel"));
    m_aecSlider = buildSliderRow(card, QStringLiteral("AEC"), 3, 0, 19, m_aec, &m_aecValueLabel);
    m_aecSlider->setObjectName(QStringLiteral("aecGainSlider"));
    m_aecValueLabel->setObjectName(QStringLiteral("aecGainValueLabel"));

    connect(m_micSlider, &QSlider::valueChanged, this, [this](int value)
    {
        m_mic = value;
        m_micValueLabel->setText(QString::number(value));
    });
    connect(m_aecSlider, &QSlider::valueChanged, this, [this](int value)
    {
        m_aec = value;
        m_aecValueLabel->setText(QString::number(value));
    });
    connect(m_micSlider, &QSlider::sliderReleased, this, [this]() { applyGain(); });
    connect(m_aecSlider, &QSlider::sliderReleased, this, [this]() { applyGain(); });
    return card;
}

/* 灵敏度卡：标题带 0x041E、两路 ±10.0 滑条、下发按钮与状态 (FB-294..298) */
QWidget *AudioPanel::buildSensitivityCard(QWidget *parent)
{
    widgets::Card *card = new widgets::Card(QStringLiteral("card"), QStringLiteral("border_soft"),
                                            parent);
    card->setObjectName(QStringLiteral("sensitivityCard"));
    QVBoxLayout *layout = new QVBoxLayout(card);
    layout->setContentsMargins(widgets::theme::SP_MD, widgets::theme::SP_MD,
                               widgets::theme::SP_MD, widgets::theme::SP_MD);
    layout->setSpacing(widgets::theme::SP_XS);
    layout->addWidget(widgets::sectionTitle(QStringLiteral("唤醒 / 命令词灵敏度 (0x041E)"),
                                            QStringLiteral("card"), card));

    QLabel *caption = new QLabel(QStringLiteral("偏移 ±10, 步进 0.1, 叠加在 US673 默认阈值上"), card);
    caption->setObjectName(QStringLiteral("sensitivityCaptionLabel"));
    caption->setFont(widgets::theme::uiFont(widgets::theme::FS_XS));
    caption->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("muted"))));
    layout->addWidget(caption);

    /* 滑条按 0.1 为单位，范围 -100~100，正好覆盖 ±10.0 (FB-295) */
    m_sensWakeupSlider = buildSliderRow(card, QStringLiteral("唤醒词"), 5, -100, 100, 0,
                                        &m_sensWakeupLabel);
    m_sensWakeupSlider->setObjectName(QStringLiteral("sensWakeupSlider"));
    m_sensWakeupLabel->setObjectName(QStringLiteral("sensWakeupValueLabel"));
    m_sensWakeupLabel->setText(QStringLiteral("0.0"));
    m_sensCmdSlider = buildSliderRow(card, QStringLiteral("命令词"), 5, -100, 100, 0,
                                     &m_sensCmdLabel);
    m_sensCmdSlider->setObjectName(QStringLiteral("sensCmdSlider"));
    m_sensCmdLabel->setObjectName(QStringLiteral("sensCmdValueLabel"));
    m_sensCmdLabel->setText(QStringLiteral("0.0"));

    QWidget *actions = new QWidget(card);
    QHBoxLayout *actionsLayout = new QHBoxLayout(actions);
    actionsLayout->setContentsMargins(0, widgets::theme::SP_SM, 0, 0);
    m_sensApplyButton = new widgets::RoundedButton(QStringLiteral("下发"),
                                                   widgets::RoundedButton::Primary, actions);
    m_sensApplyButton->setObjectName(QStringLiteral("sensApplyButton"));
    actionsLayout->addWidget(m_sensApplyButton);
    actionsLayout->addStretch(1);
    m_sensStateLabel = new QLabel(QStringLiteral("待下发"), actions);
    m_sensStateLabel->setObjectName(QStringLiteral("sensStateLabel"));
    m_sensStateLabel->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("muted"))));
    actionsLayout->addWidget(m_sensStateLabel);
    layout->addWidget(actions);

    m_sensActualLabel = new QLabel(QString(), card);
    m_sensActualLabel->setObjectName(QStringLiteral("sensActualLabel"));
    m_sensActualLabel->setFont(widgets::theme::uiFont(widgets::theme::FS_XS));
    m_sensActualLabel->setWordWrap(true);
    m_sensActualLabel->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("muted"))));
    layout->addWidget(m_sensActualLabel);

    connect(m_sensWakeupSlider, &QSlider::valueChanged, this, [this](int value)
    {
        m_sensWakeup = value / 10.0;
        m_sensWakeupLabel->setText(QString::number(m_sensWakeup, 'f', 1));
        m_sensStateLabel->setText(QStringLiteral("待下发"));
        refreshSensitivityActual();
    });
    connect(m_sensCmdSlider, &QSlider::valueChanged, this, [this](int value)
    {
        m_sensCmd = value / 10.0;
        m_sensCmdLabel->setText(QString::number(m_sensCmd, 'f', 1));
        m_sensStateLabel->setText(QStringLiteral("待下发"));
        refreshSensitivityActual();
    });
    connect(m_sensApplyButton, &QPushButton::clicked, this, [this]() { applySensitivity(); });
    return card;
}

/* 录音卡：热点/IP、模式单选、四个动作按钮、WAV 选择与播放行 (FB-300..313) */
QWidget *AudioPanel::buildRecordCard(QWidget *parent)
{
    widgets::Card *card = new widgets::Card(QStringLiteral("card"), QStringLiteral("border_soft"),
                                            parent);
    card->setObjectName(QStringLiteral("recordCard"));
    QVBoxLayout *layout = new QVBoxLayout(card);
    layout->setContentsMargins(widgets::theme::SP_MD, widgets::theme::SP_MD,
                               widgets::theme::SP_MD, widgets::theme::SP_MD);
    layout->setSpacing(widgets::theme::SP_XS);
    layout->addWidget(widgets::sectionTitle(QStringLiteral("局域网录音 / WAV 播放"),
                                            QStringLiteral("card"), card));

    QWidget *status = new QWidget(card);
    QHBoxLayout *statusLayout = new QHBoxLayout(status);
    statusLayout->setContentsMargins(0, 0, 0, 0);
    m_recordWifiLabel = new QLabel(QStringLiteral("test1 未连接"), status);
    m_recordWifiLabel->setObjectName(QStringLiteral("recordWifiLabel"));
    m_recordWifiLabel->setFont(widgets::theme::uiFont(widgets::theme::FS_SM));
    m_recordWifiLabel->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("muted"))));
    statusLayout->addWidget(m_recordWifiLabel, 1);
    QLabel *ipCaption = new QLabel(QStringLiteral("设备 IP"), status);
    ipCaption->setFont(widgets::theme::uiFont(widgets::theme::FS_XS));
    ipCaption->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("muted"))));
    statusLayout->addWidget(ipCaption);
    m_recordIpLabel = new QLabel(QStringLiteral("--"), status);
    m_recordIpLabel->setObjectName(QStringLiteral("recordIpLabel"));
    m_recordIpLabel->setFont(widgets::theme::monoFont(widgets::theme::FS_SM));
    statusLayout->addWidget(m_recordIpLabel);
    layout->addWidget(status);

    layout->addWidget(buildRecordModeRow(card));
    layout->addWidget(buildRecordActionRow(card));
    layout->addWidget(buildPlayRow(card));
    return card;
}

/* 录音模式行：两个模式单选，录音期间由 record 事件统一禁用 (FB-302) */
QWidget *AudioPanel::buildRecordModeRow(QWidget *parent)
{
    QWidget *row = new QWidget(parent);
    row->setObjectName(QStringLiteral("recordModeRow"));
    QHBoxLayout *layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(widgets::theme::SP_MD);
    QLabel *caption = new QLabel(QStringLiteral("录音模式"), row);
    caption->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("muted"))));
    layout->addWidget(caption);
    m_mode1Button = new QRadioButton(QStringLiteral("模式1  MIC_RAW + AEC_REF"), row);
    m_mode1Button->setObjectName(QStringLiteral("recordMode1Button"));
    m_mode1Button->setChecked(true);
    m_mode2Button = new QRadioButton(QStringLiteral("模式2  MIC_RAW + AEC_OUT"), row);
    m_mode2Button->setObjectName(QStringLiteral("recordMode2Button"));
    layout->addWidget(m_mode1Button);
    layout->addWidget(m_mode2Button);
    layout->addStretch(1);
    return row;
}

/* 录音动作行：进入/开始/停止/退出 + 录音状态文字 (FB-303..307) */
QWidget *AudioPanel::buildRecordActionRow(QWidget *parent)
{
    QWidget *row = new QWidget(parent);
    row->setObjectName(QStringLiteral("recordActionRow"));
    QHBoxLayout *layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(widgets::theme::SP_XS);
    m_recordEnterButton = new widgets::RoundedButton(QStringLiteral("进入"),
                                                     widgets::RoundedButton::Ghost, row);
    m_recordEnterButton->setObjectName(QStringLiteral("recordEnterButton"));
    m_recordStartButton = new widgets::RoundedButton(QStringLiteral("开始"),
                                                     widgets::RoundedButton::Primary, row);
    m_recordStartButton->setObjectName(QStringLiteral("recordStartButton"));
    m_recordStopButton = new widgets::RoundedButton(QStringLiteral("停止"),
                                                    widgets::RoundedButton::Danger, row);
    m_recordStopButton->setObjectName(QStringLiteral("recordStopButton"));
    m_recordExitButton = new widgets::RoundedButton(QStringLiteral("退出"),
                                                    widgets::RoundedButton::Subtle, row);
    m_recordExitButton->setObjectName(QStringLiteral("recordExitButton"));
    layout->addWidget(m_recordEnterButton);
    layout->addWidget(m_recordStartButton);
    layout->addWidget(m_recordStopButton);
    layout->addWidget(m_recordExitButton);
    m_recordStateLabel = new QLabel(QStringLiteral("空闲"), row);
    m_recordStateLabel->setObjectName(QStringLiteral("recordStateLabel"));
    m_recordStateLabel->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("accent"))));
    layout->addWidget(m_recordStateLabel, 1);

    connect(m_recordEnterButton, &QPushButton::clicked, this, [this]() { enterRecording(); });
    connect(m_recordStartButton, &QPushButton::clicked, this, [this]() { startRecording(); });
    connect(m_recordStopButton, &QPushButton::clicked, this, [this]() { stopRecording(); });
    connect(m_recordExitButton, &QPushButton::clicked, this, [this]() { exitRecording(); });
    return row;
}

/* 播放行：选择 WAV、文件信息、循环开关、播放/停止 (FB-308..313) */
QWidget *AudioPanel::buildPlayRow(QWidget *parent)
{
    QWidget *row = new QWidget(parent);
    row->setObjectName(QStringLiteral("playRow"));
    QHBoxLayout *layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(widgets::theme::SP_XS);
    QPushButton *choose = new widgets::RoundedButton(QStringLiteral("选择单声道 WAV"),
                                                     widgets::RoundedButton::Subtle, row);
    choose->setObjectName(QStringLiteral("recordChooseWavButton"));
    layout->addWidget(choose);
    m_playFileLabel = new QLabel(QStringLiteral("未选择 WAV（16bit/单声道，自动转16kHz）"), row);
    m_playFileLabel->setObjectName(QStringLiteral("playFileLabel"));
    m_playFileLabel->setFont(widgets::theme::uiFont(widgets::theme::FS_XS));
    m_playFileLabel->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("muted"))));
    layout->addWidget(m_playFileLabel, 1);
    widgets::Chip *loopChip = widgets::toggleChip(QStringLiteral("循环"), false,
                                                  [this](bool active) { m_playLoop = active; }, row);
    loopChip->setObjectName(QStringLiteral("playLoopChip"));
    layout->addWidget(loopChip);
    QPushButton *play = new widgets::RoundedButton(QStringLiteral("播放"),
                                                   widgets::RoundedButton::Primary, row);
    play->setObjectName(QStringLiteral("recordPlayButton"));
    layout->addWidget(play);
    QPushButton *stop = new widgets::RoundedButton(QStringLiteral("停止"),
                                                   widgets::RoundedButton::Ghost, row);
    stop->setObjectName(QStringLiteral("recordStopPlayButton"));
    layout->addWidget(stop);

    connect(choose, &QPushButton::clicked, this, [this]() { chooseWav(); });
    connect(play, &QPushButton::clicked, this, [this]() { playWav(); });
    connect(stop, &QPushButton::clicked, this, [this]() { stopPlayback(); });
    return row;
}

/* 曲线卡：类型下拉 + 下发按钮 + 三套参数区 (FB-314..319) */
QWidget *AudioPanel::buildCurveCard(QWidget *parent)
{
    widgets::Card *card = new widgets::Card(QStringLiteral("card"), QStringLiteral("border_soft"),
                                            parent);
    card->setObjectName(QStringLiteral("curveCard"));
    QVBoxLayout *layout = new QVBoxLayout(card);
    layout->setContentsMargins(widgets::theme::SP_MD, widgets::theme::SP_MD,
                               widgets::theme::SP_MD, widgets::theme::SP_MD);
    layout->setSpacing(widgets::theme::SP_SM);
    layout->addWidget(
        widgets::sectionTitle(QStringLiteral("音量曲线 (0x0204)"), QStringLiteral("card"), card));

    QWidget *top = new QWidget(card);
    QHBoxLayout *topLayout = new QHBoxLayout(top);
    topLayout->setContentsMargins(0, 0, 0, 0);
    topLayout->setSpacing(widgets::theme::SP_XS);
    QLabel *caption = new QLabel(QStringLiteral("曲线类型"), top);
    caption->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("muted"))));
    topLayout->addWidget(caption);
    m_curveTypeCombo = new QComboBox(top);
    m_curveTypeCombo->setObjectName(QStringLiteral("curveTypeCombo"));
    m_curveTypeCombo->addItems({QStringLiteral("默认曲线"), QStringLiteral("对数曲线"),
                                QStringLiteral("自定义曲线")});
    m_curveTypeCombo->setFixedWidth(
        QFontMetrics(m_curveTypeCombo->font()).horizontalAdvance(QStringLiteral("自定义曲线")) + 48);
    topLayout->addWidget(m_curveTypeCombo);
    QPushButton *apply = new widgets::RoundedButton(QStringLiteral("下发曲线"),
                                                    widgets::RoundedButton::Primary, top);
    apply->setObjectName(QStringLiteral("curveApplyButton"));
    topLayout->addWidget(apply);
    topLayout->addStretch(1);
    m_curveStateLabel = new QLabel(QStringLiteral("待下发"), top);
    m_curveStateLabel->setObjectName(QStringLiteral("curveStateLabel"));
    m_curveStateLabel->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("muted"))));
    topLayout->addWidget(m_curveStateLabel);
    layout->addWidget(top);

    QWidget *params = new QWidget(card);
    QVBoxLayout *paramsLayout = new QVBoxLayout(params);
    paramsLayout->setContentsMargins(0, 0, 0, 0);
    paramsLayout->setSpacing(widgets::theme::SP_XS);
    m_curveDefaultBox = buildCurveDefaultBox(params);
    m_curveLogBox = buildCurveLogBox(params);
    m_curveCustomBox = buildCurveCustomBox(params);
    paramsLayout->addWidget(m_curveDefaultBox);
    paramsLayout->addWidget(m_curveLogBox);
    paramsLayout->addWidget(m_curveCustomBox);
    layout->addWidget(params);

    connect(m_curveTypeCombo, &QComboBox::currentIndexChanged, this,
            [this](int) { showCurveParams(); });
    connect(apply, &QPushButton::clicked, this, [this]() { applyCurve(); });
    showCurveParams();
    return card;
}

/* 默认曲线说明区：没有参数输入 (FB-318) */
QWidget *AudioPanel::buildCurveDefaultBox(QWidget *parent)
{
    QWidget *box = new QWidget(parent);
    box->setObjectName(QStringLiteral("curveDefaultBox"));
    QHBoxLayout *layout = new QHBoxLayout(box);
    layout->setContentsMargins(0, 0, 0, 0);
    QLabel *label = new QLabel(
        QStringLiteral("使用模组内置默认音量表，下发后清除模组中保存的曲线"), box);
    label->setObjectName(QStringLiteral("curveDefaultLabel"));
    label->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("muted"))));
    layout->addWidget(label);
    return box;
}

/* 对数曲线参数区：最大dB、最小dB、系数K (FB-316) */
QWidget *AudioPanel::buildCurveLogBox(QWidget *parent)
{
    QWidget *box = new QWidget(parent);
    box->setObjectName(QStringLiteral("curveLogBox"));
    QHBoxLayout *layout = new QHBoxLayout(box);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(widgets::theme::SP_SM);
    /* 参数名用与源码一致的宽 6 字符（中文按两字符宽） */
    const QStringList names = {QStringLiteral("最大dB"), QStringLiteral("最小dB"),
                               QStringLiteral("系数K")};
    QLineEdit **targets[3] = {&m_curveLogMaxEdit, &m_curveLogMinEdit, &m_curveLogKEdit};
    for (int index = 0; index < 3; ++index)
    {
        QWidget *cell = buildCurveParamCell(box, names.at(index), 6);
        *targets[index] = widgets::entry(cell);
        (*targets[index])->setText(
            QString::number(kCurveLogDefault[index] / 100.0, 'f', 2));
        cell->layout()->addWidget(*targets[index]);
        layout->addWidget(cell, 1);
    }
    m_curveLogMaxEdit->setObjectName(QStringLiteral("curveLogMaxEdit"));
    m_curveLogMinEdit->setObjectName(QStringLiteral("curveLogMinEdit"));
    m_curveLogKEdit->setObjectName(QStringLiteral("curveLogKEdit"));
    return box;
}

/* 自定义曲线参数区：11 个采样点按 4 列排布 (FB-317) */
QWidget *AudioPanel::buildCurveCustomBox(QWidget *parent)
{
    QWidget *box = new QWidget(parent);
    box->setObjectName(QStringLiteral("curveCustomBox"));
    QGridLayout *layout = new QGridLayout(box);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(widgets::theme::SP_XS);
    for (int index = 0; index < 11; ++index)
    {
        const QString name = QStringLiteral("v%1").arg(kCurvePointVols[index]);
        QWidget *cell = buildCurveParamCell(box, name, 5);
        QLineEdit *edit = widgets::entry(cell);
        edit->setObjectName(QStringLiteral("curveCustomEdit%1").arg(index));
        edit->setText(QString::number(kCurvePointsDefault[index] / 100.0, 'f', 2));
        cell->layout()->addWidget(edit);
        layout->addWidget(cell, index / 4, index % 4);
        m_curveCustomEdits.append(edit);
    }
    return box;
}

/* 造一个「参数名 + 输入框」单元格，参数名按固定字符宽对齐 (serial_page.py:1235-1261) */
QWidget *AudioPanel::buildCurveParamCell(QWidget *parent, const QString &name, int nameWidth)
{
    QWidget *cell = new QWidget(parent);
    QHBoxLayout *layout = new QHBoxLayout(cell);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(widgets::theme::SP_XS);
    QLabel *label = new QLabel(name, cell);
    label->setFont(widgets::theme::uiFont(widgets::theme::FS_XS));
    label->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("muted"))));
    label->setFixedWidth(QFontMetrics(label->font()).horizontalAdvance(QStringLiteral("中")) * nameWidth);
    layout->addWidget(label);
    return cell;
}

/* 造下半区：左曲线预览、右设备回包 (serial_page.py:791-794) */
QWidget *AudioPanel::buildDisplayArea()
{
    m_displaySplitter = new QSplitter(Qt::Horizontal, this);
    m_displaySplitter->setObjectName(QStringLiteral("audioDisplaySplitter"));
    m_displaySplitter->addWidget(buildCurvePreviewCard(m_displaySplitter));
    m_displaySplitter->addWidget(buildReplyCard(m_displaySplitter));
    /* 源码左右占比 0.52，两边最小 300 像素 */
    m_displaySplitter->setStretchFactor(0, 52);
    m_displaySplitter->setStretchFactor(1, 48);
    m_displaySplitter->setSizes({520, 480});
    m_displaySplitter->setChildrenCollapsible(false);
    return m_displaySplitter;
}

/* 曲线预览卡：标题 + 坐标轴说明 + 画布 (serial_page.py:796-816) */
QWidget *AudioPanel::buildCurvePreviewCard(QWidget *parent)
{
    widgets::Card *card = new widgets::Card(QStringLiteral("card"), QStringLiteral("border_soft"),
                                            parent);
    card->setObjectName(QStringLiteral("curvePreviewCard"));
    QVBoxLayout *layout = new QVBoxLayout(card);
    layout->setContentsMargins(widgets::theme::SP_MD, widgets::theme::SP_MD,
                               widgets::theme::SP_MD, widgets::theme::SP_MD);
    layout->setSpacing(widgets::theme::SP_XS);
    QWidget *head = new QWidget(card);
    QHBoxLayout *headLayout = new QHBoxLayout(head);
    headLayout->setContentsMargins(0, 0, 0, 0);
    QLabel *title = new QLabel(QStringLiteral("音量曲线预览"), head);
    title->setObjectName(QStringLiteral("curvePreviewTitle"));
    title->setFont(widgets::theme::uiFont(widgets::theme::FS_MD, true));
    headLayout->addWidget(title);
    headLayout->addStretch(1);
    QLabel *caption = new QLabel(QStringLiteral("横轴音量 0~100 · 纵轴 dB"), head);
    caption->setFont(widgets::theme::uiFont(widgets::theme::FS_XS));
    caption->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("faint"))));
    headLayout->addWidget(caption);
    layout->addWidget(head);
    m_curveCanvas = new CurveCanvas(card);
    m_curveCanvas->setObjectName(QStringLiteral("curveCanvas"));
    layout->addWidget(m_curveCanvas, 1);
    return card;
}

/* 设备回包卡：标题 + 刷新 + 三项只读状态 + 五项录音指标 (serial_page.py:1447-1519) */
QWidget *AudioPanel::buildReplyCard(QWidget *parent)
{
    widgets::Card *card = new widgets::Card(QStringLiteral("card"), QStringLiteral("border_soft"),
                                            parent);
    card->setObjectName(QStringLiteral("replyCard"));
    QVBoxLayout *layout = new QVBoxLayout(card);
    layout->setContentsMargins(widgets::theme::SP_MD, widgets::theme::SP_MD,
                               widgets::theme::SP_MD, widgets::theme::SP_MD);
    layout->setSpacing(widgets::theme::SP_XS);

    QWidget *head = new QWidget(card);
    QHBoxLayout *headLayout = new QHBoxLayout(head);
    headLayout->setContentsMargins(0, 0, 0, 0);
    QLabel *title = new QLabel(QStringLiteral("设备回包"), head);
    title->setObjectName(QStringLiteral("replyTitle"));
    title->setFont(widgets::theme::uiFont(widgets::theme::FS_MD, true));
    headLayout->addWidget(title);
    headLayout->addStretch(1);
    QPushButton *refresh = new widgets::RoundedButton(QStringLiteral("刷新"),
                                                      widgets::RoundedButton::Subtle, head);
    refresh->setObjectName(QStringLiteral("audioRefreshButton"));
    headLayout->addWidget(refresh);
    layout->addWidget(head);

    widgets::ScrollFrame *scroller = new widgets::ScrollFrame(card);
    scroller->setObjectName(QStringLiteral("replyScroll"));
    QWidget *body = scroller->body();
    QVBoxLayout *bodyLayout = new QVBoxLayout(body);
    bodyLayout->setContentsMargins(0, 0, 0, 0);
    bodyLayout->setSpacing(widgets::theme::SP_XS);

    m_stVolumeLabel = nullptr;
    QLabel *micLabel = nullptr;
    QLabel *aecLabel = nullptr;
    bodyLayout->addWidget(buildStatusRow(body, QStringLiteral("音量"), 8,
                                         QStringLiteral("stVolumeLabel"), &m_stVolumeLabel));
    bodyLayout->addWidget(buildStatusRow(body, QStringLiteral("MIC 增益"), 8,
                                         QStringLiteral("stMicLabel"), &micLabel));
    bodyLayout->addWidget(buildStatusRow(body, QStringLiteral("AEC 增益"), 8,
                                         QStringLiteral("stAecLabel"), &aecLabel));
    m_stMicLabel = micLabel;
    m_stAecLabel = aecLabel;
    bodyLayout->addWidget(widgets::separator(Qt::Horizontal, body));
    bodyLayout->addWidget(widgets::sectionTitle(QStringLiteral("录音指标"), QStringLiteral("card"),
                                                body));

    m_connValue = buildReadonlyValue(body, QStringLiteral("recordConnectionText"), 1);
    m_fileValue = buildReadonlyValue(body, QStringLiteral("recordFileText"), 2);
    m_metricsValue = buildReadonlyValue(body, QStringLiteral("recordMetricsText"), 3);
    m_playValue = buildReadonlyValue(body, QStringLiteral("playStateText"), 1);
    m_deviceValue = buildReadonlyValue(body, QStringLiteral("deviceStateText"), 3);
    m_connValue->setPlainText(QStringLiteral("未连接"));
    m_fileValue->setPlainText(QStringLiteral("--"));
    m_metricsValue->setPlainText(QStringLiteral("帧 0 · PCM 0 B · 序号缺失 0 · 不完整 0"));
    m_playValue->setPlainText(QStringLiteral("未播放"));
    m_deviceValue->setPlainText(QStringLiteral("等待设备状态"));
    appendMetricRows(body, QStringLiteral("连接"), m_connValue);
    appendMetricRows(body, QStringLiteral("文件"), m_fileValue);
    appendMetricRows(body, QStringLiteral("采集"), m_metricsValue);
    appendMetricRows(body, QStringLiteral("播放"), m_playValue);
    appendMetricRows(body, QStringLiteral("设备"), m_deviceValue);
    bodyLayout->addStretch(1);
    layout->addWidget(scroller, 1);

    connect(refresh, &QPushButton::clicked, this, [this]() { queryDeviceState(); });
    return card;
}

/* 造一行「名称 + 只读单行状态」，名称列宽固定 (FB-327) */
QWidget *AudioPanel::buildStatusRow(QWidget *parent, const QString &name, int nameWidth,
                                    const QString &objectName, QLabel **valueOut)
{
    QWidget *row = new QWidget(parent);
    row->setObjectName(objectName + QStringLiteral("Row"));
    QHBoxLayout *layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(widgets::theme::SP_XS);
    QLabel *caption = new QLabel(name, row);
    caption->setFont(widgets::theme::uiFont(widgets::theme::FS_SM));
    caption->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("muted"))));
    caption->setFixedWidth(
        QFontMetrics(caption->font()).horizontalAdvance(QStringLiteral("中")) * nameWidth);
    layout->addWidget(caption);
    QLabel *value = new QLabel(QStringLiteral("--"), row);
    value->setObjectName(objectName);
    value->setFont(widgets::theme::monoFont(widgets::theme::FS_SM));
    value->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    value->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("text"))));
    layout->addWidget(value, 1);
    *valueOut = value;
    return row;
}

/* 把一项只读指标接到行里：名称列宽 5，与源码一致 (FB-328) */
void AudioPanel::appendMetricRows(QWidget *parent, const QString &name, QPlainTextEdit *value)
{
    QWidget *row = new QWidget(parent);
    QHBoxLayout *layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(widgets::theme::SP_XS);
    QLabel *caption = new QLabel(name, row);
    caption->setFont(widgets::theme::uiFont(widgets::theme::FS_SM));
    caption->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("muted"))));
    caption->setFixedWidth(
        QFontMetrics(caption->font()).horizontalAdvance(QStringLiteral("中")) * 5);
    caption->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    layout->addWidget(caption);
    layout->addWidget(value, 1);
    parent->layout()->addWidget(row);
}

/* 只读状态文本：可选可复制、只读、xterm 光标、按词换行 (FB-326) */
QPlainTextEdit *AudioPanel::buildReadonlyValue(QWidget *parent, const QString &name, int lines)
{
    QPlainTextEdit *edit = new QPlainTextEdit(parent);
    edit->setObjectName(name);
    edit->setReadOnly(true);
    edit->setFrameShape(QFrame::NoFrame);
    edit->setCursor(Qt::IBeamCursor);
    edit->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    edit->setFont(widgets::theme::monoFont(widgets::theme::FS_SM));
    edit->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    edit->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    edit->document()->setDocumentMargin(2);
    const int lineHeight = QFontMetrics(edit->font()).lineSpacing();
    edit->setFixedHeight(lines * lineHeight + 6);
    edit->setStyleSheet(
        QStringLiteral("QPlainTextEdit { background-color: %1; color: %2; border: none; }")
            .arg(widgets::theme::getColor(QStringLiteral("card")),
                 widgets::theme::getColor(QStringLiteral("text"))));
    return edit;
}

/* 造一行「名称 + 数值 + 滑条」；数值文本由调用方按需刷新 (FB-293/295) */
QSlider *AudioPanel::buildSliderRow(QWidget *parent, const QString &name, int valueWidth,
                                    int minimum, int maximum, int value, QLabel **valueLabel)
{
    QWidget *row = new QWidget(parent);
    QHBoxLayout *layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(widgets::theme::SP_SM);
    QLabel *nameLabel = new QLabel(name, row);
    nameLabel->setFont(widgets::theme::uiFont(widgets::theme::FS_SM, true));
    nameLabel->setFixedWidth(
        QFontMetrics(nameLabel->font()).horizontalAdvance(QStringLiteral("中")) * 4);
    layout->addWidget(nameLabel);
    QLabel *valueLabelWidget = new QLabel(QString::number(value), row);
    valueLabelWidget->setFont(widgets::theme::monoFont(widgets::theme::FS_BASE, true));
    valueLabelWidget->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("accent"))));
    valueLabelWidget->setFixedWidth(
        QFontMetrics(valueLabelWidget->font()).horizontalAdvance(QStringLiteral("0")) * valueWidth
        + 4);
    layout->addWidget(valueLabelWidget);
    QSlider *slider = new QSlider(Qt::Horizontal, row);
    slider->setRange(minimum, maximum);
    slider->setValue(value);
    layout->addWidget(slider, 1);
    parent->layout()->addWidget(row);
    *valueLabel = valueLabelWidget;
    return slider;
}

/* 曲线类型切换：先全隐再显一块，并把状态置回待下发 (FB-315) */
void AudioPanel::showCurveParams()
{
    m_curveDefaultBox->setVisible(false);
    m_curveLogBox->setVisible(false);
    m_curveCustomBox->setVisible(false);
    const int type = m_curveTypeCombo->currentIndex();
    /* 业务条件：三个参数区里只显示当前类型对应的那一个 */
    if (type == kCurveTypeDefault)
    {
        m_curveDefaultBox->setVisible(true);
    }
    else if (type == kCurveTypeLog)
    {
        m_curveLogBox->setVisible(true);
    }
    else
    {
        m_curveCustomBox->setVisible(true);
    }
    m_curveStateLabel->setText(QStringLiteral("待下发"));
    refreshCurveCanvas();
}

/* 重画预览图：非法参数写原因，默认曲线写说明，其它画折线 (FB-320/322) */
void AudioPanel::refreshCurveCanvas()
{
    if (m_curveCanvas == nullptr)
    {
        return;
    }
    const CurveChoice choice = parseCurve();
    /* 业务条件：参数非法时只在画布中央写原因，不画折线 */
    if (!choice.error.isEmpty())
    {
        m_curveCanvas->setPoints(QList<double>(), QList<int>());
        m_curveCanvas->setMessage(QStringLiteral("参数无效: ") + choice.error, true);
        return;
    }
    /* 业务条件：默认曲线没有折线可画，只写一行说明 */
    if (choice.type == kCurveTypeDefault)
    {
        m_curveCanvas->setPoints(QList<double>(), QList<int>());
        m_curveCanvas->setMessage(QStringLiteral("使用模组内置默认音量表"), false);
        return;
    }
    m_curveCanvas->setMessage(QString(), false);
    QList<int> samples;
    /* 业务条件：只有自定义曲线才在 11 个采样档位上打点 */
    if (choice.type == kCurveTypeCustom)
    {
        for (int volume : kCurvePointVols)
        {
            samples.append(volume);
        }
    }
    m_curveCanvas->setPoints(joytool::volumeCurveDbPoints(choice.type, choice.hundredths), samples);
}

/* 按两路偏移算实际阈值说明行 (FB-297) */
void AudioPanel::refreshSensitivityActual()
{
    const double wakeup = kKwsSensWakeupThreshold + m_sensWakeup;
    const double cmd = kKwsSensCmdThreshold + m_sensCmd;
    m_sensActualLabel->setText(
        QStringLiteral("US673 默认阈值: 唤醒词 %1 / 命令词 %2  ->  实际阈值: 唤醒词 %3 / 命令词 %4")
            .arg(QString::number(kKwsSensWakeupThreshold, 'g'),
                 QString::number(kKwsSensCmdThreshold, 'g'), QString::number(wakeup, 'f', 1),
                 QString::number(cmd, 'f', 1)));
}

/* 解析曲线输入：数字、上限、对数曲线的大小与系数规则 (FB-319) */
AudioPanel::CurveChoice AudioPanel::parseCurve() const
{
    CurveChoice choice;
    choice.type = m_curveTypeCombo->currentIndex();
    /* 业务条件：默认曲线没有参数，直接可用 */
    if (choice.type == kCurveTypeDefault)
    {
        return choice;
    }
    const QList<QLineEdit *> edits = choice.type == kCurveTypeLog
                                         ? QList<QLineEdit *>{m_curveLogMaxEdit, m_curveLogMinEdit,
                                                              m_curveLogKEdit}
                                         : m_curveCustomEdits;
    for (int index = 0; index < edits.size(); ++index)
    {
        bool ok = false;
        const double value = edits.at(index)->text().trimmed().toDouble(&ok);
        /* 业务条件：输入框内容不是数字时按源码文案报第几个参数 */
        if (!ok)
        {
            choice.error = QStringLiteral("第 %1 个参数不是数字: %2")
                               .arg(index + 1)
                               .arg(edits.at(index)->text().trimmed());
            return choice;
        }
        choice.hundredths.append(roundHalfEven(value * 100.0));
    }
    /* 业务条件：对数型只对最大/最小 dB 判上限，系数 K 不代表电平 */
    const QList<int> checked = choice.type == kCurveTypeLog ? choice.hundredths.mid(0, 2)
                                                            : choice.hundredths;
    for (int value : checked)
    {
        /* 业务条件：超过 -1.00dB 的档位会被模组截断，直接拦截 */
        if (value > kCurveDbLimit)
        {
            choice.error = QStringLiteral("参数 %1 dB 超过上限 %2 dB（模组最大增益 14602）")
                               .arg(QString::number(value / 100.0, 'f', 2),
                                    QString::number(kCurveDbLimit / 100.0, 'f', 2));
            return choice;
        }
    }
    if (choice.type == kCurveTypeLog && choice.hundredths.at(1) > choice.hundredths.at(0))
    {
        choice.error = QStringLiteral("最小 dB 不能高于最大 dB");
        return choice;
    }
    if (choice.type == kCurveTypeLog && choice.hundredths.at(2) < 0)
    {
        choice.error = QStringLiteral("系数 K 不能为负数");
    }
    return choice;
}

/* 组 0x0204 负载：两个大端浮点增益 + RMS 三整型 + 曲线类型 + 曲线参数 (FB-293/323) */
QByteArray AudioPanel::voiceParamPayload(const CurveChoice &choice) const
{
    QByteArray payload;
    appendBigEndianFloat(&payload, float(m_mic));
    appendBigEndianFloat(&payload, float(m_aec));
    appendBigEndian(&payload, quint32(kRmsTypeDefault), 1);
    appendBigEndian(&payload, quint32(kRmsP1Default), 4);
    appendBigEndian(&payload, quint32(kRmsP2Default), 4);
    appendBigEndian(&payload, quint32(kRmsP3Default), 4);
    appendBigEndian(&payload, quint32(choice.type), 1);
    for (int value : choice.hundredths)
    {
        appendBigEndian(&payload, quint32(value), 4);
    }
    return payload;
}

/* 发一帧 AT 并记失败原因；未连接时按源码文案记一条提示 (FB-340) */
bool AudioPanel::sendFrame(quint16 commandId, const QByteArray &payload)
{
    if (m_bus == nullptr || !m_bus->isOpen())
    {
        if (m_bus != nullptr)
        {
            m_bus->log(joytool::LogLevel::Monitor, QStringLiteral("!! 未连接, 无法发送"));
        }
        return false;
    }
    /* 业务条件：端口开着但写失败时报写失败，界面不能静默吞掉 */
    if (!m_bus->writeAt(commandId, payload))
    {
        m_bus->log(joytool::LogLevel::Monitor, QStringLiteral("!! 发送失败: 串口写入失败"));
        return false;
    }
    return true;
}

/* 松手下发音量：负载一字节 (FB-291) */
void AudioPanel::applyVolume()
{
    sendFrame(kVolSetCmd, QByteArray(1, char(quint8(m_volume))));
}

/* 松手/下发曲线：先校验曲线，再把增益与曲线合并成一帧 (FB-323) */
void AudioPanel::applyGain()
{
    const CurveChoice choice = parseCurve();
    /* 业务条件：曲线参数非法时只弹窗，不增帧 (FB-319) */
    if (!choice.error.isEmpty())
    {
        showWarning(QStringLiteral("音量曲线参数无效"), choice.error);
        return;
    }
    sendFrame(kVoiceParamSetCmd, voiceParamPayload(choice));
}

/* 曲线卡「下发曲线」：校验后复用增益下发入口 (FB-323) */
void AudioPanel::applyCurve()
{
    const CurveChoice choice = parseCurve();
    /* 业务条件：参数非法时弹窗并停在本地，不下发任何帧 */
    if (!choice.error.isEmpty())
    {
        showWarning(QStringLiteral("音量曲线参数无效"), choice.error);
        return;
    }
    applyGain();
}

/* 下发两路灵敏度偏移，越界弹窗并放弃 (FB-298/299) */
void AudioPanel::applySensitivity()
{
    const int wakeup01 = roundHalfEven(m_sensWakeup * kKwsSensScale);
    const int cmd01 = roundHalfEven(m_sensCmd * kKwsSensScale);
    /* 业务条件：任一路换算后超出 ±100 就拒绝下发 */
    if (wakeup01 < -100 || wakeup01 > 100 || cmd01 < -100 || cmd01 > 100)
    {
        showWarning(QStringLiteral("灵敏度偏移超出范围"),
                    QStringLiteral("两路偏移都必须在 ±%1 之间")
                        .arg(QString::number(kKwsSensLimit, 'g')));
        return;
    }
    QByteArray payload;
    payload.append(char(quint8(wakeup01)));
    payload.append(char(quint8(cmd01)));
    sendFrame(kKwsSensCmd, payload);
}

/* 弹警告框：标题与正文对齐源码，用非模态避免界面被弹窗冻住 (FB-299/319) */
void AudioPanel::showWarning(const QString &title, const QString &text)
{
    QMessageBox *box = new QMessageBox(QMessageBox::Warning, title, text, QMessageBox::Ok, this);
    box->setObjectName(QStringLiteral("audioWarningBox"));
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->open();
}

/* 设备回包「刷新」：固件只有音量支持主动读取 (FB-325) */
void AudioPanel::queryDeviceState()
{
    sendFrame(kVolGetCmd, QByteArray());
}

/* 「进入」：先确认串口可独占，再交给控制器 (FB-303/341) */
void AudioPanel::enterRecording()
{
    /* 业务条件：串口没连时按源码文案提示，不启动任何流程 */
    if (m_bus == nullptr || !m_bus->isOpen())
    {
        showWarning(QStringLiteral("进入录音"), QStringLiteral("请先在监视页连接 ESP32 串口"));
        return;
    }
    m_recorder->enter();
}

/* 「开始」：把当前模式号交给控制器 (FB-304) */
void AudioPanel::startRecording()
{
    m_recorder->startRecording(m_mode2Button->isChecked() ? 2 : 1);
}

/* 「停止」：停止录音并等最终结论 (FB-305) */
void AudioPanel::stopRecording()
{
    m_recorder->stopRecording();
}

/* 「退出」：有序退出录音/播放/WS/设备服务 (FB-306) */
void AudioPanel::exitRecording()
{
    m_recorder->exitSession();
}

/* 「选择单声道 WAV」：选到文件才交给控制器 (FB-308) */
void AudioPanel::chooseWav()
{
    const QString path = QFileDialog::getOpenFileName(this, QStringLiteral("选择 PCM WAV"),
                                                     QString(),
                                                     QStringLiteral("WAV 音频 (*.wav)"));
    /* 业务条件：用户取消选择时什么都不做 */
    if (!path.isEmpty())
    {
        m_recorder->selectWav(path);
    }
}

/* 「播放」：按循环开关启动 (FB-311) */
void AudioPanel::playWav()
{
    m_recorder->play(m_playLoop);
}

/* 播放行「停止」：停止设备播放并释放 HTTP (FB-312) */
void AudioPanel::stopPlayback()
{
    m_recorder->stopPlayback();
}

/* 把控制器事件接到只读文字与状态标签上 */
void AudioPanel::wireRecorder()
{
    AudioRecordController::Callbacks callbacks;
    callbacks.wifi = [this](const QString &text, const QString &ip)
    {
        m_recordWifiLabel->setText(text);
        m_recordIpLabel->setText(ip);
    };
    callbacks.connection = [this](const QString &text) { setValueText(m_connValue, text); };
    callbacks.record = [this](bool active, bool complete, bool hasComplete)
    {
        QString text = active ? QStringLiteral("正在录音") : QStringLiteral("已停止");
        /* 业务条件：收到完整性结论后才追加后缀 (FB-333) */
        if (hasComplete)
        {
            text += complete ? QStringLiteral("（完整）") : QStringLiteral("（存在缺失）");
        }
        m_recordStateLabel->setText(text);
        /* 业务条件：录音进行中禁用模式单选，停止后恢复 (FB-302/333) */
        m_mode1Button->setEnabled(!active);
        m_mode2Button->setEnabled(!active);
    };
    callbacks.fileOpened = [this](const QString &path)
    { setValueText(m_fileValue, QFileInfo(path).fileName()); };
    callbacks.fileClosed = [this](const QString &path, const QString &reason, bool complete)
    {
        Q_UNUSED(reason)
        setValueText(m_fileValue, QStringLiteral("%1 · %2")
                                      .arg(QFileInfo(path).fileName(),
                                           complete ? QStringLiteral("完整")
                                                    : QStringLiteral("不完整")));
    };
    callbacks.metrics = [this](const RecordMetrics &metrics)
    { setValueText(m_metricsValue, metricsText(metrics)); };
    callbacks.state = [this](const QJsonObject &state, const QJsonObject &response)
    { showDeviceState(state, response); };
    callbacks.playFile = [this](const QString &path, const QJsonObject &info)
    {
        QString text = QStringLiteral("%1 · %2s · %3kHz")
                           .arg(QFileInfo(path).fileName(),
                                QString::number(info.value(QStringLiteral("seconds")).toDouble(), 'f', 1),
                                QString::number(info.value(QStringLiteral("sample_rate")).toDouble()
                                                    / 1000.0, 'g'));
        /* 业务条件：发生重采样时追加目标采样率 (FB-309) */
        if (info.contains(QStringLiteral("converted_rate")))
        {
            text += QStringLiteral("→%1kHz").arg(
                QString::number(info.value(QStringLiteral("converted_rate")).toDouble() / 1000.0, 'g'));
        }
        m_playFileLabel->setText(text);
    };
    callbacks.play = [this](bool active, bool loop)
    {
        QString text = QStringLiteral("已停止");
        /* 业务条件：活动时按循环标志区分「循环播放」与「正在播放」(FB-337) */
        if (active)
        {
            text = loop ? QStringLiteral("循环播放") : QStringLiteral("正在播放");
        }
        setValueText(m_playValue, text);
    };
    callbacks.http = [this](const QString &text)
    { setValueText(m_playValue, QStringLiteral("HTTP ") + text); };
    callbacks.error = [this](const QString &message)
    { setValueText(m_deviceValue, QStringLiteral("错误：") + message); };
    m_recorder->setCallbacks(callbacks);
}

/* 把一个控件子树都装上滚轮转发 (FB-290) */
void AudioPanel::installWheelForwarding(QWidget *root)
{
    root->installEventFilter(this);
    const QList<QWidget *> children = root->findChildren<QWidget *>();
    for (QWidget *child : children)
    {
        child->installEventFilter(this);
    }
}

/* 只读文本赋值：内容没变就不动，保留用户选区 (FB-326) */
void AudioPanel::setValueText(QPlainTextEdit *edit, const QString &text)
{
    if (edit == nullptr || edit->toPlainText() == text)
    {
        return;
    }
    edit->setPlainText(text);
}

/* 采集行文本：帧/秒/速率/序号，再一行缺失与设备错误，最后两声道电平 (FB-335) */
QString AudioPanel::metricsText(const RecordMetrics &metrics) const
{
    const QString sequence = metrics.sequence >= 0 ? QString::number(metrics.sequence)
                                                   : QStringLiteral("--");
    const QString lineOne = QStringLiteral("帧 %1 · %2s · %3KB/s · 序号 %4")
                                .arg(metrics.frames)
                                .arg(QString::number(metrics.seconds, 'f', 2))
                                .arg(QString::number(metrics.rate / 1024.0, 'f', 1))
                                .arg(sequence);
    const QString lineTwo = QStringLiteral("缺失 %1 · 不完整 %2 · 设备队列丢帧 %3 · WS错误 %4")
                                .arg(metrics.gaps)
                                .arg(metrics.incomplete)
                                .arg(metrics.queueDrops)
                                .arg(metrics.wsErrors);
    const QString lineThree =
        QStringLiteral("CH1 peak/rms %1/%2 clip %3 · CH2 peak/rms %4/%5 clip %6")
            .arg(metrics.peaks[0])
            .arg(QString::number(metrics.rms[0], 'f', 1))
            .arg(metrics.clips[0])
            .arg(metrics.peaks[1])
            .arg(QString::number(metrics.rms[1], 'f', 1))
            .arg(metrics.clips[1]);
    return lineOne + QLatin1Char('\n') + lineTwo + QLatin1Char('\n') + lineThree;
}

/* 设备状态：紧 JSON 写「设备」行，成功的 RPC 再映射状态文字 (FB-336) */
void AudioPanel::showDeviceState(const QJsonObject &state, const QJsonObject &response)
{
    setValueText(m_deviceValue,
                 QString::fromUtf8(QJsonDocument(state).toJson(QJsonDocument::Compact)));
    /* 业务条件：只有明确成功且命令在映射表内时才改状态文字，失败只更新 JSON */
    if (!response.value(QStringLiteral("ok")).toBool())
    {
        return;
    }
    const QString label =
        kRecordCommandLabels.value(response.value(QStringLiteral("command")).toString());
    if (!label.isEmpty())
    {
        m_recordStateLabel->setText(label);
    }
}
}
