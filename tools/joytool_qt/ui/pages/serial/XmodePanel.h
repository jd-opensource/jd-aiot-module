#pragma once

#include <QString>
#include <QVector>
#include <QPair>
#include <QWidget>

#include "transport/xmodem.h"

class QComboBox;
class QFile;
class QGridLayout;
class QHBoxLayout;
class QLabel;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QTimer;
class QVBoxLayout;

namespace transport
{
class BytePort;
}

namespace pages
{
/*
 * MCU 升级页（XMODE）：第二路独立串口 + XMODEM-CRC 接收 + 六个接收故障注入按钮 + 进度与四色日志。
 * 职责：自己开第二路串口（不接监视页那条总线），用 core/transport/XmodemReceiver 跑接收状态机，
 *       收到的数据自己写盘到 logs\mcu_fw_<时间戳>.bin。
 * 功能依据：serial_page.py:4046-4745（_build_mcu_page 到 _crc16_xmodem）。
 * 线程：全部在界面线程；接收状态机由 20ms 定时器驱动 poll，不另起线程。
 * 数据流向（箭头向右表示调用/数据方向）：
 *   打开串口 ─► startReceiving ─► XmodemReceiver::start ─► onTick ─► poll
 *   poll ─► 里程碑/日志/存包/收尾 ─► appendReceiveLog / onPacketStored / finishReceiving
 *   六个故障按钮 ─► 改 XmodemFaults ─► setFaults ─► 状态机在对应环节注入
 * 基线：FB-171..FB-203。
 */
class XmodePanel : public QWidget
{
    Q_OBJECT

public:
    /* 构造 MCU 升级页。参数说明：parent 是父控件，交给 Qt 管理生命周期。 */
    explicit XmodePanel(QWidget *parent = nullptr);
    ~XmodePanel() override;

    /* 往接收日志追加一行：带 [HH:MM:SS] 前缀，按等级染 ok/warn/err/mon 四色。 */
    void appendReceiveLog(transport::XmodemLogLevel level, const QString &text);
    /* 单测注入第二路串口；不接管所有权，不调用时用内部真实 QSerialPortPort。 */
    void setBytePort(transport::BytePort *port);
    /* 单测改输出目录；空串表示程序目录下的 logs。 */
    void setLogsDir(const QString &dir);
    /* 本轮输出文件路径；还没开始接收时为空串。 */
    QString outputFilePath() const;

private:
    /* 造接收状态机并把发字节/取回包/取时间三个回调接到本页。 */
    void initReceiver();
    /* 造上半卡片：第二路串口的端口/波特率/开关按钮与端口状态标签。 */
    QWidget *buildSerialCard();
    /* 造上半卡片的标题行（标题 + 端口状态标签）。参数说明：card 承载它的卡片。返回：横向布局。 */
    QHBoxLayout *buildSerialHead(QWidget *card);
    /* 造端口/波特率/开关按钮行。参数说明：card 承载它的卡片。返回：横向布局。 */
    QHBoxLayout *buildPortRow(QWidget *card);
    /* 造「异常模拟」标题与两行六个按钮。参数说明：cardLayout 是上半卡片的纵向布局。 */
    void buildFaultButtons(QVBoxLayout *cardLayout);
    /* 造下半卡片：日志标题行、进度条与状态行、四色日志框。 */
    QWidget *buildReceiveCard();
    /* 把接收状态机的五条信号接到界面。 */
    void wireReceiver();
    /* 把第二路串口的读失败信号接到界面（换注入端口后重新接）。 */
    void wirePort();
    /* 重新枚举本机串口并尽量保持当前选择。 */
    void refreshPorts();
    /* 「打开串口」一键切换：已开则关，未开则开。 */
    void togglePort();
    /* 打开第二路串口，成功后自动进入接收。 */
    void openPort();
    /* 关闭第二路串口；正在接收时先按中止收尾。 */
    void closePort();
    /* 「停止接收」按钮：串口开着就等价于停接收加关串口。 */
    void stopReceiving();
    /* 在程序目录下建 logs 并交给资源管理器打开。 */
    void openLogsDirectory();
    /* 建 logs 目录并创建本轮输出文件。返回：true 表示文件已可写。 */
    bool openOutputFile();
    /* 创建本轮输出文件并启动接收状态机。 */
    void startReceiving();
    /* 一轮结束：更新进度与状态行、复位按钮，按成败写日志。参数说明：ok 为 true 表示正常收完。 */
    void finishReceiving(bool ok);
    /* 每 20ms 推进状态机并刷新进度。 */
    void onTick();
    /* 按状态机计数刷新状态行与进度条。 */
    void refreshProgress();
    /* 收下一包就写进输出文件。参数说明：packetId 包序号，chunk 已按固件大小截断的数据。 */
    void onPacketStored(quint8 packetId, const QByteArray &chunk);
    /* 第二路串口读失败：记日志并按中止收尾。参数说明：reason 是掉线原因。 */
    void onPortReadFailed(const QString &reason);
    /* 关闭输出文件。 */
    void closeOutputFile();
    /* 六个故障开关复位，两个可恢复按钮的文字还原。 */
    void resetFaults();
    /* 启用/禁用六个故障按钮。参数说明：enabled 为假表示灰掉。 */
    void setFaultButtonsEnabled(bool enabled);
    /* 把当前故障开关推给接收状态机。 */
    void pushFaults();
    /* 故障注入按钮：CAN 中止（发双 CAN 并退出）。 */
    void onFaultCanAbort();
    /* 故障注入按钮：丢 ACK 至超时（再点恢复）。 */
    void onFaultDropAck();
    /* 故障注入按钮：MCU 重启 / PID 干扰。 */
    void onFaultPidReboot();
    /* 故障注入按钮：EOT 首次 NACK。 */
    void onFaultEotNackOnce();
    /* 故障注入按钮：EOT 不 ACK（再点恢复）。 */
    void onFaultEotNoAck();
    /* 故障注入按钮：下一包 NACK。 */
    void onFaultNackNext();
    /* 刷新打开按钮文字与端口状态标签。参数说明：open 是否已打开，port 端口名，baudRate 波特率。 */
    void updatePortControls(bool open, const QString &port, int baudRate);
    /* 换配色后重刷端口状态色并按历史记录重放接收日志（t17）。 */
    void applyTheme();
    /* 按 m_logRecords 用当前配色重建接收日志 HTML，历史行也跟着变。 */
    void rebuildReceiveLog();
    /* 写状态行。参数说明：text 状态文本。 */
    void setStatusText(const QString &text);
    /* 把一段字节写到第二路串口；写不了就记「发送失败」。参数说明：bytes 待发字节。 */
    void sendToPort(const QByteArray &bytes);
    /* 从第二路串口取当前可读字节，一次不超过 core 规定上限。返回：取到的字节。 */
    QByteArray takeFromPort();

