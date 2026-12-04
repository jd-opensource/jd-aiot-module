#include "pages/serial/UpgradePanel.h"

#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QStackedWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <QtEndian>

#include "model/log_buffer.h"
#include "pages/serial/SerialBus.h"
#include "widgets/controls.h"
#include "widgets/theme.h"

namespace pages
{
namespace
{
/* 工具键与显示名，对齐源码的 self._upgrade_tools (serial_page.py:3445-3447)。 */
const char kToolKey[] = "us673";
const char kToolLabel[] = "US673 固件升级";

/* 详情卡里的四处固定文案 (serial_page.py:3509、3513、3518、3562)。 */
const char kTitleText[] = "US673 固件升级";
const char kNeedConnectText[] = "需先在『监视』页连接 ESP32";
const char kDescriptionText[] = "选 *_ota.bin，经 ESP32 原生USB 透传直连 US673 烧录 (CIAS OTA)";
const char kFinishHintText[] = "完成后 US673 自动重启；若 30 秒内未重启，请断电重连后再核对版本号。";

/* 固件未选时的占位文案、进度行左标签与状态行初值 (serial_page.py:3538、3548、3554)。 */
const char kNoFileText[] = "(未选择 *_ota.bin)";
const char kProgressCaption[] = "PC→US673";
const char kReadyText[] = "就绪";

/* 进入透传的 AT 命令字，对齐 ESP32 PROTOCOL_CMD_US673_PASSTHROUGH (serial_page.py:206)。 */
constexpr quint16 kEnterBridgeAid = 0x0F0B;
/* CIAS OTA 命令字 (serial_page.py:212-218)。 */
constexpr quint16 kOtaStart = 0x0501;
constexpr quint16 kOtaData = 0x0502;
constexpr quint16 kOtaSuccess = 0x0503;
constexpr quint16 kOtaFail = 0x050F;
constexpr quint16 kOtaChecksumError = 0x0513;
constexpr quint16 kOtaDataOk = 0x0514;
constexpr quint16 kOtaDataFinish = 0x0515;
/* 单片数据字节数：载荷 = 序号(4B) + 数据，总长不超 CIAS 1024 (serial_page.py:219)。 */
constexpr int kPacketSize = 1020;
/* 同一分片最多发几次 (serial_page.py:222 PT_MAX_RETRY)。 */
constexpr int kMaxAttempts = 100;
/* OTA_START 最多试三次 (serial_page.py:3732)。 */
constexpr int kStartAttempts = 3;
/* 固件上限 2 MiB (serial_page.py:223 PT_MAX_SIZE)。 */
constexpr int kMaxFirmwareSize = 2 * 1024 * 1024;
/* 设备 ack 里序号固定占 4 字节 (serial_page.py:3766)。 */
constexpr int kAckBytes = 4;



/* 4 字节小端整数：OTA_START 的固件长度与 OTA_DATA 的分片序号都按小端发 (serial_page.py:3736、3754)。 */
QByteArray littleEndian32(quint32 value)
{
    QByteArray bytes(sizeof(quint32), '\0');
    qToLittleEndian(value, reinterpret_cast<uchar *>(bytes.data()));
    return bytes;
}

/* 取负载前 4 字节当小端整数：设备 ack 回的是它收到的序号 (serial_page.py:3766)。 */
quint32 readLittleEndian32(const QByteArray &payload)
{
    return qFromLittleEndian<quint32>(reinterpret_cast<const uchar *>(payload.constData()));
}

/* 六类 OTA 响应帧才交给升级流程 (serial_page.py:3606-3608)；其他 CIAS 帧一律不认。 */
bool isOtaReply(quint16 commandId)
{
    return commandId == kOtaStart || commandId == kOtaDataOk || commandId == kOtaSuccess
        || commandId == kOtaFail || commandId == kOtaChecksumError || commandId == kOtaDataFinish;
}
}

/*
 * 构造升级页。参数：bus 串口总线，parent 父控件。返回：无。
 */
UpgradePanel::UpgradePanel(SerialBus *bus, QWidget *parent)
    : QWidget(parent)
    , m_bus(bus)
{
    setObjectName(QStringLiteral("upgradePanel"));

    m_waitTimer = new QTimer(this);
    m_waitTimer->setSingleShot(true);
    connect(m_waitTimer, &QTimer::timeout, this, &UpgradePanel::handleReplyTimeout);
    connect(m_bus, &SerialBus::ciasFrameReceived, this,
            [this](const protocol::CiasFrame &frame)
            {
                handleCiasFrame(frame.commandId, frame.payload);
            });

    QVBoxLayout *layout = new QVBoxLayout(this);
    layout->setContentsMargins(widgets::theme::SP_LG, widgets::theme::SP_MD,
                               widgets::theme::SP_LG, widgets::theme::SP_LG);
    layout->setSpacing(widgets::theme::SP_SM);
    layout->addWidget(buildToolNav());

    m_pages = new QStackedWidget(this);
    m_pages->setObjectName(QStringLiteral("upgradeToolPages"));
    m_pages->addWidget(buildLotaPanel());
    layout->addWidget(m_pages, 1);
    /* 换配色后按记录重刷文字色：页面不重建，只能靠这条信号回填（FB-454）。 */
    connect(widgets::theme::Theme::instance(), &widgets::theme::Theme::changed,
            this, &UpgradePanel::applyTheme);
    selectTool(QString::fromLatin1(kToolKey));
}

/*
 * 切到某个升级工具。参数：key 工具键。返回：无；未知键直接忽略。
 */
void UpgradePanel::selectTool(const QString &key)
{
    /* 业务条件：源码里只登记了一个工具 (serial_page.py:3445-3447)，键不匹配就当没这个工具。 */
    if (key != QLatin1String(kToolKey))
    {
        return;
    }
    m_toolChip->setActive(true);
    m_pages->setCurrentIndex(0);
}

bool UpgradePanel::isRunning() const
{
    return m_running;
}

QString UpgradePanel::firmwarePath() const
{
    return m_filePath;
}

/*
 * 选中固件。参数：path 文件路径，空串表示清掉。返回：无。
 */
void UpgradePanel::setFirmwarePath(const QString &path)
{
    m_filePath = path;
    refreshFileLabel();
}

/*
 * 告知别的任务是否占着串口。参数：activity 见 PortActivity。返回：无。
 */
void UpgradePanel::setPortActivity(PortActivity activity)
{
    m_activity = activity;
}

void UpgradePanel::setTiming(const Timing &timing)
{
    m_timing = timing;
}

UpgradePanel::Timing UpgradePanel::timing() const
{
    return m_timing;
}

/*
 * 造一行小字并记住它的语义色。
 * 参数：parent 父控件，text 文案，token 文字色 token，name 对象名。返回：装好的标签。
 */
QLabel *UpgradePanel::createCaption(QWidget *parent, const QString &text, const QString &token,
                                    const QString &name)
{
    QLabel *label = new QLabel(text, parent);
    label->setObjectName(name);
    label->setWordWrap(true);
    setRoleColor(label, token);
    return label;
}

/*
 * 记下控件的语义色 token 并立刻上色。
 * 参数：widget 目标控件，token 主题色名。返回：无。
 */
void UpgradePanel::setRoleColor(QWidget *widget, const QString &token)
{
    m_roleColors.insert(widget, token);
    widget->setStyleSheet(QStringLiteral("color: %1;").arg(widgets::theme::getColor(token)));
}

/* 换配色后按记录的 token 重刷所有文字色并重画。参数：无。返回：无。 */
void UpgradePanel::applyTheme()
{
    for (auto it = m_roleColors.constBegin(); it != m_roleColors.constEnd(); ++it)
    {
        it.key()->setStyleSheet(QStringLiteral("color: %1;").arg(widgets::theme::getColor(it.value())));
    }
    update();
}

/*
 * 造上方导航。参数：无。返回：分组标题 + 工具小标签 + 分隔线的控件。
 */
QWidget *UpgradePanel::buildToolNav()
{
    QWidget *nav = new QWidget(this);
    nav->setObjectName(QStringLiteral("upgradeToolNav"));
    QVBoxLayout *layout = new QVBoxLayout(nav);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(widgets::theme::SP_XS);

    QHBoxLayout *row = new QHBoxLayout;
    row->addWidget(widgets::sectionTitle(QStringLiteral("升级工具"), QStringLiteral("bg"), nav));
    m_toolChip = new widgets::Chip(QString::fromUtf8(kToolLabel), QString(), nav);
    m_toolChip->setObjectName(QStringLiteral("upgradeToolChip"));
    m_toolChip->setCommand([this]()
    {
        selectTool(QString::fromLatin1(kToolKey));
    });
    row->addWidget(m_toolChip);
    row->addStretch(1);
    layout->addLayout(row);
    layout->addWidget(widgets::separator(Qt::Horizontal, nav));
    return nav;
}

/*
 * 造详情卡。参数：无。返回：标题区 + 固件行 + 进度行 + 状态行 + 完成提示的卡片。
 */
QWidget *UpgradePanel::buildLotaPanel()
{
    widgets::Card *card = new widgets::Card(QStringLiteral("card"), QStringLiteral("border_soft"), this);
    card->setObjectName(QStringLiteral("lotaCard"));
    QVBoxLayout *layout = new QVBoxLayout(card);
    layout->setContentsMargins(widgets::theme::SP_MD, widgets::theme::SP_MD,
                               widgets::theme::SP_MD, widgets::theme::SP_MD);
    layout->setSpacing(widgets::theme::SP_SM);
    layout->addWidget(buildLotaHeader(card));
    layout->addWidget(widgets::separator(Qt::Horizontal, card));
    layout->addWidget(buildLotaFileRow(card));
    layout->addWidget(buildLotaProgressRow(card));

    m_statusLabel = createCaption(card, QString::fromUtf8(kReadyText), QStringLiteral("muted"),
                                  QStringLiteral("upgradeStatusLabel"));
    /* 状态行是单行的，长文案（如 OTA_START 无响应）不换行，与源码的 Label 一致。 */
    m_statusLabel->setWordWrap(false);
    layout->addWidget(m_statusLabel);
    layout->addWidget(createCaption(card, QString::fromUtf8(kFinishHintText), QStringLiteral("faint"),
                                    QStringLiteral("upgradeFinishHint")));
    return card;
}

/* 造标题区：工具名 + 前置提示 + 说明行。参数：parent 父控件。返回：装好的控件。 */
QWidget *UpgradePanel::buildLotaHeader(QWidget *parent)
{
    QWidget *head = new QWidget(parent);
    head->setObjectName(QStringLiteral("upgradeHeader"));
    QVBoxLayout *layout = new QVBoxLayout(head);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(widgets::theme::SP_XS);

    QHBoxLayout *titleRow = new QHBoxLayout;
    QLabel *title = new QLabel(QString::fromUtf8(kTitleText), head);
    title->setObjectName(QStringLiteral("upgradeTitleLabel"));
    title->setFont(widgets::theme::uiFont(widgets::theme::FS_MD, true));
    titleRow->addWidget(title);
    titleRow->addStretch(1);
    titleRow->addWidget(createCaption(head, QString::fromUtf8(kNeedConnectText),
                                      QStringLiteral("warn"),
                                      QStringLiteral("upgradeNeedConnectLabel")));
    layout->addLayout(titleRow);
    layout->addWidget(createCaption(head, QString::fromUtf8(kDescriptionText),
                                    QStringLiteral("faint"),
                                    QStringLiteral("upgradeDescriptionLabel")));
    return head;
}

/*
 * 造固件行。参数：parent 父控件。返回：选择按钮、文件名、开始与取消按钮的控件。
 */
QWidget *UpgradePanel::buildLotaFileRow(QWidget *parent)
{
    QWidget *row = new QWidget(parent);
    row->setObjectName(QStringLiteral("upgradeFileRow"));
    QHBoxLayout *layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(widgets::theme::SP_SM);

    QPushButton *choose = new QPushButton(QStringLiteral("选择固件"), row);
    choose->setObjectName(QStringLiteral("chooseFirmwareButton"));
    connect(choose, &QPushButton::clicked, this, &UpgradePanel::chooseFirmware);
    layout->addWidget(choose);

    m_fileLabel = createCaption(row, QString::fromUtf8(kNoFileText), QStringLiteral("muted"),
                                QStringLiteral("upgradeFileLabel"));
    m_fileLabel->setWordWrap(false);
    layout->addWidget(m_fileLabel, 1);

    m_startButton = new QPushButton(QStringLiteral("开始升级"), row);
    m_startButton->setObjectName(QStringLiteral("startUpgradeButton"));
    connect(m_startButton, &QPushButton::clicked, this, &UpgradePanel::startUpgrade);
    layout->addWidget(m_startButton);

    m_cancelButton = new QPushButton(QStringLiteral("取消"), row);
    m_cancelButton->setObjectName(QStringLiteral("cancelUpgradeButton"));
    m_cancelButton->setEnabled(false);
    connect(m_cancelButton, &QPushButton::clicked, this, &UpgradePanel::cancelUpgrade);
    layout->addWidget(m_cancelButton);
    return row;
}

/*
 * 造进度行。参数：parent 父控件。返回：左标签加进度条的控件。
 */
QWidget *UpgradePanel::buildLotaProgressRow(QWidget *parent)
{
    QWidget *row = new QWidget(parent);
    row->setObjectName(QStringLiteral("upgradeProgressRow"));
    QHBoxLayout *layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(widgets::theme::SP_SM);

    layout->addWidget(createCaption(row, QString::fromUtf8(kProgressCaption),
                                    QStringLiteral("muted"),
                                    QStringLiteral("upgradeProgressCaption")));
    m_progress = new QProgressBar(row);
    m_progress->setObjectName(QStringLiteral("upgradeProgressBar"));
    m_progress->setRange(0, 100);
    m_progress->setValue(0);
    m_progress->setTextVisible(false);
    layout->addWidget(m_progress, 1);
    return row;
}

/*
 * 「选择固件」。参数：无。返回：无；取消对话框时保持原来的选择。
 */
void UpgradePanel::chooseFirmware()
{
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("选择 US673 固件 (*_ota.bin)"), QString(),
        QStringLiteral("US673 OTA bin (*_ota.bin);;bin (*.bin);;all (*.*)"));
    /* 业务条件：用户点了取消，路径为空，保持原选择（与源码 if path 的判断一致）。 */
    if (path.isEmpty())
    {
        return;
    }
    setFirmwarePath(path);
}

