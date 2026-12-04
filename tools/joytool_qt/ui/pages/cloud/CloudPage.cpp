#include "pages/cloud/CloudPage.h"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QDateTime>
#include <QEvent>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QSplitter>
#include <QStackedWidget>
#include <QTabBar>
#include <QTimer>
#include <QTextCursor>
#include <QTextEdit>
#include <QVBoxLayout>

#include <optional>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

#include "model/paths.h"
#include "widgets/theme.h"
#include "transport/joy_json.h"
#include "transport/qnetwork_http_transport.h"
#include "transport/qwebsocket_transport.h"
#include "transport/ws_client.h"

/*
 * JOYINSIDE 云端页框架卡
 *
 * 凭据卡 ─► collectCredentials ─► saveCredentialsFile ─► settings::saveCredentials
 *                                 └─ reloadCredentials ─► settings::loadCredentials
 * 连接按钮 ─► connectCloud ─►[sn 空]─► 警告并返回
 *                          ├─[指纹变]─► clearStaleBotId ─► 清 botId + 存盘
 *                          ├─[无 botId]─► JoyCloudClient::fetchToken ─► onTokenReady ─┐
 *                          └─[有 botId]────────────────────────────────────────────► startWss
 *                          startWss ─► JoyCloudClient::connectWss ─► connectionChanged ─► 状态/日志
 * 下行 ─► onRxFrame ─► 原始帧日志 ─► handleChatEvent ─► 事件处理表 ─► 对话日志/状态条
 * 上行 ─► 页面只调 JoyCloudClient 公有方法；缺的帧接口在 core 侧补齐（等 t13 接）
 *
 * 目录（按出现顺序）：
 *   常量与数据表：日志上限、间距、音色表、情绪表、凭据字段表
 *   小工具：时间戳、botId 校验、音色项文本、批量切行、样式表
 *   状态操作：appendLog/setStatus、凭据收集与存盘、botId 标签、指纹
 *   界面搭建：buildCard 系列 → buildBody → buildControlsArea → buildStatusBar
 *   连接流程：connectCloud → startWss → finishConnecting / requireConnected
 *   动作：发送/打断、凭据三按钮、合成队列、日志清空与复制
 *   下行事件：onLogLine/onConnectionChanged/onTokenReady/onRxFrame → 事件表处理函数
 *   对外接口：构造/析构、注入、测试访问器、showNotice、eventFilter
 */

