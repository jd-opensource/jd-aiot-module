#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QWidget>

#include "transport/serial_session.h"

class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QRadioButton;
class QSlider;
class QSplitter;

namespace widgets
{
class ScrollFrame;
}

namespace transport
{
class WsTransport;
}

namespace pages
{
class AudioRecordController;
class CurveCanvas;
class SerialBus;

/*
 * 音频页：音量/增益/灵敏度/音量曲线控制、曲线预览、设备回包只读区、局域网录音与 WAV 播放。
 * 职责：把四类 AT 下发（0x0401/0x0402/0x0204/0x041E）组包发出、把回包映射到只读状态、
 *       把控件的值换算成设备要的参数；录音/播放/WS/HTTP 全部委托 AudioRecordController。
 * 线程：全部在界面线程；AT 经 SerialBus 交给串口工作线程，WS 与 HTTP 都是 Qt 异步信号。
 * 数据流向（箭头向右表示调用/数据方向）：
 *   滑条/按钮 ─► 组包 ─► SerialBus::writeAt ─► 串口
 *   串口 ─► atFrameReceived ─► handleAtFrame ─► 只读状态文本
 *   录音卡按钮 ─► AudioRecordController ─► WS/HTTP/PCM ─► WAV 文件与指标回调 ─► 只读状态文本
 * 功能依据：serial_page.py:730-2120、audio_record_controller.py 全文；基线 FB-290..FB-374。
 */
class AudioPanel : public QWidget
{
    Q_OBJECT

public:
    /* 设备回包后展示的录音指标快照：字段与 events 里的 metrics 事件一一对应。
       数字说明：sequence 为 -1 表示设备还没上报序号（界面显示 --）。 */
    struct RecordMetrics
    {
        int frames = 0;                 /* 已落盘帧数 */
        qint64 pcmBytes = 0;            /* 已落盘 PCM 字节数 */
        double seconds = 0.0;           /* 录音秒数 */
        double rate = 0.0;              /* 平均字节速率 */
        int sequence = -1;              /* 设备最近一帧序号，-1 表示未知 */
        int gaps = 0;                   /* 设备上报的序号缺失 */
        int incomplete = 0;             /* 不完整包数 */
        qint64 httpBytes = 0;           /* 设备已下载的 HTTP 字节数 */
        int peaks[2] = {0, 0};          /* 两声道峰值 */
        double rms[2] = {0.0, 0.0};     /* 两声道均方根 */
        int clips[2] = {0, 0};          /* 两声道削波样本数 */
        int queueDrops = 0;             /* 设备队列丢帧 */
        int wsErrors = 0;               /* 设备 WS 发送错误数 */
        bool complete = false;          /* 本轮完整性结论 */
    };

    /* 构造音频页。参数说明：bus 是串口总线（不接管所有权），parent 是父控件。 */
    explicit AudioPanel(SerialBus *bus, QWidget *parent = nullptr);
    /* 析构：停掉录音/播放/HTTP，不让临时文件与监听端口比窗口活得久。 */
    ~AudioPanel() override;

    /* 单测用：换掉设备 WS 实现，默认用 QWebSocketTransport。不接管所有权，
       调用方要保证它活得比本面板久。 */
    void setWsTransport(transport::WsTransport *transport);
    /* 单测用：改录音文件目录（默认程序数据目录），避免测试往 exe 目录写文件。 */
    void setAppDir(const QString &dir);
    /* 当前待下发曲线按固件规则换算出的 101 个档位 dB 值；类型 0 或参数非法时为空表。 */
    QList<double> curveDbPoints() const;

public slots:
    /* 收一整帧 AT 回包并按命令字更新只读状态（0x8401/0x8204/0x841E）。 */
    void handleAtFrame(const protocol::AtFrame &frame);

signals:
    /* 录音控制是否占着串口。参数说明：running 为真表示录音会话在跑（真值取控制器的连接状态）。
       宿主据此挡下手动 AT：录音会抢同命令字的回包 (serial_page.py:3897-3899)。 */
    void recordingRunningChanged(bool running);

protected:
    /* 控制区滚轮转发：指针停在滑条/按钮上也滚控制区，事件到此为止。 */
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    /* 曲线参数的解析结果：type 是协议类型号，hundredths 是 dB×100，error 非空表示参数非法。 */
    struct CurveChoice
    {
        int type = 0;                /* 0 默认 / 1 对数 / 2 自定义 */
        QList<int> hundredths;       /* dB×100 参数 */
        QString error;               /* 参数非法原因，空串表示可用 */
    };