/*
 * 「开始升级」。参数：无。返回：无；前置条件不满足时只写状态行。
 */
void UpgradePanel::startUpgrade()
{
    /* 业务条件：已经在升级，重复点击直接忽略（源码同样静默返回）。 */
    if (m_running)
    {
        return;
    }
    const QString blockText = startBlockText();
    /* 业务条件：四项前置校验有一条不过，写拒绝文案后不启动。 */
    if (!blockText.isEmpty())
    {
        showStatus(blockText);
        return;
    }
    m_running = true;
    m_cancelRequested = false;
    m_startButton->setEnabled(false);
    m_cancelButton->setEnabled(true);
    m_progress->setValue(0);
    emit upgradeActiveChanged(true);
    /* 业务条件：读固件失败时 loadFirmware 已经收尾，这里不再往下走。 */
    if (!loadFirmware())
    {
        return;
    }
    beginBridge();
}

/*
 * 四项前置校验的拒绝文案。参数：无。返回：文案；空串表示可以开始。
 */
QString UpgradePanel::startBlockText() const
{
    if (m_activity == PortActivity::Tool)
    {
        return QStringLiteral("!! 有编译/烧录任务在运行, 请稍候");
    }
    if (m_activity == PortActivity::Factory)
    {
        return QStringLiteral("!! 产测进行中, 请稍候");
    }
    if (!m_bus->isOpen())
    {
        return QStringLiteral("!! 未连接, 无法升级 US673");
    }
    /* 业务条件：没选文件，或选过的文件后来被删/改名，都按未选处理。 */
    if (m_filePath.isEmpty() || !QFileInfo::exists(m_filePath))
    {
        return QStringLiteral("!! 请先选择 US673 固件 (*_ota.bin)");
    }
    return QString();
}