namespace
{
// 日志最多 8000 行，超出时只留最近 6000 行 (cloud_page.py:32-33)。
constexpr int kLogMaxLines = 8000;
constexpr int kLogKeepLines = 6000;
// 合成输出目录名与凭据文件名（cloud_page.py:421、config.py:27）。
constexpr char kCredentialsFileName[] = "credentials.json";
// 真实 botId 是 32 位小写 hex（cloud_page.py:1211）。
// 日志与状态文字里文本的截断长度（cloud_page.py:889-890）。
// 合成 5 秒没有新音频就收尾这条（cloud_page.py:1171）。
// 播书期间每秒上行一次 AUDIO_BOOK_PING（cloud_page.py:1398）。
// 合成 5 秒没有新音频就收尾这条（cloud_page.py:1171）。
constexpr int kSynthTimeoutMs = 5000;
constexpr int kBookPingMs = 1000;
// 等本机播放空闲的轮询间隔 100 毫秒（cloud_page.py:1386）。
constexpr int kBookWaitStepMs = 100;
// 合成文件名清洗：这些字符与控制字符都换成下划线（cloud_page.py:46）。
// 原始帧日志的分隔线长度（cloud_page.py:1475）。
constexpr int kFrameDividerChars = 60;
// 凭据字段：键名、界面标签与结构体成员，顺序即界面顺序 (cloud_page.py:303-311)。
struct CredentialField
{
    const char                           *key;     // credentials.json 里的键名
    const char                           *label;   // 界面上的显示标签
    QString settings::CloudCredentials::*member;   // 对应结构体字段
};

const CredentialField kCredentialFields[] =
{
    {"accessKeyID",     "accessKeyID",                          &settings::CloudCredentials::accessKeyId    },
    {"accessKeySecret", "accessKeySecret",                      &settings::CloudCredentials::accessKeySecret},
    {"appId",           "appId",                                &settings::CloudCredentials::appId          },
    {"vendorId",        "vendorId",                             &settings::CloudCredentials::vendorId       },
    {"sn",              "sn (设备SN/MAC)",                      &settings::CloudCredentials::sn             },
    {"botId",           "botId (自动填)",                       &settings::CloudCredentials::botId          },
    {"deviceToken",     "deviceToken (纯JOYINSIDE无来源,留空)",  &settings::CloudCredentials::deviceToken    },
};



// 当前时间戳，格式 HH:mm:ss.zzz（cloud_page.py:1451）。
QString nowStamp()
{
    return QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss.zzz"));
}


// 页面样式模板：颜色全部写成 {{token}}，由 widgets::theme 按当前配色替换（FB-439）。
QString pageStyleSheetTemplate()
{
    return QStringLiteral(
        "#cloudPage { background-color: {{bg}}; }"
        "#cloudCredentialCard, #cloudChatCard, #cloudSynthCard, #cloudLogCard {"
        " background-color: {{card}}; border: 1px solid {{border}}; border-radius: 8px; }"
        "#cloudCardTitle { font-size: 11pt; font-weight: 600; color: {{text}}; }"
        "#cloudHint, #cloudBotIdLabel, #cloudFieldLabel, #cloudSynthStatus { color: {{muted}}; }"
        "#cloudLinkPill { color: {{muted}}; padding-left: 8px; }"
        "QLineEdit, QComboBox, QTextEdit, QPlainTextEdit {"
        " background-color: {{elevated}}; color: {{text}}; border: 1px solid {{border}};"
        " border-radius: 4px; padding: 2px 4px; selection-background-color: {{select}}; }"
        "QLineEdit#cloudChatInput, QTextEdit#cloudChatInput { border: 1px solid {{accent}}; }"
        "QPushButton { background-color: {{elevated}}; color: {{text}}; border: 1px solid {{border}};"
        " border-radius: 6px; padding: 4px 10px; }"
        "QPushButton:hover { background-color: {{nav_active}}; }"
        "QPushButton:checked { background-color: {{accent_soft}}; color: {{accent_text}}; }"
        "QPushButton#cloudSendButton { background-color: {{accent}}; color: {{accent_fg}}; }"
        "QPushButton#cloudClearBotIdButton { color: {{danger}}; border: 1px solid {{danger}}; }"
        "QPlainTextEdit#cloudChatLog, QPlainTextEdit#cloudFrameLog {"
        " border: none; font-family: \"Consolas\", \"Microsoft YaHei UI\"; font-size: 9pt; }"
        "QTabBar::tab { color: {{muted}}; padding: 3px 10px; border: 1px solid transparent;"
        " border-radius: 6px; }"
        "QTabBar::tab:selected { color: {{accent_text}}; background-color: {{accent_soft}}; }"
        "#cloudStatusBar { background-color: {{panel}}; border-top: 1px solid {{border}}; }");
}

// 按当前配色渲染页面样式；切配色后由 applyTheme 再调一次。
QString pageStyleSheet()
{
    return widgets::theme::renderStyleSheet(pageStyleSheetTemplate(),
                                            widgets::theme::Theme::instance()->palette());
}
}