    /* 造上半区：可滚动的五张卡片。返回：滚动容器。 */
    QWidget *buildControlArea();
    /* 造音量卡 (serial_page.py:905-928)。返回：装好的卡片。 */
    QWidget *buildVolumeCard(QWidget *parent);
    /* 造 MIC/AEC 增益卡 (serial_page.py:930-940)。返回：装好的卡片。 */
    QWidget *buildGainCard(QWidget *parent);
    /* 造唤醒/命令词灵敏度卡 (serial_page.py:955-1006)。返回：装好的卡片。 */
    QWidget *buildSensitivityCard(QWidget *parent);
    /* 造局域网录音/WAV 播放卡 (serial_page.py:1090-1193)。返回：装好的卡片。 */
    QWidget *buildRecordCard(QWidget *parent);
    /* 造录音模式行：两个模式单选。返回：模式行控件。 */
    QWidget *buildRecordModeRow(QWidget *parent);
    /* 造录音动作行：进入/开始/停止/退出 + 状态文字。返回：动作行控件。 */
    QWidget *buildRecordActionRow(QWidget *parent);
    /* 造播放行：选 WAV、文件信息、循环、播放/停止。返回：播放行控件。 */
    QWidget *buildPlayRow(QWidget *parent);
    /* 造音量曲线参数卡 (serial_page.py:1225-1367)。返回：装好的卡片。 */
    QWidget *buildCurveCard(QWidget *parent);
    /* 造默认曲线说明区。返回：参数区控件。 */
    QWidget *buildCurveDefaultBox(QWidget *parent);
    /* 造对数曲线参数区（最大dB/最小dB/系数K）。返回：参数区控件。 */
    QWidget *buildCurveLogBox(QWidget *parent);
    /* 造自定义曲线参数区（11 个采样点）。返回：参数区控件。 */
    QWidget *buildCurveCustomBox(QWidget *parent);
    /* 造一个「参数名 + 输入框」单元格。参数说明：name 参数名，nameWidth 名称字符宽。返回：单元格。 */
    QWidget *buildCurveParamCell(QWidget *parent, const QString &name, int nameWidth);
    /* 造下半区：左曲线预览、右设备回包。返回：左右分栏控件。 */
    QWidget *buildDisplayArea();
    /* 造曲线预览卡 (serial_page.py:796-816)。返回：装好的卡片。 */
    QWidget *buildCurvePreviewCard(QWidget *parent);
    /* 造设备回包卡 (serial_page.py:1447-1519)。返回：装好的卡片。 */
    QWidget *buildReplyCard(QWidget *parent);
    /* 造一行「名称 + 数值 + 滑条」。参数说明：name 名称，valueWidth 数值位数，
       slider 接收造好的滑条。返回：造好的滑条。 */
    QSlider *buildSliderRow(QWidget *parent, const QString &name, int valueWidth, int minimum,
                            int maximum, int value, QLabel **valueLabel);
    /* 造一行「名称 + 只读单行状态」。参数说明：nameWidth 名称字符宽，objectName 值控件名，
       valueOut 回传值控件。返回：整行控件。 */
    QWidget *buildStatusRow(QWidget *parent, const QString &name, int nameWidth,
                            const QString &objectName, QLabel **valueOut);
    /* 把一项只读指标接到行里。参数说明：name 指标名，value 值控件。返回：无。 */
    void appendMetricRows(QWidget *parent, const QString &name, QPlainTextEdit *value);
    /* 造只读状态文本 (serial_page.py:1406-1445)。参数说明：lines 显示行数。返回：控件。 */
    QPlainTextEdit *buildReadonlyValue(QWidget *parent, const QString &name, int lines);
    /* 联动曲线卡：切换类型只显示对应参数区并把状态置回待下发 (FB-315)。返回：无。 */
    void showCurveParams();
    /* 按当前参数重画预览图；参数非法时在画布中央写原因 (FB-320/322)。返回：无。 */
    void refreshCurveCanvas();
    /* 发一帧 AT 并记失败日志；未连接时记「!! 未连接, 无法发送」(FB-340)。返回：发出去了为真。 */
    bool sendFrame(quint16 commandId, const QByteArray &payload);
    /* 按当前两路偏移刷新实际阈值说明行 (FB-297)。返回：无。 */
    void refreshSensitivityActual();
    /* 解析曲线输入为类型与 dB×100 参数 (serial_page.py:1569-1614)。返回：解析结果。 */
    CurveChoice parseCurve() const;
    /* 组 0x0204 负载：两个浮点增益 + RMS 默认 + 曲线类型与参数 (serial_page.py:1526-1550)。返回：负载。 */
    QByteArray voiceParamPayload(const CurveChoice &choice) const;
    /* 下发当前音量 (0x0402，负载一字节)。返回：无。 */
    void applyVolume();
    /* 下发增益与当前曲线选择 (0x0204)；曲线参数非法时弹窗并放弃 (FB-323)。返回：无。 */
    void applyGain();
    /* 下发两路灵敏度偏移 (0x041E)；越界弹窗并放弃 (FB-298/299)。返回：无。 */
    void applySensitivity();
    /* 曲线卡「下发曲线」：校验后复用增益下发入口 (FB-323)。返回：无。 */
    void applyCurve();
    /* 弹一条警告框 (标题 + 正文)。参数说明：title 标题，text 正文。返回：无。 */
    void showWarning(const QString &title, const QString &text);
    /* 设备回包区「刷新」：主动查询音量 (FB-325)。返回：无。 */
    void queryDeviceState();
    /* 录音卡四个按钮的入口：串口独占检查后交给控制器 (FB-303/341)。返回：无。 */
    void enterRecording();
    /* 「开始」：按当前模式号启动录音 (FB-304)。返回：无。 */
    void startRecording();
    /* 「停止」：停止录音并等最终结论 (FB-305)。返回：无。 */
    void stopRecording();
    /* 「退出」：按录音→播放→WS→设备服务顺序退出 (FB-306)。返回：无。 */
    void exitRecording();
    /* 「选择单声道 WAV」：选文件后交给控制器校验/转换 (FB-308)。返回：无。 */
    void chooseWav();
    /* 「播放」：按循环开关启动播放 (FB-311)。返回：无。 */
    void playWav();
    /* 播放行「停止」：停止设备播放并释放 HTTP (FB-312)。返回：无。 */
    void stopPlayback();
    /* 把控制器回调接到界面控件上。返回：无。 */
    void wireRecorder();
    /* 按控制器当前是否连着设备报一次录音占用状态；值直接取控制器，不另存 bool。返回：无。 */
    void notifyRecordingRunning();
    /* 把一个控件及其子控件都装上滚轮转发 (FB-290)。参数说明：root 子树根。返回：无。 */
    void installWheelForwarding(QWidget *root);
    /* 只读文本赋值：内容没变就不动，保留用户的选区 (FB-326)。返回：无。 */
    void setValueText(QPlainTextEdit *edit, const QString &text);
    /* 把指标快照格式化成「采集」行三行文本 (FB-335)。参数说明：metrics 指标。返回：文本。 */
    QString metricsText(const RecordMetrics &metrics) const;
    /* 设备状态事件：紧 JSON 写「设备」行，成功的 RPC 再映射状态文字 (FB-336)。返回：无。 */
    void showDeviceState(const QJsonObject &state, const QJsonObject &response);
    /* 换配色后重刷打过角色的内联样式，并让曲线画布按新 token 重画。返回：无。 */
    void refreshThemeStyles();

