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
#include <QVariant>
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

#include "pages/serial/AudioCurveCanvas.h"
#include "pages/serial/AudioRecordController.h"
#include "pages/serial/AudioPanelCards.h"

/*
 * 音频页模块：控制区五卡 + 曲线预览 + 设备回包只读区 + 录音/播放控制器。
 * 职责：控件与组包下发、把设备回包映射成只读文字、跑通局域网录音与 WAV 播放的完整流程。
 * 文件内职责：本文件只放音频页面板；画布、播放 HTTP 服务、录音控制器分别拆在同目录的
 *             AudioCurveCanvas、AudioPlaybackServer、AudioRecordController 三个翻译单元里。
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

constexpr int kWheelUnitsPerNotch = 3;         /* 滚轮一格滚 3 个单位 (FB-290) */
constexpr int kWheelPixelsPerUnit = 20;        /* 一个单位 20 像素 */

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
} // namespace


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
        connect(m_bus, &SerialBus::disconnected, this, [this]()
        {
            m_recorder->handleDeviceDisconnect();
            notifyRecordingRunning();
        });
    }
    refreshSensitivityActual();
    refreshCurveCanvas();
    /* 换配色后重刷本页内联样式并让曲线画布重画 (t29 审计 22 处构造期取色) */
    connect(widgets::theme::Theme::instance(), &widgets::theme::Theme::changed, this,
            [this]() { refreshThemeStyles(); });
    refreshThemeStyles();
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

/* 换配色后重刷打过角色的内联样式，并让曲线画布按新 token 重画 (t29)。参数：无。返回：无。 */
void AudioPanel::refreshThemeStyles()
{
    const QList<QWidget *> widgets = findChildren<QWidget *>();
    for (QWidget *widget : widgets)
    {
        const QVariant role = widget->property(kAudioThemeRole);
        /* 业务条件：没打角色属性的控件由全局 QSS 管，这里跳过 */
        if (role.isValid())
        {
            widget->setStyleSheet(audioRoleStyleSheet(role.toString()));
        }
    }
    if (m_curveCanvas != nullptr)
    {
        m_curveCanvas->update();
    }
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
    notifyRecordingRunning();
}

/* 「开始」：把当前模式号交给控制器 (FB-304) */
void AudioPanel::startRecording()
{
    m_recorder->startRecording(m_mode2Button->isChecked() ? 2 : 1);
    notifyRecordingRunning();
}

/* 「停止」：停止录音并等最终结论 (FB-305) */
void AudioPanel::stopRecording()
{
    m_recorder->stopRecording();
    notifyRecordingRunning();
}

/* 「退出」：有序退出录音/播放/WS/设备服务 (FB-306) */
void AudioPanel::exitRecording()
{
    m_recorder->exitSession();
    notifyRecordingRunning();
}

/* 报一次录音占用状态：真值取控制器——已连上或还在过渡期（进入/建链/退出）都算占着 (FB-131) */
void AudioPanel::notifyRecordingRunning()
{
    emit recordingRunningChanged(m_recorder->isConnected() || m_recorder->isBusy());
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
    /* 连接态一变就报占用状态：建链中/已连接/退出后的「已断开」/掉线都走这里 (FB-131)。 */
    callbacks.connection = [this](const QString &text)
    {
        setValueText(m_connValue, text);
        notifyRecordingRunning();
    };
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
        notifyRecordingRunning();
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
    /* 控制器彻底空闲时再报一次：退出/停止的最后一个回包收尾后，界面要能恢复发送 (FB-131)。 */
    callbacks.idle = [this]() { notifyRecordingRunning(); };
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