/*
 * 读并校验固件。参数：无。返回：false 表示已按失败收尾。
 */
bool UpgradePanel::loadFirmware()
{
    QFile file(m_filePath);
    if (!file.open(QIODevice::ReadOnly))
    {
        finish(false, QStringLiteral("读文件失败: %1").arg(file.errorString()));
        return false;
    }
    m_firmware = file.readAll();
    m_size = m_firmware.size();
    if (m_size == 0)
    {
        finish(false, QStringLiteral("固件为空"));
        return false;
    }
    if (m_size > kMaxFirmwareSize)
    {
        finish(false, QStringLiteral("固件 %1B 超上限 %2B").arg(m_size).arg(kMaxFirmwareSize));
        return false;
    }
    m_totalPackets = (m_size + kPacketSize - 1) / kPacketSize;
    m_seq = 0;
    m_startAttempts = 0;
    m_packetAttempts = 0;
    return true;
}

/*
 * 发进入桥接的 AT 帧。参数：无。返回：无；写不出去就按失败收尾。
 */
void UpgradePanel::beginBridge()
{
    showStatus(QStringLiteral("进入 US673 透传桥接…"));
    if (!m_bus->writeAt(kEnterBridgeAid))
    {
        finish(false, QStringLiteral("进入桥接失败: 串口写入失败"));
        return;
    }
    m_bridgeEntered = true;
    m_bus->setFrameMode(transport::SerialFrameMode::CiasPassthrough);
    m_phase = Phase::EnterBridge;
    m_waitTimer->start(m_timing.bridgeSwitchMs);
}