    SerialBus *m_bus = nullptr;                  /* 串口总线，不接管所有权 */
    AudioRecordController *m_recorder = nullptr; /* 录音/播放/WS/HTTP 状态所有者 */
    widgets::ScrollFrame *m_audioScroll = nullptr; /* 控制区滚动容器 */
    QSplitter *m_bodySplitter = nullptr;         /* 上下分栏 */
    QSplitter *m_displaySplitter = nullptr;      /* 下半区左右分栏 */
    CurveCanvas *m_curveCanvas = nullptr;        /* 曲线预览画布 */

    QSlider *m_volumeSlider = nullptr;           /* 音量滑条 0~100 */
    QLabel *m_volumeValueLabel = nullptr;        /* 音量大号数值 */
    int m_volume = 50;                           /* 当前音量，松手才下发 */

    QSlider *m_micSlider = nullptr;              /* MIC 增益滑条 0~19 */
    QSlider *m_aecSlider = nullptr;              /* AEC 增益滑条 0~19 */
    QLabel *m_micValueLabel = nullptr;           /* MIC 增益数值 */
    QLabel *m_aecValueLabel = nullptr;           /* AEC 增益数值 */
    int m_mic = 4;                               /* MIC 增益档位，初值 4 */
    int m_aec = 4;                               /* AEC 增益档位，初值 4 */