namespace pages
{

// ---- 小工具 ---------------------------------------------------------------

// 取合成结果的落盘目录：单测可指到临时目录，默认 <数据目录>/mp3（cloud_page.py:421）。
void CloudPage::appendLog(QPlainTextEdit *view, const QString &line)
{
    view->appendPlainText(line);
    // 业务条件：行数超过 8000，删掉最早的一批，把总量收回到 6000 行。
    if (view->blockCount() > kLogMaxLines)
    {
        QTextCursor cursor(view->document());
        cursor.movePosition(QTextCursor::Start);
        cursor.movePosition(QTextCursor::NextBlock, QTextCursor::KeepAnchor,
                            view->blockCount() - kLogKeepLines);
        cursor.removeSelectedText();
    }
    view->moveCursor(QTextCursor::End);
}

// 往对话日志写一行，源码里对话日志不带等级前缀（cloud_page.py:1446-1463）。
void CloudPage::appendChatLine(const QString &text)
{
    appendLog(m_chatLog, QStringLiteral("[%1] %2").arg(nowStamp(), text));
}

// 往原始帧日志写一行带等级前缀的文本，等级缺省按 I 显示。
void CloudPage::appendFrameLine(const QString &level, const QString &text)
{
    appendLog(m_frameLog, QStringLiteral("[%1] %2 %3").arg(nowStamp(), level, text));
}

// 原始帧日志的一条完整记录：方向、帧类型、摘要、原文与分隔线（cloud_page.py:1465-1479）。
void CloudPage::appendFrameRecord(const QString &direction, const QString &contentType,
                                  const QString &summary, const QString &raw)
{
    appendLog(m_frameLog, QStringLiteral("[%1] %2 [%3] %4").arg(nowStamp(), direction, contentType, summary));
    appendLog(m_frameLog, raw);
    appendLog(m_frameLog, QString(kFrameDividerChars, QLatin1Char('-')));
}

// 刷新底部状态文字与状态点颜色（cloud_page.py:1481-1492）。
void CloudPage::setStatus(const QString &text, Tone tone)
{
    m_statusText->setText(text);
    m_statusTone = tone;
    applyStatusDot(tone);
}

// 状态圆点按语气取主题 token：ok→ok、busy→warn、err→danger、其余按 faint（FB-439）。
void CloudPage::applyStatusDot(Tone tone)
{
    const char *token = "faint";
    switch (tone)
    {
    case Tone::Ok:
        token = "ok";
        break;
    case Tone::Busy:
        token = "warn";
        break;
    case Tone::Error:
        token = "danger";
        break;
    default:
        break;
    }
    m_statusDot->setStyleSheet(QStringLiteral("background-color: %1; border-radius: 5px;")
                                   .arg(widgets::theme::getColor(QLatin1String(token))));
}

// 切配色后重算页面 QSS 与状态圆点（FB-439：页面不重建，只重刷颜色）。
void CloudPage::applyTheme()
{
    // 先用当前配色铺一遍，状态条建好后再由 applyTheme 统一重算一次。
    setStyleSheet(pageStyleSheet());
    // 业务条件：状态条已经建好才刷圆点，构造早期还没有控件。
    if (m_statusDot != nullptr)
    {
        applyStatusDot(m_statusTone);
    }
}

// 日志分页切换：两页常驻，只换显示的那一页（cloud_page.py:1010-1027）。
void CloudPage::showLogTab(int index)
{
    // 业务条件：行号越界，保持当前分页不动。
    if (index < 0 || index >= m_logPages->count())
    {
        return;
    }
    m_logPages->setCurrentIndex(index);
}

// ---- 凭据状态 -------------------------------------------------------------

// 把七个输入框的值写回内存凭据，一律去首尾空格（cloud_page.py:565-567）。
void CloudPage::collectCredentials()
{
    for (const CredentialField &field : kCredentialFields)
    {
        m_credentials.*field.member = credentialEntry(QString::fromUtf8(field.key))->text().trimmed();
    }
}

// 把内存凭据写进凭据文件；失败时把原因交给调用方显示。
bool CloudPage::saveCredentialsFile()
{
    QString error;
    // 业务条件：写盘失败（目录只读、磁盘满），由调用方决定怎么提示。
    if (!settings::saveCredentials(m_credentialsFile, m_credentials, &error))
    {
        qWarning("%s", qPrintable(error));
        return false;
    }
    return true;
}

// 用内存凭据整体覆盖七个输入框（cloud_page.py:577-581）。
void CloudPage::fillCredentialInputs()
{
    for (const CredentialField &field : kCredentialFields)
    {
        credentialEntry(QString::fromUtf8(field.key))->setText(m_credentials.*field.member);
    }
}

// 改一个输入框的文本，代码里按 key 改 botId 用。
void CloudPage::setCredentialText(const QString &key, const QString &value)
{
    QLineEdit *entry = credentialEntry(key);
    // 业务条件：key 不是七个凭据字段之一，没有对应输入框，直接返回。
    if (entry == nullptr)
    {
        return;
    }
    entry->setText(value);
}

// 把 botId 标签刷成「botId: X」或「botId: 未获取」（FB-382）。
void CloudPage::refreshBotIdLabel()
{
    const QString botId = m_credentials.botId;
    // 业务条件：内存里还没有 botId，标签显示未获取。
    if (botId.isEmpty())
    {
        m_botIdLabel->setText(QStringLiteral("botId: 未获取"));
        return;
    }
    m_botIdLabel->setText(QStringLiteral("botId: %1").arg(botId));
}

// 四项凭据指纹：accessKeyID、appId、vendorId、sn（cloud_page.py:1074-1077）。
QString CloudPage::credentialFingerprint() const
{
    return QStringLiteral("%1\n%2\n%3\n%4").arg(m_credentials.accessKeyId, m_credentials.appId,
                                                m_credentials.vendorId, m_credentials.sn);
}

// 把本页凭据转成 core 的云端凭据，七个字段一一对应（core/model/settings.h ↔ transport/ws_client.h）。
transport::JoyCredentials CloudPage::toJoyCredentials() const
{
    transport::JoyCredentials out;
    out.accessKeyId = m_credentials.accessKeyId;
    out.accessKeySecret = m_credentials.accessKeySecret;
    out.appId = m_credentials.appId;
    out.vendorId = m_credentials.vendorId;
    out.sn = m_credentials.sn;
    out.botId = m_credentials.botId;
    out.deviceToken = m_credentials.deviceToken;
    return out;
}

// 指纹变了就清掉旧 botId：换产品后旧值大概率失效（FB-394）。
void CloudPage::clearStaleBotId()
{
    const QString key = credentialFingerprint();
    // 业务条件：不是第一次连接，且四项凭据变了，才清旧 botId。
    if (m_hasLastConnKey && key != m_lastConnKey)
    {
        appendChatLine(QStringLiteral("检测到凭证变更, 清除旧 botId 重新获取 ..."));
        m_credentials.botId.clear();
        setCredentialText(QStringLiteral("botId"), QString());
        refreshBotIdLabel();
        // 文件里也清掉，下次启动不会带着失效的 botId 去连接。
        if (!saveCredentialsFile())
        {
            appendFrameLine(QStringLiteral("E"), QStringLiteral("清除旧 botId 后写凭据文件失败"));
        }
    }
    m_lastConnKey = key;
    m_hasLastConnKey = true;
}


// ---- 连接流程 -------------------------------------------------------------

// 点「连接」：校验 sn、必要时清旧 botId、无 botId 先取 token（FB-391、FB-394）。
void CloudPage::connectCloud()
{
    // 业务条件：上一次连接流程还在跑，或已经连上，重复点击直接返回。
    if (m_connecting || m_client->isConnected())
    {
        return;
    }
    collectCredentials();
    // 业务条件：sn 为空时注册不了设备，按源码弹提示并中止。
    if (m_credentials.sn.isEmpty())
    {
        showNotice(NoticeKind::Warning, QStringLiteral("提示"),
                   QStringLiteral("请先填 sn (在「显示凭据」里填设备 SN/MAC)"));
        return;
    }
    m_connecting = true;
    m_connectButton->setEnabled(false);
    setStatus(QStringLiteral("连接中 ..."), Tone::Busy);
    clearStaleBotId();
    m_client->setCredentials(toJoyCredentials());
    // 业务条件：还没有 botId，先取 Token 与 register，拿到 botId 后再建 WSS。
    if (m_credentials.botId.isEmpty())
    {
        appendChatLine(QStringLiteral("无 botId, 先获取 Token ..."));
        m_client->fetchToken();
        return;
    }
    startWss();
}

// 按当前凭据建 WSS（FB-396）。
void CloudPage::startWss()
{
    setStatus(QStringLiteral("WSS 连接中, 等待会话就绪 ..."), Tone::Busy);
    m_client->connectWss();
}

// 连接流程收尾：放开按钮，避免界面卡在「连接中」。
void CloudPage::finishConnecting()
{
    m_connecting = false;
    m_connectButton->setEnabled(true);
}

// 点「断开」：清会话状态、停心跳，按钮回到可用（cloud_page.py:1096-1104）。
void CloudPage::disconnectCloud()
{
    m_client->disconnectWss();
    m_chatReady = false;
    finishConnecting();
    m_connectButton->setText(QStringLiteral("连接"));
    setStatus(QStringLiteral("已断开"), Tone::Idle);
}

// 未连接时统一弹警告并返回假（FB-390）。
bool CloudPage::requireConnected()
{
    // 业务条件：链路没连上，弹「未连接」警告，调用方不得继续发帧。
    if (!m_client->isConnected())
    {
        showNotice(NoticeKind::Warning, QStringLiteral("提示"),
                   QStringLiteral("未连接, 请先点「连接」"));
        return false;
    }
    return true;
}

// ---- 对话与合成动作 -------------------------------------------------------

// 点「发送」：先打断在途回复，再重发会话开始帧，最后发 TEXT（FB-388）。
void CloudPage::sendTextChat()
{
    // 业务条件：未连接时先弹警告，不发帧。
    if (!requireConnected())
    {
        return;
    }
    const QString text = m_chatInput->toPlainText().trimmed();
    // 业务条件：文本去空白后为空，不发送、不清空输入框。
    if (text.isEmpty())
    {
        return;
    }
    // 顺序对齐 cloud_page.py:1127-1137：中断（AUDIO_FINISH + INTERRUPT）→ 会话帧 → TEXT 帧。
    m_client->sendInterrupt();
    m_client->sessionBegin();
    const bool sent = m_client->sendTextChat(text);
    m_chatInput->clear();
    m_replyInflight = false;
    m_player->begin();
    appendChatLine(QStringLiteral("[TX] 我: %1").arg(text));
    // 业务条件：TEXT 帧没发出去（没 mid 或刚断线），状态条要如实说，不报「已发送」。
    setStatus(sent ? QStringLiteral("已发送, 等待 AI 回复 ...")
                   : QStringLiteral("未发送: 连接已断开"),
              sent ? Tone::Busy : Tone::Error);
}

// 点「打断」：上行两条中断帧并停本机播放（FB-389）。
void CloudPage::interruptReply()
{
    // 业务条件：未连接时先弹警告，不发帧。
    if (!requireConnected())
    {
        return;
    }
    m_client->sendInterrupt();
    m_player->stopTts();
    m_replyInflight = false;
    appendChatLine(QStringLiteral("-- 已打断 --"));
    setStatus(QStringLiteral("已打断"), Tone::Idle);
}

// 点「保存凭据」：七个输入框写回文件，状态条报结果（FB-383）。
void CloudPage::saveCredentials()
{
    collectCredentials();
    // 业务条件：写文件失败，按源码弹「保存失败」并把原因写在正文。
    if (!saveCredentialsFile())
    {
        showNotice(NoticeKind::Error, QStringLiteral("保存失败"),
                   QStringLiteral("写不了凭据文件: ") + m_credentialsFile);
        return;
    }
    setStatus(QStringLiteral("凭据已保存"), Tone::Idle);
}

// 点「重新加载」：重读凭据文件并整体覆盖输入框（FB-384）。
void CloudPage::reloadCredentials()
{
    settings::loadCredentials(m_credentialsFile, &m_credentials, nullptr);
    fillCredentialInputs();
    refreshBotIdLabel();
    setStatus(QStringLiteral("凭据已重新加载"), Tone::Idle);
}

// 点「清除 botId」：内存、输入框、文件与标签一起清（FB-385）。
void CloudPage::clearBotId()
{
    m_credentials.botId.clear();
    setCredentialText(QStringLiteral("botId"), QString());
    refreshBotIdLabel();
    saveCredentialsFile();
    setStatus(QStringLiteral("botId 已清除, 下次连接自动重新获取"), Tone::Idle);
}

// 折叠或展开凭据区，只切显示，不销毁输入框（FB-380）。
void CloudPage::toggleCredentialArea()
{
    m_credentialVisible = !m_credentialVisible;
    m_credentialFrame->setVisible(m_credentialVisible);
    m_credentialChip->setChecked(m_credentialVisible);
}

// 点「合成」「批量合成」：四类校验后把文本放进队列（FB-412..414）。
void CloudPage::clearCurrentLog()
{
    // 业务条件：当前停在「对话」分页就清对话日志，否则清原始帧日志。
    if (m_logPages->currentIndex() == 0)
    {
        m_chatLog->clear();
        return;
    }
    m_frameLog->clear();
}

// 复制当前日志分页的全部文本到剪贴板。
void CloudPage::copyCurrentLog()
{
    const QString text = (m_logPages->currentIndex() == 0) ? m_chatLog->toPlainText()
                                                           : m_frameLog->toPlainText();
    QApplication::clipboard()->setText(text);
}

// 读合成参数，五类默认回退逐条对齐源码（FB-411）。
void CloudPage::wireClient()
{
    connect(m_client, &transport::JoyCloudClient::logLine, this, &CloudPage::onLogLine);
    connect(m_client, &transport::JoyCloudClient::connectionChanged,
            this, &CloudPage::onConnectionChanged);
    connect(m_client, &transport::JoyCloudClient::tokenReady, this, &CloudPage::onTokenReady);
    connect(m_client, &transport::JoyCloudClient::tokenFailed, this, &CloudPage::onTokenFailed);
    connect(m_client, &transport::JoyCloudClient::txFrame, this, &CloudPage::onTxFrame);
    connect(m_client, &transport::JoyCloudClient::rxFrame, this, &CloudPage::onRxFrame);
    // 二进制帧的原始字节：合成落盘与 TTS 播放都要它（FB-432）。
    connect(m_client, &transport::JoyCloudClient::binaryReceived, this, &CloudPage::onBinaryData);
}

// 构造页面：读凭据、建客户端与两种通道、搭界面、填输入框。
CloudPage::CloudPage(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("cloudPage"));
    // 先用当前配色铺一遍，状态条建好后再由 applyTheme 统一重算一次。
    setStyleSheet(pageStyleSheet());

