#pragma once

#include <QElapsedTimer>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>

#include <functional>

#include "model/pcm.h"
#include "model/wav.h"
#include "pages/serial/AudioPanel.h"

class QTimer;

namespace transport
{
class WsTransport;
}

namespace pages
{
class PlaybackHttpServer;
class SerialBus;

/* 录音/播放控制器：设备服务开关、WS RPC、PCM 落盘、临时 HTTP 与全部录音统计的唯一所有者（audio_record_controller.py 全文）。 */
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
        std::function<void()> idle;                                          /* 动作与回包都清了 */
    };

    explicit AudioRecordController(SerialBus *bus, QObject *parent = nullptr);
    ~AudioRecordController() override;

    void setCallbacks(const Callbacks &callbacks);
    void setWsTransport(transport::WsTransport *transport);
    void setAppDir(const QString &dir);

    bool isConnected() const;
    /* 是否还在过渡期（进入/开始/停止/退出/建链/等回包）；对应源码的 _record_busy。
       参数说明：无。返回：true 表示还有录音动作没走完，手动 AT 与循环发送要让开。 */
    bool isBusy() const;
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
}