/*
 * 发一次 OTA_START。参数：无。返回：无；等回包超时后由 handleStartTimeout 决定是否再来一次。
 */
void UpgradePanel::sendStartAttempt()
{
    /* 业务条件：取消已在握手循环开头被检查，命中就按「已取消」收尾。 */
    if (abortIfCancelled())
    {
        return;
    }
    m_startAttempts += 1;
    showStatus(QStringLiteral("OTA_START size=%1").arg(m_size));
    sendCiasFrame(kOtaStart, littleEndian32(static_cast<quint32>(m_size)));
    m_phase = Phase::WaitStartReply;
    m_waitTimer->start(m_timing.responseTimeoutMs);
}

/*
 * 发当前分片的一次尝试。参数：无。返回：无。
 */
void UpgradePanel::sendDataAttempt()
{
    if (abortIfCancelled())
    {
        return;
    }
    m_packetAttempts += 1;
    const QByteArray payload = littleEndian32(static_cast<quint32>(m_seq))
        + m_firmware.mid(m_seq * kPacketSize, kPacketSize);
    sendCiasFrame(kOtaData, payload);
    m_phase = Phase::WaitDataAck;
    m_waitTimer->start(m_timing.responseTimeoutMs);
}

/*
 * 一片没被确认。参数：无。返回：无；发满 100 次就按失败收尾。
 */