    m_credentialsFile = paths::appDir() + QLatin1Char('/') + QLatin1String(kCredentialsFileName);
    settings::loadCredentials(m_credentialsFile, &m_credentials, nullptr);

    m_client = new transport::JoyCloudClient(this);
    m_http = new transport::QNetworkHttpTransport(this);
    m_ws = new transport::QWebSocketTransport(this);
    m_client->setHttpTransport(m_http);
    m_client->setWsTransport(m_ws);
    wireClient();

    m_player = new Player();
    m_network = new QNetworkAccessManager(this);
    m_synthTimeout = new QTimer(this);
    m_synthTimeout->setSingleShot(true);
    m_synthTimeout->setInterval(kSynthTimeoutMs);
    connect(m_synthTimeout, &QTimer::timeout, this, &CloudPage::handleSynthTimeout);
    m_bookPingTimer = new QTimer(this);
    m_bookPingTimer->setInterval(kBookPingMs);
    connect(m_bookPingTimer, &QTimer::timeout, this, &CloudPage::bookPingTick);
    m_bookWaitTimer = new QTimer(this);
    m_bookWaitTimer->setInterval(kBookWaitStepMs);
    connect(m_bookWaitTimer, &QTimer::timeout, this, &CloudPage::bookWaitTick);

    QVBoxLayout *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(buildBody(), 1);
    buildStatusBar(layout);