    transport::BytePort *m_port = nullptr;               /* 第二路串口，不接管所有权 */
    transport::BytePort *m_ownPort = nullptr;            /* 内部真实串口，注入假端口后闲置 */
    transport::XmodemReceiver *m_receiver = nullptr;     /* 接收状态机 */
    QComboBox *m_portBox = nullptr;                      /* 第二路端口下拉，只读 */
    QComboBox *m_baudBox = nullptr;                      /* 第二路波特率下拉，可手输 */
    QLabel *m_portStateLabel = nullptr;                  /* 「未打开 / 已打开 COMx @ 115200」 */
    QLabel *m_statusLabel = nullptr;                     /* 进度行右侧的状态文案 */
    QPushButton *m_openButton = nullptr;                 /* 「打开串口 / 关闭串口」 */
    QPushButton *m_stopButton = nullptr;                 /* 「停止接收」，接收中才可用 */
    QProgressBar *m_progressBar = nullptr;               /* 0..100 接收进度 */
    QPlainTextEdit *m_logView = nullptr;                 /* 四色接收日志，最多 1500 行 */
    QVector<QPushButton *> m_faultButtons;               /* 六个故障注入按钮，按钮顺序见 pushFaults 表 */
    QFile *m_fwFile = nullptr;                           /* 本轮输出文件 mcu_fw_<时间戳>.bin */
    QTimer *m_tickTimer = nullptr;                       /* 状态机推进与进度刷新节拍 */
    transport::XmodemFaults m_faults;                    /* 界面这一侧的六个故障开关 */
    QString m_logsDir;                                   /* 日志与固件输出目录 */
    QString m_filePath;                                  /* 本轮输出文件绝对路径 */
    bool m_running = false;                              /* 是否正在接收（一轮） */
    /* 接收日志历史：换配色时按它重放，否则已追加行的颜色烧在 HTML 里不会变 (t17)。 */
    QVector<QPair<transport::XmodemLogLevel, QString>> m_logRecords;
    bool m_portOpen = false;                             /* 第二路串口是否已打开，换配色时重刷状态色用 */
    QString m_portName;                                  /* 当前端口名，换配色时重刷状态文案用 */
    int m_portBaudRate = 0;                              /* 当前波特率，换配色时重刷状态文案用 */
};
}
