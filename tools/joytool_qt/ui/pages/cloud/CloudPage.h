#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QWidget>

#include "model/settings.h"
#include "transport/ws_client.h"

class QComboBox;
class QFile;
class QNetworkAccessManager;
class QNetworkReply;
class QTimer;
class QGridLayout;
class QHBoxLayout;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QStackedWidget;
class QTabBar;
class QTextEdit;
class QVBoxLayout;

namespace transport
{
class HttpTransport;
class WsTransport;
}

namespace pages
{
/*
 * JOYINSIDE 云端页：凭据卡 + 文字对话卡 + TTS 合成卡 + 日志卡（对话/原始帧）。
 * 功能依据：cloud_page.py 全文、joyinside/ 全文、基线 FB-380..438。
 * 逻辑全在 core/transport/ws_client：本页只做输入、状态文字与日志显示，
 * 不自己拼签名、不自己走建链流程；取 token、注册、建 WSS 都调 JoyCloudClient。
 */
class CloudPage : public QWidget
{
    Q_OBJECT

public:
    /* 合成参数，取值规则逐条对齐 cloud_page.py:826-843。 */
    struct SynthParams
    {
        QString voiceId;      // 音色编号，取下拉项括号内的数字
        QString volume;       // 音量文本，空值按 5
        QString pitch;        // 音调文本，空值表示不传（FB-411 裁决）
        QString speed;        // 语速文本，空值按 1.0
        QString emotion;      // 情绪编号，取下拉项括号内的数字；空值表示不传（FB-411 裁决）
        QString sampleRate;   // 采样率文本，直接取下拉值
    };

    /* 弹窗种类，对应 Python 的 showinfo / showwarning / showerror。 */
    enum class NoticeKind
    {
        Info,
        Warning,
        Error
    };

    explicit CloudPage(QWidget *parent = nullptr);
    ~CloudPage() override;

    /* 注入 HTTP 实现（单测用假实现）；不接管所有权，默认是自己建的 QNetworkHttpTransport。 */
    void setHttpTransport(transport::HttpTransport *http);
    /* 注入 WS 实现（单测用假实现）；不接管所有权，默认是自己建的 QWebSocketTransport。 */
    void setWsTransport(transport::WsTransport *ws);
    /* 改凭据文件路径（单测指到临时文件）；默认是数据目录下的 credentials.json。 */
    void setCredentialsFile(const QString &filePath);
    QString credentialsFile() const;
    /* 云端客户端，单测用它造 token 回包与链路事件。 */
    transport::JoyCloudClient *cloudClient() const;
    /* 凭据区是否展开；默认折叠（FB-380）。 */
    bool credentialAreaVisible() const;
    /* 七个凭据键名，顺序即界面上的顺序（FB-381）。 */
    static QStringList credentialKeys();
    /* 七个凭据字段的显示标签，顺序与 credentialKeys 一致（FB-381）。 */
    static QStringList credentialLabels();
    /* 按 key 取输入框，key 不在七项内返回 nullptr。 */
    QLineEdit *credentialEntry(const QString &key) const;
    /* 音色下拉项文本："中文名 (编号)"，定义在 CloudPageTimbres.cpp（第 3 个翻译单元）。 */
    static QString timbreLabel(const QString &voiceId, const QString &voiceName);
    /* 113 条内置音色表拼成的下拉项，定义在 CloudPageTimbres.cpp。 */
    static const QStringList &timbreLabels();
    /* 读当前合成参数，规则同源码（FB-411）。 */
    SynthParams readSynthParams() const;
    /* 单测用：把合成/试听的落盘目录指到临时目录；空串表示回到 <数据目录>/mp3。 */
    void setMp3Directory(const QString &directory);

protected:
    /* 弹窗出口：默认开 QMessageBox；界面单测覆写它记录文案，因为模态框会卡住测试。 */
    virtual void showNotice(NoticeKind kind, const QString &title, const QString &text);
    /* 输入框回车发送、Shift+回车换行（FB-387）。 */
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    /* 底部状态条的语气，决定状态点颜色。 */
    enum class Tone
    {
        Idle,
        Ok,
        Busy,
        Error
    };