    fillCredentialInputs();
    refreshBotIdLabel();
    m_chatInput->installEventFilter(this);
    // 订阅配色变化：切主题后重算本页 QSS 与状态圆点，不重建控件（FB-439、FB-454）。
    connect(widgets::theme::Theme::instance(), &widgets::theme::Theme::changed,
            this, &CloudPage::applyTheme);
    applyTheme();
    // 业务条件：播放通道不可用（没有 winmm 或没有音频设备），按源码记一条降级提示。
    if (!m_player->available())
    {
        appendChatLine(QStringLiteral("TTS 播放不可用: %1 (没有可用的 Windows 音频通道)")
                           .arg(m_player->error().isEmpty() ? QStringLiteral("winmm 不可用")
                                                            : m_player->error()));
    }
}

// 析构页面：先断开链路、停播，避免关窗口时还留着心跳与下载。
CloudPage::~CloudPage()
{
    m_client->disconnectWss();
    m_player->stopTts();
    m_player->stopBook();
    clearBook();
    delete m_player;
    m_player = nullptr;
}

// ---- 对外接口与测试注入 ---------------------------------------------------

// 换 HTTP 实现（单测注入假实现）。
void CloudPage::setHttpTransport(transport::HttpTransport *http)
{
    m_http = http;
    m_client->setHttpTransport(http);
}