void UpgradePanel::retryDataPacket()
{
    if (m_packetAttempts >= kMaxAttempts)
    {
        finish(false, QStringLiteral("seq=%1 重试 %2 次失败").arg(m_seq).arg(kMaxAttempts));
        return;
    }
    sendDataAttempt();
}

/*
 * 发 DATA_FINISH 并等设备校验。参数：无。返回：无。
 */
void UpgradePanel::beginFinish()
{
    showStatus(QStringLiteral("发送 DATA_FINISH, 等待 US673 校验…"));
    sendCiasFrame(kOtaDataFinish, QByteArray());
    m_phase = Phase::WaitFinishReply;
    m_waitTimer->start(m_timing.finishTimeoutMs);
}

/*
 * 设备回包分派。参数：commandId 命令字，payload 负载。返回：无。
 */
void UpgradePanel::handleCiasFrame(quint16 commandId, const QByteArray &payload)
{
    /* 业务条件：透传里还混着上行音频等别的 CIAS 帧，只认六类 OTA 响应。 */
    if (!isOtaReply(commandId))
    {
        return;
    }
    if (m_phase == Phase::WaitStartReply && commandId == kOtaStart)
    {
        handleStartReply();
        return;
    }
    if (m_phase == Phase::WaitDataAck)
    {
        handleDataReply(commandId, payload);
        return;
    }
    /* 业务条件：DATA_FINISH 阶段任何到达的 OTA 帧都按「失败/成功」结账。 */
    if (m_phase == Phase::WaitFinishReply)
    {
        handleFinishReply(commandId);
    }
}

/*
 * 设备确认 OTA_START。参数：无。返回：无；随后开始传第一片。
 */