    /* 一行云端事件处理表项：事件名与它的处理函数。 */
    struct EventHandler
    {
        const char                       *eventType;  // EVENT 帧里的 eventType
        void (CloudPage::*handler)(const QJsonObject &eventData);  // 对应处理函数
    };

    // ---- 小工具 ----
/*
 * TTS 与播书共用的播放通道：边收边写临时 mp3，攒够阈值才开播（对齐 cloud_page.py:191-300 的 TtsPlayer）。
 * 播放器不可用时 available() 为假，调用方按 Python「pygame 不可用」的文案降级，不影响落盘。
 */
struct Player
{
    /* 开新一轮 TTS：清缓冲、换临时文件。 */
    void begin();
    /* 收一段音频：追加写文件，攒够阈值且还没开播就开播。 */
    void feed(const QByteArray &data);
    /* 兜底播放：已在播返回真；已播过或没数据返回假（不重启，避免开头重复）。 */
    bool play();
    /* 停掉 TTS 播放。 */
    void stopTts();
    /* 播一个 mp3 文件（试听、有声书）。 */
    bool playFile(const QString &path);
    /* 播有声书：用另一个 MCI 别名，不被 TTS 顶替。 */
    bool playBook(const QString &path);
    /* 有声书是否还在播。 */
    bool bookPlaying() const;
    /* 本机是否有声音在放（TTS 或书）。 */
    bool busy() const;
    /* 停掉有声书播放。 */
    void stopBook();

    bool available() const;
    QString error() const
    {
        return m_error;
    }
    int bufferedKb() const
    {
        return m_buffer.size() / 1024;
    }
    bool ttsWasPlaying() const
    {
        return m_ttsPlayed;
    }
    void resetTtsFlag()
    {
        m_ttsPlayed = false;
    }
    QString ttsPath() const
    {
        return m_ttsPath;
    }

    QByteArray m_buffer;      // 本轮收集到的 mp3 字节
    QString m_ttsPath;        // 本轮临时文件路径
    bool m_started = false;   // 本轮是否已经开播（防 EOF 重启重复开头）
    bool m_ttsPlayed = false; // 本轮 TTS 是否真的播过（判书是否被顶替）
    QString m_error;          // 最近一次失败原因
};

    /* 当前有声书参数：状态机里读写（FB-433..438）。 */
    struct BookState
    {
        QString bookId;              // 书号
        QString chapterId;           // 章节号
        QString url;                 // 章节音频地址
        bool    includeTts = true;   // 是否先等前导 TTS
        bool    started = false;     // 是否已经上行过 AUDIO_BOOK_PLAY
    };
    /* 等本机播放空闲的用途，决定空闲后做什么。 */
    enum class BookWaitPurpose
    {
        BeforeStart,   // 等前导 TTS 播完再开始放书
        AfterBargeIn   // 书被 TTS 顶替后等 TTS 播完再从头重放
    };
    /* 取 <数据目录>/mp3，合成结果的落盘目录。 */
    QString mp3Dir() const;
    /* 按日志上限裁剪，只留最近的行（LOG_MAX_LINES / MAX_VIEW_LINES）。 */
    void appendLog(QPlainTextEdit *view, const QString &line);
    /* 往对话日志写一行（不带等级前缀，同源码）。 */
    void appendChatLine(const QString &text);
    /* 往原始帧日志写一行带等级前缀的文本。 */
    void appendFrameLine(const QString &level, const QString &text);
    /* 往原始帧日志写「方向 + 帧类型 + 摘要 + 原文」四段。 */
    void appendFrameRecord(const QString &direction, const QString &contentType,
                           const QString &summary, const QString &raw);
    /* 更新底部状态文字与状态点颜色。 */
    void setStatus(const QString &text, Tone tone);
    /* 按 tone 取主题 token 重刷状态圆点（切配色后也要重刷）。 */
    void applyStatusDot(Tone tone);
    /* 按当前配色重算页面 QSS 与状态圆点；构造时与 Theme::changed 各调一次。 */
    void applyTheme();
    /* 日志分页切换：0 对话、1 原始帧。 */
    void showLogTab(int index);