// 换 WS 实现（单测注入假实现）。
void CloudPage::setWsTransport(transport::WsTransport *ws)
{
    m_ws = ws;
    m_client->setWsTransport(ws);
}

// 改凭据文件路径，同时按新文件重读一次。
void CloudPage::setCredentialsFile(const QString &filePath)
{
    m_credentialsFile = filePath;
    settings::loadCredentials(m_credentialsFile, &m_credentials, nullptr);
    fillCredentialInputs();
    refreshBotIdLabel();
}

QString CloudPage::credentialsFile() const
{
    return m_credentialsFile;
}

transport::JoyCloudClient *CloudPage::cloudClient() const
{
    return m_client;
}

bool CloudPage::credentialAreaVisible() const
{
    return m_credentialVisible;
}

QStringList CloudPage::credentialKeys()
{
    QStringList keys;
    for (const CredentialField &field : kCredentialFields)
    {
        keys.append(QString::fromUtf8(field.key));
    }
    return keys;
}

QStringList CloudPage::credentialLabels()
{
    QStringList labels;
    for (const CredentialField &field : kCredentialFields)
    {
        labels.append(QString::fromUtf8(field.label));
    }
    return labels;
}

// 按 key 取凭据输入框：key 与第 i 个字段一致就是第 i 个输入框。
QLineEdit *CloudPage::credentialEntry(const QString &key) const
{
    for (int index = 0; index < m_credentialKeys.size(); ++index)
    {
        // 业务条件：键名对上，返回同下标的输入框。
        if (m_credentialKeys.at(index) == key)
        {
            return m_credentialInputs.at(index);
        }
    }
    return nullptr;
}

// 弹窗出口：默认用 QMessageBox，界面单测覆写它记录文案。
void CloudPage::showNotice(NoticeKind kind, const QString &title, const QString &text)
{
    switch (kind)
    {
    case NoticeKind::Warning:
        QMessageBox::warning(this, title, text);
        break;
    case NoticeKind::Error:
        QMessageBox::critical(this, title, text);
        break;
    default:
        QMessageBox::information(this, title, text);
        break;
    }
}

// 输入框回车发送、Shift+回车换行（FB-387）。
bool CloudPage::eventFilter(QObject *watched, QEvent *event)
{
    // 业务条件：只处理文字输入框的按键，其它控件的事件照常传下去。
    if (watched != m_chatInput || event->type() != QEvent::KeyPress)
    {
        return QWidget::eventFilter(watched, event);
    }
    QKeyEvent *key = static_cast<QKeyEvent *>(event);
    const bool isReturn = key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter;
    // 业务条件：不是回车，或者是 Shift+回车，都按输入框默认行为处理（换行）。
    if (!isReturn || (key->modifiers() & Qt::ShiftModifier) != 0)
    {
        return QWidget::eventFilter(watched, event);
    }
    sendTextChat();
    return true;
}
}