void UpgradePanel::handleStartReply()
{
    m_waitTimer->stop();
    showStatus(QStringLiteral("US673 确认 OTA_START, 传输中…"));
    m_seq = 0;
    m_packetAttempts = 0;
    sendDataAttempt();
}

/*
 * 分片阶段回包。参数：commandId 命令字，payload 负载。返回：无。
 */
void UpgradePanel::handleDataReply(quint16 commandId, const QByteArray &payload)
{
    if (commandId == kOtaFail)
    {
        m_waitTimer->stop();
        finish(false, QStringLiteral("US673 报告 FAIL"));
        return;
    }
    /* 业务条件：设备校验错，序号不前移，重发同一片并计入 100 次上限。 */
    if (commandId == kOtaChecksumError)
    {
        m_waitTimer->stop();
        retryDataPacket();
        return;
    }
    /* 业务条件：不是 DATA_OK 的其它 OTA 帧在这个阶段没有意义，等超时判定。 */
    if (commandId != kOtaDataOk)
    {
        return;
    }
    m_waitTimer->stop();
    /* 业务条件：设备带了 4 字节 ack 且与当前序号不一致，就按设备确认的序号对齐。 */
    if (payload.size() >= kAckBytes)
    {
        const int ack = static_cast<int>(readLittleEndian32(payload));
        if (ack != m_seq)
        {
            m_seq = ack;
        }
    }
    m_seq += 1;
    const int sentBytes = qMin(m_seq * kPacketSize, m_size);
    m_progress->setValue(sentBytes * 100 / m_size);
    /* 业务条件：最后一片确认完，进入 DATA_FINISH 阶段。 */
    if (m_seq >= m_totalPackets)
    {
        beginFinish();
        return;
    }
    m_packetAttempts = 0;
    sendDataAttempt();
}

/*
 * DATA_FINISH 阶段回包。参数：commandId 命令字。返回：无。
 */
void UpgradePanel::handleFinishReply(quint16 commandId)
{
    m_waitTimer->stop();
    /* 业务条件：只有 0x0503 算成功，其它命令按失败并把响应码写进状态行。 */
    if (commandId == kOtaSuccess)
    {
        m_progress->setValue(100);
        finish(true, QStringLiteral("US673 升级成功! 设备将重启"));
        return;
    }
    finish(false, QStringLiteral("升级失败/超时 (resp=0x%1)").arg(QString::number(commandId, 16)));
}

/*
 * 等回包超时。参数：无。返回：无。
 */
void UpgradePanel::handleReplyTimeout()
{
    switch (m_phase)
    {
    case Phase::EnterBridge:
        sendStartAttempt();
        return;
    case Phase::WaitStartReply:
        handleStartTimeout();
        return;
    case Phase::WaitDataAck:
        handleDataTimeout();
        return;
    case Phase::WaitFinishReply:
        handleFinishTimeout();
        return;
    case Phase::Exiting:
        completeUpgrade();
        return;
    case Phase::Idle:
        return;
    }
}

/*
 * OTA_START 超时。参数：无。返回：无。
 */
void UpgradePanel::handleStartTimeout()
{
    /* 业务条件：三次握手都超时才判桥接或 US673 未就绪。 */
    if (m_startAttempts < kStartAttempts)
    {
        sendStartAttempt();
        return;
    }
    finish(false, QStringLiteral("OTA_START 无响应 (桥接/US673 未就绪)"));
}

/*
 * 分片超时。参数：无。返回：无。
 */
void UpgradePanel::handleDataTimeout()
{
    retryDataPacket();
}

/*
 * DATA_FINISH 超时。参数：无。返回：无。
 */
void UpgradePanel::handleFinishTimeout()
{
    finish(false, QStringLiteral("升级失败/超时 (resp=None)"));
}

/*
 * 取消请求收尾。参数：无。返回：true 表示已按「已取消」收尾。
 */
bool UpgradePanel::abortIfCancelled()
{
    if (!m_cancelRequested)
    {
        return false;
    }
    finish(false, QStringLiteral("已取消"));
    return true;
}

/*
 * 「取消」。参数：无。返回：无。
 */