    // ---- 凭据状态 ----
    /* 把七个输入框的值写回内存凭据（一律去首尾空格）。 */
    void collectCredentials();
    /* 把内存凭据写进凭据文件；写不进去返回假。 */
    bool saveCredentialsFile();
    /* 用内存凭据整体覆盖七个输入框。 */
    void fillCredentialInputs();
    /* 改一个输入框的文本，按 key 定位。 */
    void setCredentialText(const QString &key, const QString &value);
    /* 把 botId 标签刷成「botId: X」或「botId: 未获取」。 */
    void refreshBotIdLabel();
    /* 四项凭据指纹，用来判断旧 botId 是否该清。 */
    QString credentialFingerprint() const;
    /* 把本页的凭据结构体转成 core 的云端凭据。 */
    transport::JoyCredentials toJoyCredentials() const;
    /* 指纹变了就清旧 botId 并写回文件（FB-394）。 */
    void clearStaleBotId();

    // ---- 界面搭建 ----
    /* 页面主体：上半控制区 + 下半日志区。 */
    QWidget *buildBody();
    /* 控制区滚动容器，里面放三张卡。 */
    QWidget *buildControlsArea();
    /* 一张卡的外壳，bodyLayout 是给它塞内容的纵排。 */
    QWidget *buildCard(const QString &objectName, QVBoxLayout **bodyLayout);
    QLabel *makeTitleLabel(const QString &text);
    QLabel *makeHintLabel(const QString &text);
    QLabel *makeFieldLabel(const QString &text);
    QPlainTextEdit *makeLogView(const QString &objectName, QWidget *parent);
    QLineEdit *makeParamEntry(QWidget *parent, const QString &objectName, const QString &text);
    QWidget *buildCredentialCard();
    QWidget *buildCredentialBody(QWidget *parent);
    QHBoxLayout *buildCredentialActions(QWidget *parent);
    QWidget *buildChatCard();
    QHBoxLayout *buildConnectRow(QWidget *parent);
    QWidget *buildSynthCard();
    QHBoxLayout *buildSynthActions(QWidget *parent);
    QGridLayout *buildSynthParams(QWidget *parent);
    /* 参数区第一行：音色、音量、语速、采样率。 */
    void addTimbreRow(QGridLayout *grid, QWidget *parent);
    /* 参数区第二行：音调、情绪与引擎参数说明。 */
    void addEmotionRow(QGridLayout *grid, QWidget *parent);
    QWidget *buildLogCard();
    /* 日志卡的表头与分页标签行。 */
    void buildLogTabRow(QWidget *card, QVBoxLayout *body);
    void buildStatusBar(QVBoxLayout *pageLayout);

    // ---- 连接流程 ----
    /* 点「连接」：校验 sn、必要时清旧 botId、无 botId 先取 token（FB-391、FB-394）。 */
    void connectCloud();
    /* 点「断开」。 */
    void disconnectCloud();
    /* 按当前凭据建 WSS（FB-396）。 */
    void startWss();
    /* 连接流程收尾：放开按钮，避免卡在「连接中」。 */
    void finishConnecting();
    /* 未连接时统一警告并返回假（FB-390）。 */
    bool requireConnected();
    /* 把客户端信号接到本页。 */
    void wireClient();
    /* 下行二进制帧：合成中进本条缓冲，否则交播放通道（FB-432）。 */
    void onBinaryData(const QByteArray &bytes);

    // ---- 对话与合成动作 ----
    /* 点「发送」（FB-388）。 */
    void sendTextChat();
    /* 点「打断」（FB-389）。 */
    void interruptReply();
    /* 保存 / 重新加载 / 清除 botId 三个凭据动作（FB-383..385）。 */
    void saveCredentials();
    void reloadCredentials();
    void clearBotId();
    /* 折叠或展开凭据区（FB-380）。 */
    void toggleCredentialArea();
    /* 点「合成」和「批量合成」（FB-412..414）。 */
    void beginSynth(bool batch);
    /* 把合成文本装进队列；批量切完没有有效行时提示并返回假。 */
    bool fillSynthQueue(const QString &text, bool batch);
    /* 合成参数校验（FB-411 裁决）：任数值字段非空且不是数字就中断并提示，返回 false。 */
    bool validateSynthParams();
    /* 推进合成队列，队列空时写「完成」（FB-413）。 */
    void startNextSynth();
    /* 记一条合成开始的日志与状态文字（FB-415/418）。 */
    void logSynthStart();
    /* 发语音配置帧与合成帧；返回假表示没发出去。 */
    bool sendSynthFrames();
    /* 当前条收尾：有音频就落盘，然后推进队列（FB-416/417）。 */
    void finishCurrentSynth();
    /* 5 秒没有新音频帧的兜底收尾（FB-417）。 */
    void handleSynthTimeout();
    /* 合成结果文件名：按 cloud_page.py:46 清洗并处理同名（FB-416）。 */
    QString synthOutputPath(const QString &text) const;
    /* 点「试听」。 */
    void previewLastSynth();
    /* 清空 / 复制当前日志分页。 */
    void clearCurrentLog();
    void copyCurrentLog();

