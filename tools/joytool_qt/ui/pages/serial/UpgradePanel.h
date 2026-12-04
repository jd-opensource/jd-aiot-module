#pragma once

#include <QByteArray>
#include <QHash>
#include <QString>
#include <QWidget>

class QLabel;
class QProgressBar;
class QPushButton;
class QStackedWidget;
class QTimer;

namespace widgets
{
class Chip;
}

namespace pages
{
class SerialBus;

/*
 * 升级页：上方横排升级工具导航，下方是该工具的详情卡（US673 固件升级）。
 * 职责：跑 LOTA 全流程——发 AT 帧把 ESP32 切进 US673 透传桥接 → CIAS OTA_START → 逐片 OTA_DATA →
 *       DATA_FINISH → 写退出魔术字并切回文本模式；状态行同时镜像到监视页日志。
 *       串口读写一律走 SerialBus，本面板不直接碰端口。
 * 线程：全部在界面线程；等回包用单发定时器，设备回包由 SerialBus 排队投递（ciasFrameReceived）。
 * 功能依据：serial_page.py:3410-3794（_build_upgrade_page/_build_lota_panel/_lota_worker）。
 * 基线：FB-254..FB-282。
 * 数据流向（箭头向右表示调用/数据方向）：
 *   「开始升级」─[四项前置校验]─► 读固件 ─► writeAt(0x0F0B) ─[等 0.3s]─► writeCias(0x0501)
 *     ─► ciasFrameReceived ─► 逐片 writeCias(0x0502) ─► 进度条 ─► writeCias(0x0515) ─► 成功/失败
 *   收尾 ─► writeRaw(退出魔术字) ─[等 3.0s]─► setFrameMode(文本) ─► 恢复按钮 + 写结束行
 */
class UpgradePanel : public QWidget
{
    Q_OBJECT

public:
    /* 占着串口的其他任务：升级期间不允许和它们并发用同一个端口 (serial_page.py:3640-3644)。 */
    enum class PortActivity
    {
        None,     // 没有别的任务在跑
        Tool,     // 编译/烧录任务
        Factory   // 产测流程
    };

    /* 各阶段的等待时长；默认值就是源码常量，单测把它压到毫秒级。 */
    struct Timing
    {
        int responseTimeoutMs = 5000;    // 单帧回包超时 PT_RESP_TIMEOUT (serial_page.py:220)
        int finishTimeoutMs = 120000;    // DATA_FINISH 后等设备校验 PT_FINISH_TIMEOUT (serial_page.py:221)
        int bridgeSwitchMs = 300;        // 进桥接后等 ESP32 切模式 (serial_page.py:3726)
        int bridgeExitMs = 3000;         // 退出桥接后等设备重启 (serial_page.py:3695)
    };

    /* 构造升级页。参数说明：bus 是串口总线（不接管所有权），parent 是父控件。 */
    explicit UpgradePanel(SerialBus *bus, QWidget *parent = nullptr);

    /* 切到某个升级工具；未知键忽略 (serial_page.py:3470-3487)。参数说明：key 工具键。 */
    void selectTool(const QString &key);
    /* 是否正在升级。 */
    bool isRunning() const;
    /* 当前选中的固件路径；空表示还没选。 */
    QString firmwarePath() const;
    /* 选中固件（对话框与单测共用）。参数说明：path 文件路径，空串表示清掉选择。 */
    void setFirmwarePath(const QString &path);
    /* 告知别的任务是否占着串口。参数说明：activity 见 PortActivity。 */
    void setPortActivity(PortActivity activity);
    /* 换阶段等待时长。参数说明：timing 新参数，构造后任意时刻可改。 */
    void setTiming(const Timing &timing);
    /* 当前阶段等待时长。 */
    Timing timing() const;

signals:
    /* 升级开始/结束：宿主据此置灰连接与编译烧录按钮 (serial_page.py:3656-3657、3625-3626)。 */
    void upgradeActiveChanged(bool active);

private:
    /* 一次升级走到哪一步；等回包与超时都按它分派。 */
    enum class Phase
    {
        Idle,             // 没在升级
        EnterBridge,      // 已发进入命令，等 ESP32 切桥接
        WaitStartReply,   // OTA_START 已发，等设备确认
        WaitDataAck,      // 一片数据已发，等逐片确认
        WaitFinishReply,  // DATA_FINISH 已发，等设备校验换 bank
        Exiting           // 已发退出魔术字，等设备重启
    };