void UpgradePanel::cancelUpgrade()
{
    /* 业务条件：没在升级或已经点过取消，忽略重复点击。 */
    if (!m_running || m_cancelRequested)
    {
        return;
    }
    m_cancelRequested = true;
    m_bus->log(joytool::LogLevel::Monitor, QStringLiteral("=== 请求取消 US673 升级 ==="));
    /* 业务条件：正在等设备校验时源码只看有没有 SUCESS，取消按无响应结账 (serial_page.py:3786-3790)。 */
    if (m_phase == Phase::WaitFinishReply)
    {
        m_waitTimer->stop();
        finish(false, QStringLiteral("升级失败/超时 (resp=None)"));
        return;
    }
    /* 业务条件：握手与分片阶段的取消随时生效，不再发新帧 (serial_page.py:3734、3751、3758)。 */
    if (m_phase == Phase::EnterBridge || m_phase == Phase::WaitStartReply
        || m_phase == Phase::WaitDataAck)
    {
        m_waitTimer->stop();
        finish(false, QStringLiteral("已取消"));
    }
}

/*
 * 收尾。参数：ok 是否成功，message 状态行文案。返回：无。
 */
void UpgradePanel::finish(bool ok, const QString &message)
{
    m_waitTimer->stop();
    /* 业务条件：端口还开着就写退出魔术字，让 ESP32 退出桥接（写不出去也继续收尾）。 */
    if (m_bus->isOpen())
    {
        /* 退出桥接的魔术字，对齐 ESP32 的 BRIDGE_EXIT_MAGIC (serial_page.py:226)。 */
        m_bus->writeRaw(QByteArray::fromHex("5E713DB00BE11799"));
    }
    showStatus(message);
    m_resultOk = ok;
    /* 业务条件：没进过透传（读文件/前置校验就失败）不用等设备重启，立刻收尾。 */
    if (!m_bridgeEntered)
    {
        completeUpgrade();
        return;
    }
    m_phase = Phase::Exiting;
    m_waitTimer->start(m_timing.bridgeExitMs);
}

/*
 * 收尾最后一步。参数：无。返回：无。
 */
void UpgradePanel::completeUpgrade()
{
    /* 业务条件：透传期裸字节要丢弃，退出时切回文本模式才能继续看 ESP32 日志。 */
    if (m_bridgeEntered)
    {
        m_bridgeEntered = false;
        m_bus->setFrameMode(transport::SerialFrameMode::AtAndText);
    }
    m_phase = Phase::Idle;
    m_running = false;
    m_cancelRequested = false;
    m_startButton->setEnabled(true);
    m_cancelButton->setEnabled(false);
    emit upgradeActiveChanged(false);
    const QString result = m_resultOk ? QStringLiteral("成功") : QStringLiteral("失败/中止");
    m_bus->log(joytool::LogLevel::Monitor,
               QStringLiteral("=== US673 串口透传升级结束 (%1) ===").arg(result));
}

/*
 * 写状态行并镜像到监视页。参数：text 状态文案。返回：无。
 */
void UpgradePanel::showStatus(const QString &text)
{
    m_statusLabel->setText(text);
    m_bus->log(joytool::LogLevel::Monitor, QStringLiteral(">> US673: %1").arg(text));
}

/*
 * 刷新固件标签。参数：无。返回：无。
 */
void UpgradePanel::refreshFileLabel()
{
    /* 业务条件：没有选中文件时显示占位文案并退回弱化色。 */
    if (m_filePath.isEmpty())
    {
        m_fileLabel->setText(QString::fromUtf8(kNoFileText));
        setRoleColor(m_fileLabel, QStringLiteral("muted"));
        return;
    }
    m_fileLabel->setText(QFileInfo(m_filePath).fileName());
    setRoleColor(m_fileLabel, QStringLiteral("text"));
}

/*
 * 发一帧 CIAS。参数：commandId 命令字，payload 负载。返回：无。
 */
void UpgradePanel::sendCiasFrame(quint16 commandId, const QByteArray &payload)
{
    /* 业务条件：写不出去只写状态行，让后续超时/取消判定决定流程走向 (serial_page.py:3668-3670)。 */
    if (m_bus->writeCias(commandId, payload))
    {
        return;
    }
    showStatus(QStringLiteral("!! 发送失败: 串口未就绪"));
}
}