    // ---- 下行事件 ----
    void onLogLine(const QString &level, const QString &text);
    void onConnectionChanged(bool connected);
    void onTokenReady(const QString &accessToken, const QString &botId);
    void onTokenFailed(const QString &error);
    void onTxFrame(const QString &contentType, const QString &summary, const QString &rawJson);
    void onRxFrame(const QString &contentType, const QString &summary, const QString &rawJson);
    /* 解析下行原文并按 contentType 分派（FB-420..433）。 */
    void handleChatEvent(const QString &contentType, const QJsonObject &root);
    /* EVENT 帧按事件名查表分派。 */
    void dispatchCloudEvent(const QString &eventType, const QJsonObject &eventData);
    /* 非 EVENT 帧：EXCEPTION / ASR / AGENT / AUDIO_BOOK（FB-429..433）。 */
    void handleContentType(const QString &contentType, const QJsonObject &content,
                           const QJsonObject &root);
    /* 事件处理函数，顺序与 dispatchCloudEvent 里的表一致。 */
    void onServerVoiceChatUpdated(const QJsonObject &eventData);
    void onCfgBotEvent(const QJsonObject &eventData);
    void onCallAgentStart(const QJsonObject &eventData);
    void onTtsSentenceStart(const QJsonObject &eventData);
    void onTtsComplete(const QJsonObject &eventData);
    void onReplyComplete(const QJsonObject &eventData);
    void onCallAgentInterrupted(const QJsonObject &eventData);
    void onInterrupt(const QJsonObject &eventData);
    void onVoiceChatExit(const QJsonObject &eventData);
    void onEmptyContent(const QJsonObject &eventData);
    /* 有声书下发事件（FB-433）。 */
    void handleBookEvent(const QString &eventType, const QJsonObject &eventData);
    /* 开始播书：上行 AUDIO_BOOK_PLAY 并起下载（FB-434）。 */
    void startBook();
    /* 拉章节音频到临时文件（FB-435）。 */
    void startBookDownload();
    void onBookDownloadFinished();
    /* 等本机播放空闲后开始放书（FB-435）。 */
    void waitForTtsIdle(BookWaitPurpose purpose);
    void beginBookPlayback();
    /* 播书期间每秒 PING，播完或被打断时收尾（FB-436/437）。 */
    void bookPingTick();
    /* 等本机播放空闲的轮询回调（100 毫秒一拍）。 */
    void bookWaitTick();
    void finishBookNaturally();
    /* 停止播书（FB-438）。 */
    void stopBook();
    /* 清掉当前书参数与定时器，不动上行帧。 */
    void clearBook();
    /* AI 文本统一入口，同文去重（FB-423）。 */
    void showAiText(const QString &text);
    /* 把服务端下发的音色追加进下拉（FB-421）。 */
    void appendTimbreOption(const QString &voiceId, const QString &voiceName);

