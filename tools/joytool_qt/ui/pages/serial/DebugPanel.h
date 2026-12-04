#pragma once

#include <QHash>
#include <QProcess>
#include <QString>
#include <QWidget>

#include "model/command_table.h"
#include "pages/serial/SendPanel.h"
#include "protocol/at.h"

class CommandTable;
class QLineEdit;
class QPushButton;
class QTimer;
namespace pages
{
class CommandTablePanel;
class ConnectionBar;
class LogView;
class SendPanel;
class SerialBus;

/*
 * 监视页：日志卡片（内嵌 LogView）+ 发送面板 + 命令表 + 设备卡片（连接条、工程目录、编译/烧录、日志文件）。
 * 职责：把各块拼起来；把日志视图的操作信号落到 LogBuffer；把 AT 回包格式化成 DEV-RX 行；
 *       跑「编译 / 烧录 / 编译+烧录」三个 ESP-IDF 工具任务。
 * 功能依据：serial_page.py:2120-2315（_build_debug_page/_build_device_cards/_build_log_card）、
 *          2763-2784（DEV-RX 行）、2793-2924（收行与过滤）、3011-3060（状态文案）、
 *          3097-3176（编译与烧录按钮）。
 * 线程：全部在界面线程；串口读写由 SerialBus 放到工作线程，编译/烧录由 QProcess 异步跑。
 * 数据流向（箭头向右表示调用/数据方向）：
 *   SerialBus::atFrameReceived ─► formatAtFrameLine ─► SerialBus::log ─► LogBuffer/日志文件
 *   LogView 操作信号 ─► LogBuffer（过滤/搜索/暂停/清空/保存/打开/复制路径）─► LogView::rebuildFromBuffer
 *   工具按钮 ─► QProcess(powershell + idf.py) ─► readAllStandardOutput ─► SerialBus::log
 * 基线：FB-001..FB-016、FB-283..FB-289。
 */
class DebugPanel : public QWidget
{
    Q_OBJECT

public:
    /* 构造监视页。参数说明：bus 是串口总线（不接管所有权），parent 是父控件。 */
    explicit DebugPanel(SerialBus *bus, QWidget *parent = nullptr);
    /* 析构时收掉还在跑的编译/烧录子进程，不让它比窗口活得久。 */
    ~DebugPanel() override;