    /* 造上方导航：分组标题 + 工具小标签 + 分隔线。返回：装好导航的控件。 */
    QWidget *buildToolNav();
    /* 造详情卡：标题区、固件行、进度行、状态行与完成提示。返回：装好的卡片。 */
    QWidget *buildLotaPanel();
    /* 造标题区：工具名、前置提示与说明 (serial_page.py:3501-3521)。返回：装好的一行控件。 */
    QWidget *buildLotaHeader(QWidget *parent);
    /* 造固件行：选择按钮、开始/取消按钮与文件名 (serial_page.py:3526-3542)。返回：装好的一行控件。 */
    QWidget *buildLotaFileRow(QWidget *parent);
    /* 造进度行：左标签与进度条 (serial_page.py:3544-3551)。返回：装好的一行控件。 */
    QWidget *buildLotaProgressRow(QWidget *parent);

    /* 造一行小字并记住它的语义色 token，换配色后按记录重刷。
     * 参数说明：parent 父控件，text 文案，token 文字色 token，name 对象名。返回：标签。 */
    QLabel *createCaption(QWidget *parent, const QString &text, const QString &token,
                          const QString &name);
    /* 记下控件的语义色 token 并立刻上色。参数说明：widget 目标控件，token 主题色名。返回：无。 */
    void setRoleColor(QWidget *widget, const QString &token);
    /* 配色变了：按记录的 token 重刷所有文字色并重画。参数说明：无。返回：无。 */
    void applyTheme();

    /* 「选择固件」：弹文件对话框并刷新标签 (serial_page.py:3629-3635)。返回：无。 */
    void chooseFirmware();
    /* 「开始升级」：四项校验 → 读固件 → 进桥接 (serial_page.py:3637-3659)。返回：无。 */
    void startUpgrade();
    /* 「取消」：置取消标志、写监视日志、结束当前阶段 (serial_page.py:3661-3664)。返回：无。 */
    void cancelUpgrade();
    /* 四项前置校验的拒绝文案；空串表示可以开始 (serial_page.py:3640-3651)。返回：文案。 */
    QString startBlockText() const;
    /* 读入并校验固件；失败时已收尾 (serial_page.py:3700-3713)。返回：false 表示不再继续。 */
    bool loadFirmware();
    /* 发进入桥接的 AT 帧，等 0.3 秒让 ESP32 切模式 (serial_page.py:3716-3726)。返回：无。 */
    void beginBridge();
    /* 发一次 OTA_START（最多三次）(serial_page.py:3730-3738)。返回：无。 */
    void sendStartAttempt();
    /* 发当前分片的一次尝试 (serial_page.py:3753-3760)。返回：无。 */
    void sendDataAttempt();
    /* 一片没被确认（超时或校验错）就重发同一片，累计 100 次为止 (serial_page.py:3756-3777)。返回：无。 */
    void retryDataPacket();
    /* 发 DATA_FINISH 并等设备校验 (serial_page.py:3784-3785)。返回：无。 */
    void beginFinish();
    /* 收到 CIAS 回包：只认六类 OTA 响应，按阶段派发 (serial_page.py:3582-3608)。 */
    /* 参数说明：commandId 命令字，payload 负载。返回：无。 */
    void handleCiasFrame(quint16 commandId, const QByteArray &payload);
    /* 设备确认 OTA_START，开始传分片 (serial_page.py:3744)。返回：无。 */
    void handleStartReply();
    /* 分片阶段的回包：确认/校验错/FAIL 三种处理 (serial_page.py:3764-3775)。 */
    /* 参数说明：commandId 命令字，payload 负载。返回：无。 */
    void handleDataReply(quint16 commandId, const QByteArray &payload);
    /* DATA_FINISH 阶段的回包：只认成功，其余按失败报响应码 (serial_page.py:3786-3790)。 */
    /* 参数说明：commandId 命令字。返回：无。 */
    void handleFinishReply(quint16 commandId);
    /* 等回包超时：按阶段重试或收尾。返回：无。 */
    void handleReplyTimeout();
    /* OTA_START 超时：还能再试就重发 (serial_page.py:3732-3742)。返回：无。 */
    void handleStartTimeout();
    /* 分片超时：还能重试就重发同一片 (serial_page.py:3756-3777)。返回：无。 */
    void handleDataTimeout();
    /* DATA_FINISH 超时：按无响应收尾 (serial_page.py:3789-3790)。返回：无。 */
    void handleFinishTimeout();
    /* 取消标志命中就收尾为「已取消」。返回：true 表示已收尾。 */
    bool abortIfCancelled();
    /* 收尾：写退出魔术字与状态行，按需等设备重启 (serial_page.py:3684-3698)。 */
    /* 参数说明：ok 是否成功，message 状态行文案。返回：无。 */
    void finish(bool ok, const QString &message);
    /* 收尾最后一步：切回文本模式、恢复按钮、写结束行 (serial_page.py:3614-3627)。返回：无。 */
    void completeUpgrade();
    /* 写状态行并镜像到监视页「>> US673: <文本>」(serial_page.py:3618-3620)。 */
    /* 参数说明：text 状态文案。返回：无。 */
    void showStatus(const QString &text);
    /* 更新固件标签：有路径显示文件名，否则显示占位文案 (serial_page.py:3635)。返回：无。 */
    void refreshFileLabel();
    /* 发一帧 CIAS；写不出去只写状态行，流程交给超时判定 (serial_page.py:3666-3670)。 */
    /* 参数说明：commandId 命令字，payload 负载。返回：无。 */
    void sendCiasFrame(quint16 commandId, const QByteArray &payload);