    QSlider *m_sensWakeupSlider = nullptr;       /* 唤醒词偏移滑条，单位 0.1，范围 ±100 */
    QSlider *m_sensCmdSlider = nullptr;          /* 命令词偏移滑条，单位 0.1，范围 ±100 */
    QLabel *m_sensWakeupLabel = nullptr;         /* 唤醒词偏移数值 */
    QLabel *m_sensCmdLabel = nullptr;            /* 命令词偏移数值 */
    QLabel *m_sensStateLabel = nullptr;          /* 灵敏度下发状态 */
    QLabel *m_sensActualLabel = nullptr;         /* 实际阈值说明行 */
    QPushButton *m_sensApplyButton = nullptr;    /* 灵敏度「下发」 */
    double m_sensWakeup = 0.0;                   /* 唤醒词偏移，初值 0.0 */
    double m_sensCmd = 0.0;                      /* 命令词偏移，初值 0.0 */

    QComboBox *m_curveTypeCombo = nullptr;       /* 曲线类型下拉，只读三选一 */
    QLabel *m_curveStateLabel = nullptr;         /* 曲线下发状态 */
    QWidget *m_curveDefaultBox = nullptr;        /* 默认曲线说明区 */
    QWidget *m_curveLogBox = nullptr;            /* 对数曲线参数区 */
    QWidget *m_curveCustomBox = nullptr;         /* 自定义曲线参数区 */
    QLineEdit *m_curveLogMaxEdit = nullptr;      /* 对数曲线最大 dB */
    QLineEdit *m_curveLogMinEdit = nullptr;      /* 对数曲线最小 dB */
    QLineEdit *m_curveLogKEdit = nullptr;        /* 对数曲线系数 K */
    QList<QLineEdit *> m_curveCustomEdits;       /* 自定义曲线 11 个采样点，dB×100 输入 */

    QLabel *m_recordWifiLabel = nullptr;         /* 固定测试热点连接状态 */
    QLabel *m_recordIpLabel = nullptr;           /* 设备当前 IPv4 */
    QRadioButton *m_mode1Button = nullptr;       /* 录音模式1 MIC_RAW + AEC_REF */
    QRadioButton *m_mode2Button = nullptr;       /* 录音模式2 MIC_RAW + AEC_OUT */
    QLabel *m_recordStateLabel = nullptr;        /* 录音生命周期状态 */
    QLabel *m_playFileLabel = nullptr;           /* 已选 WAV 信息行 */
    QPushButton *m_recordEnterButton = nullptr;  /* 「进入」 */
    QPushButton *m_recordStartButton = nullptr;  /* 「开始」 */
    QPushButton *m_recordStopButton = nullptr;   /* 「停止」 */
    QPushButton *m_recordExitButton = nullptr;   /* 「退出」 */
    bool m_playLoop = false;                     /* 本次播放是否循环，初值关 */

    QLabel *m_stVolumeLabel = nullptr;           /* 设备回包「音量」值 */
    QLabel *m_stMicLabel = nullptr;              /* 设备回包「MIC 增益」值 */
    QLabel *m_stAecLabel = nullptr;              /* 设备回包「AEC 增益」值 */
    QPlainTextEdit *m_connValue = nullptr;       /* 录音指标「连接」 */
    QPlainTextEdit *m_fileValue = nullptr;       /* 录音指标「文件」 */
    QPlainTextEdit *m_metricsValue = nullptr;    /* 录音指标「采集」 */
    QPlainTextEdit *m_playValue = nullptr;       /* 录音指标「播放」 */
    QPlainTextEdit *m_deviceValue = nullptr;     /* 录音指标「设备」 */
};
}