    // ---- 状态 ----
    settings::CloudCredentials m_credentials;      // 当前凭据，与凭据文件一致
    QString m_credentialsFile;                     // 凭据文件完整路径
    transport::JoyCloudClient *m_client = nullptr; // 云端客户端，本页的子对象
    transport::HttpTransport *m_http = nullptr;    // 当前 HTTP 实现，不接管所有权
    transport::WsTransport *m_ws = nullptr;        // 当前 WS 实现，不接管所有权
    QStringList m_credentialKeys;                  // 凭据键名，与输入框同序
    bool m_connecting = false;                     // 一键连接流程进行中，防重入
    bool m_chatReady = false;                      // 收到 SERVER_VOICE_CHAT_UPDATED 才算会话就绪
    bool m_replyInflight = false;                  // 有在途 TTS 回复，打断提示用
    QString m_lastConnKey;                         // 上次连接的四项凭据指纹
    bool m_hasLastConnKey = false;                 // 是否已经有上次连接的指纹
    QString m_lastAiText;                          // AI 文本去重用的上一条
    bool m_credentialVisible = false;              // 凭据区是否展开
    Tone m_statusTone = Tone::Idle;                // 最近一次状态语气，切配色后按它重刷圆点
    bool m_synthActive = false;                    // 合成进行中，防重入与收尾判据
    QStringList m_synthQueue;                      // 批量合成队列，待发文本
    QString m_synthCurrentText;                    // 当前这一条的文本，日志里截断显示
    QString m_lastSynthPath;                       // 最近一次合成结果的路径，试听用
    int m_synthSeq = 0;                            // 当前第几条，从 1 起

    QLabel *m_statusText = nullptr;                // 底部状态文字
    QLabel *m_statusDot = nullptr;                 // 底部状态点
    QLabel *m_botIdLabel = nullptr;                // 凭据卡头的 botId 标签
    QPushButton *m_credentialChip = nullptr;       // 「显示凭据」折叠开关
    QWidget *m_credentialFrame = nullptr;          // 折叠区：7 个输入框与动作按钮
    QLabel *m_linkPill = nullptr;                  // 对话卡里的链路状态
    QPushButton *m_connectButton = nullptr;        // 「连接」
    QPushButton *m_interruptButton = nullptr;      // 「打断」
    QPushButton *m_sendButton = nullptr;           // 「发送」
    QTextEdit *m_chatInput = nullptr;              // 文字输入框，3 行高、按词换行
    QPlainTextEdit *m_chatLog = nullptr;           // 对话日志
    QPlainTextEdit *m_frameLog = nullptr;          // 原始帧日志
    QTabBar *m_logTabs = nullptr;                  // 日志分页标签
    QStackedWidget *m_logPages = nullptr;          // 日志分页内容
    QTextEdit *m_synthText = nullptr;              // 合成文本框
    QLabel *m_synthStatus = nullptr;               // 合成动作行右侧的状态文字
    QComboBox *m_voiceCombo = nullptr;             // 音色下拉
    QComboBox *m_sampleRateCombo = nullptr;        // 采样率下拉
    QComboBox *m_pitchCombo = nullptr;             // 音调下拉
    QComboBox *m_emotionCombo = nullptr;           // 情绪下拉
    QLineEdit *m_volumeEdit = nullptr;             // 音量输入框
    QLineEdit *m_speedEdit = nullptr;              // 语速输入框
    QVector<QLineEdit *> m_credentialInputs;       // 七个凭据输入框，与 m_credentialKeys 同序
    QString m_mp3DirOverride;                      // 单测把落盘目录指到临时目录，空表示用数据目录
    Player *m_player = nullptr;                    // TTS 与播书共用的播放通道
    QByteArray m_synthBuffer;                      // 当前这一条的 mp3 字节
    QTimer *m_synthTimeout = nullptr;              // 合成 5 秒无音频兜底
    QNetworkAccessManager *m_network = nullptr;    // 章节音频下载
    QNetworkReply *m_bookReply = nullptr;          // 正在下载的章节音频
    QFile *m_bookFile = nullptr;                   // 章节音频写入的临时文件
    QString m_bookTempPath;                        // 章节音频临时路径
    BookState m_book;                              // 当前书参数
    QTimer *m_bookPingTimer = nullptr;             // 播书期间每秒 PING
    QTimer *m_bookWaitTimer = nullptr;             // 等本机播放空闲的轮询（100 毫秒）
    BookWaitPurpose m_bookWaitPurpose = BookWaitPurpose::BeforeStart;  // 等空闲之后做什么
    int m_bookWaitTicks = 0;                       // 已经等了几拍，用来封顶
};
}