    SerialBus *m_bus = nullptr;                    /* 串口总线，不接管所有权 */
    QStackedWidget *m_pages = nullptr;             /* 工具详情页栈，行号与工具表一致 */
    widgets::Chip *m_toolChip = nullptr;           /* 「US673 固件升级」导航项 */
    QLabel *m_fileLabel = nullptr;                 /* 固件文件名 */
    QLabel *m_statusLabel = nullptr;               /* 状态行 */
    QProgressBar *m_progress = nullptr;            /* PC→US673 进度条 */
    QPushButton *m_startButton = nullptr;          /* 「开始升级」 */
    QPushButton *m_cancelButton = nullptr;         /* 「取消」 */
    QTimer *m_waitTimer = nullptr;                 /* 单发定时器：回包超时与两个等待阶段共用 */
    Timing m_timing;                               /* 阶段等待时长 */
    QByteArray m_firmware;                         /* 固件内容，开始时一次读完 */
    QString m_filePath;                            /* 选中的固件路径 */
    PortActivity m_activity = PortActivity::None;  /* 别的任务是否占着串口 */
    Phase m_phase = Phase::Idle;                   /* 当前阶段 */
    int m_size = 0;                                /* 固件字节数 */
    int m_totalPackets = 0;                        /* 总分片数 ceil(size/1020) */
    int m_seq = 0;                                 /* 当前要发的分片序号 */
    int m_startAttempts = 0;                       /* OTA_START 已发次数 */
    int m_packetAttempts = 0;                      /* 当前分片已发次数（含重试） */
    bool m_running = false;                        /* 是否正在升级 */
    bool m_cancelRequested = false;                /* 用户是否点了取消 */
    bool m_bridgeEntered = false;                  /* 是否已切进 CIAS 透传（收尾要切回文本） */
    bool m_resultOk = false;                       /* 收尾延时结束后写结束行用的结果 */
    QHash<QWidget *, QString> m_roleColors;        /* 控件到语义色 token 的映射，换配色后按它重刷 */
};
}