    /* 发送面板（SerialPage 要把标签栏「停止循环」按钮接到它的 loopRunningChanged 上）。 */
    SendPanel *sendPanel() const;
    /* 发送面板当前是否展开（含尚未显示到屏幕上的展开态）。返回：真为展开。 */
    bool isSendPanelVisible() const;
    /* 展开或收起发送面板；循环发送中拒绝收起并往监视区写提示。
       参数说明：visible 目标状态。返回：真为已切到目标状态，假为被循环发送挡下。 */
    bool setSendPanelVisible(bool visible);
    /* 收下 SerialPage 汇总的活动状态：据此置灰编译/烧录按钮，并把状态落到发送侧读数。 */
    /* 参数说明：activity 当前占用状态。返回：无。 */
    void setPortActivity(PortActivityFlags activity);

signals:
    /* 编译/烧录任务开始或结束：SerialPage 据此更新活动状态。参数说明：running 为真表示刚开始。 */
    void toolRunningChanged(bool running);
    /* 发送面板刚被展开：主窗口据此收掉放不下的导航栏 (FB-480)。参数：无。 */
    void sendPanelShown();

private:
    /* 造设备卡片：连接条 + 工程目录/工具按钮 + 日志文件行。返回：装好的卡片控件。 */
    QWidget *buildDeviceCards();
    /* 造日志卡片：标题行（含发送面板开关）+ 内嵌日志视图。返回：装好的卡片控件。 */
    QWidget *buildLogCard();
    /* 造发送区：发送面板 + 命令表。返回：装好的容器控件。 */
    QWidget *buildSendArea();
    /* 把日志视图的操作信号落到日志缓冲上。返回：无。 */
    void wireLogView();
    /* 把总线的回包与日志文件信号接到界面。返回：无。 */
    void wireBus();
    /* 刷新日志状态栏第一段（连接态文案）。返回：无。 */
    void refreshConnectionStatus();
    /* 刷新日志状态栏第三段（日志文件名与大小）。返回：无。 */
    void refreshLogFileInfo();
    /* 按当前命令表重建「回包命令字 -> 名称 + 解码类型」映射；命令表一改就重建，回包行立刻用新名称。 */
    void rebuildRspSpecs();
    /* 把一帧 AT 回包格式化成 DEV-RX 行。参数说明：frame 整帧回包。返回：日志行文本。 */
    QString formatAtFrameLine(const protocol::AtFrame &frame) const;
    /* 把日志缓冲的命中计数搬到视图标签上。返回：无。 */
    void updateMatchLabel();
    /* 换配色后按新 token 重设设备卡/日志卡的内联 QSS（t17）。返回：无。 */
    void applyTheme();
    /* 刷新日志文件输入框。参数说明：path 新路径，空表示没在记录。返回：无。 */
    void refreshLogFileField(const QString &path);
    /* 复制当前日志文件路径到剪贴板 (serial_page.py:3001-3009)。返回：无。 */
    void copyLogPath();
    /* 选日志文件离线回放 (serial_page.py:2979-2999)。返回：无。 */
    void openLogFiles();
    /* 保存当前日志缓冲到文件。返回：无。 */
    void saveLog();
    /* 选 ESP-IDF 工程目录 (serial_page.py:3087-3091)。返回：无。 */
    void chooseProjectRoot();
    /* 启动一个编译/烧录任务。参数说明：kind 取 build/flash/buildflash。返回：无。 */
    void startTool(const QString &kind);
    /* 取任务用的工程根：输入框留空就用总线里的默认值。返回：绝对路径。 */
    QString toolProjectRoot() const;
    /* 组 PowerShell 命令。参数说明：kind 任务类型，port 烧录端口。返回：整条命令文本。 */
    QString toolCommand(const QString &kind, const QString &port) const;
    /* 起子进程并记首行日志。参数说明：kind 任务类型，port 端口，root 工程根。返回：无。 */
    void launchTool(const QString &kind, const QString &port, const QString &root);
    /* 把子进程输出里凑成整行的部分写进日志。返回：无。 */
    void appendToolChunk();
    /* 子进程结束收尾：补末行、恢复按钮、按需重连串口。 */
    void onToolFinished(int exitCode, QProcess::ExitStatus status);
    /* 置灰/恢复三个工具按钮 (serial_page.py:3167-3170)。参数说明：enabled 为假表示任务进行中。 */
    void setToolButtonsEnabled(bool enabled);
    /* 按活动状态刷新受它控制的控件：工具按钮置灰、连接按钮禁用。 */
    void applyActivityToWidgets();

    SerialBus *m_bus = nullptr;                  /* 串口总线，不接管所有权 */
    CommandTable *m_table = nullptr;             /* 命令表，发送面板与命令表面板共用 */
    ConnectionBar *m_bar = nullptr;              /* 连接控制条 */
    LogView *m_logView = nullptr;                /* 日志视图，直接读总线缓冲 */
    SendPanel *m_sendPanel = nullptr;            /* 发送面板 */
    CommandTablePanel *m_commandPanel = nullptr; /* 命令表面板 */
    QLineEdit *m_projectRootEdit = nullptr;      /* 工程目录输入框，留空用默认工程根 */
    QLineEdit *m_logFileEdit = nullptr;          /* 当前日志文件，只读 */
    QPushButton *m_buildButton = nullptr;        /* 「编译」 */
    QPushButton *m_flashButton = nullptr;        /* 「烧录」 */
    QPushButton *m_buildFlashButton = nullptr;   /* 「编译+烧录」 */
    QWidget *m_sendArea = nullptr;               /* 发送区容器，默认收起 */
    QPushButton *m_sendToggleButton = nullptr;   /* 日志标题栏上的「显示/隐藏发送面板」 */
    QProcess *m_tool = nullptr;                  /* 编译/烧录子进程 */
    QTimer *m_refreshTimer = nullptr;            /* 日志刷新节拍（20ms） */
    QHash<quint16, RspSpec> m_rspSpecs;          /* 回包命令字 -> 名称与解码类型 */
    QString m_toolKind;                          /* 当前任务类型，收尾时拼文案 */
    QString m_toolPending;                       /* 子进程输出里还没凑成整行的尾巴 */
    bool m_toolRunning = false;                  /* 是否有编译/烧录任务在跑（互斥） */
    PortActivityFlags m_portActivity = PortActivityFlag::None;  /* SerialPage 推下来的占用状态 */
    bool m_toolReconnect = false;                /* 烧录前主动断开的，烧完自动重连 */
};
}
