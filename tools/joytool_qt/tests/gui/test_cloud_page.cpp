#include <QComboBox>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>
#include <QStackedWidget>
#include <QTabBar>
#include <QTextEdit>
#include <QVector>

#include "model/settings.h"
#include "pages/cloud/CloudPage.h"
#include "transport/http_transport.h"
#include "transport/ws_client.h"
#include "transport/ws_transport.h"

namespace
{
/* 假 HTTP：记下请求，由测试决定什么时候回什么，全程不起网络。 */
class FakeHttpTransport : public transport::HttpTransport
{
public:
    void post(quint64 requestId, const transport::HttpRequest &request) override
    {
        lastRequest = request;
        lastRequestId = requestId;
        requestCount += 1;
    }

    transport::HttpRequest lastRequest;   // 最近一次请求
    quint64 lastRequestId = 0;            // 最近一次请求号
    int requestCount = 0;                 // 一共发过几次请求
};

/* 假 WS：记下建链地址与发出的文本帧，由测试造 open/close/文本事件。 */
class FakeWsTransport : public transport::WsTransport
{
public:
    void openUrl(const QUrl &url) override
    {
        openedUrl = url;
        openCount += 1;
    }

    void closeSocket() override
    {
        m_open = false;
    }

    bool isSocketOpen() const override
    {
        return m_open;
    }

    bool sendText(const QString &text) override
    {
        sentTexts.append(text);
        return m_open;
    }

    void sendPing() override
    {
    }

    /* 造「链路已连上」。 */
    void makeOpened()
    {
        m_open = true;
        emit opened();
    }

    /* 造一条下行文本帧。 */
    void makeText(const QString &text)
    {
        emit textReceived(text);
    }

    QUrl openedUrl;              // 建链地址
    QVector<QString> sentTexts;  // 发出去的文本帧
    int openCount = 0;           // 建过几次链

private:
    bool m_open = false;         // 假链路是否已连上
};

/* 测试用云页：覆写弹窗出口记录文案，因为模态框会卡住 offscreen 测试。 */
class RecordingCloudPage : public pages::CloudPage
{
public:
    /* 一次弹窗记录。 */
    struct Notice
    {
        NoticeKind kind;   // 弹窗种类
        QString title;     // 标题
        QString text;      // 正文
    };

    using CloudPage::CloudPage;

    QVector<Notice> notices;   // 收到的全部弹窗

protected:
    void showNotice(NoticeKind kind, const QString &title, const QString &text) override
    {
        notices.append(Notice{kind, title, text});
    }
};

/* 有效 botId：32 位小写 hex。 */
const QString kValidBotId = QStringLiteral("0123456789abcdef0123456789abcdef");

/* 取按钮，名字写错时直接崩掉，让用例立刻暴露。 */
QPushButton *button(pages::CloudPage &page, const QString &name)
{
    QPushButton *found = page.findChild<QPushButton *>(name);
    Q_ASSERT(found != nullptr);
    return found;
}

/* 取底部状态条文字。 */
QString statusText(pages::CloudPage &page)
{
    return page.findChild<QLabel *>(QStringLiteral("cloudStatusText"))->text();
}

/* 取某个日志分页的全部文本。 */
QString logText(pages::CloudPage &page, const QString &objectName)
{
    return page.findChild<QPlainTextEdit *>(objectName)->toPlainText();
}

/* 页面上是否有这个文案的标签。 */
bool hasLabelText(pages::CloudPage &page, const QString &text)
{
    for (QLabel *label : page.findChildren<QLabel *>())
    {
        // 业务条件：标签文字与期望完全一致，说明该提示语已经落在界面上。
        if (label->text() == text)
        {
            return true;
        }
    }
    return false;
}

/* 造 getToken 回包：code=0 且带 accessToken。 */
void replyToken(FakeHttpTransport &http)
{
    transport::HttpResponse response;
    response.statusCode = 200;
    response.body = R"({"code":0,"accessToken":"tok-123","expireIn":3600})";
    emit http.responded(http.lastRequestId, response);
}

/* 造 device/register 回包：state=SUCCESS，data 是合法 botId。 */
void replyRegister(FakeHttpTransport &http)
{
    transport::HttpResponse response;
    response.statusCode = 200;
    response.body = QStringLiteral(R"({"state":"SUCCESS","data":"%1"})").arg(kValidBotId).toUtf8();
    emit http.responded(http.lastRequestId, response);
}

/* 走完 getToken → register → 建 WSS → 连上，让页面进入可发帧的状态。 */
void connectPage(RecordingCloudPage &page, FakeHttpTransport &http, FakeWsTransport &ws)
{
    button(page, QStringLiteral("cloudConnectButton"))->click();
    replyToken(http);
    replyRegister(http);
    ws.makeOpened();
}
}

/*
 * JOYINSIDE 页界面单测：用假 HTTP/WS 注入真实 JoyCloudClient，断言请求体字段、
 * 按钮与状态文案、日志内容。对应基线 FB-380..387、391..395、404..414、420..431。
 */
class TestCloudPage : public QObject
{
    Q_OBJECT

private slots:
    void credentialAreaStartsCollapsed();
    void credentialFieldsFollowSourceOrder();
    void saveCredentialsWritesFile();
    void reloadCredentialsOverwritesInputs();
    void clearBotIdEmptiesFileAndLabel();
    void connectRequiresSn();
    void connectFetchesTokenThenWss();
    void rejectsInvalidBotId();
    void notConnectedWarnsOnSendAndInterrupt();
    void enterTriggersSendShiftEnterDoesNot();
    void credentialChangeClearsBotId();
    void synthParamDefaults();
    void synthParamFallbacks();
    void synthGuardsAndQueue();
    void rxEventsUpdateChatLog();
    void hintTextsMatchSource();
};

/* FB-380：凭据区默认折叠，点「显示凭据」后展开。 */
void TestCloudPage::credentialAreaStartsCollapsed()
{
    RecordingCloudPage page;
    QCOMPARE(page.credentialAreaVisible(), false);
    QPushButton *chip = button(page, QStringLiteral("cloudCredentialChip"));
    QCOMPARE(chip->text(), QStringLiteral("显示凭据"));
    chip->click();
    QCOMPARE(page.credentialAreaVisible(), true);
    QCOMPARE(chip->isChecked(), true);
    chip->click();
    QCOMPARE(page.credentialAreaVisible(), false);
}

/* FB-381：七个字段的键名、标签与初值对齐源码；文件缺失时 sn 用内置默认值。 */
void TestCloudPage::credentialFieldsFollowSourceOrder()
{
    QTemporaryDir dir;
    RecordingCloudPage page;
    page.setCredentialsFile(dir.filePath(QStringLiteral("credentials.json")));

    const QStringList keys = pages::CloudPage::credentialKeys();
    QCOMPARE(keys, QStringList({"accessKeyID", "accessKeySecret", "appId", "vendorId", "sn",
                                "botId", "deviceToken"}));
    const QStringList labels = pages::CloudPage::credentialLabels();
    QCOMPARE(labels.at(4), QStringLiteral("sn (设备SN/MAC)"));
    QCOMPARE(labels.at(5), QStringLiteral("botId (自动填)"));
    QCOMPARE(labels.at(6), QStringLiteral("deviceToken (纯JOYINSIDE无来源,留空)"));
    QCOMPARE(page.credentialEntry(QStringLiteral("sn"))->text(), QStringLiteral("010203040506"));
    QCOMPARE(page.findChild<QLabel *>(QStringLiteral("cloudBotIdLabel"))->text(),
             QStringLiteral("botId: 未获取"));
}

/* FB-383：改 sn 后点「保存凭据」，文件与状态条都要跟上。 */
void TestCloudPage::saveCredentialsWritesFile()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("credentials.json"));
    RecordingCloudPage page;
    page.setCredentialsFile(path);
    page.credentialEntry(QStringLiteral("sn"))->setText(QStringLiteral("aabbccddeeff"));
    button(page, QStringLiteral("cloudSaveCredentialsButton"))->click();

    settings::CloudCredentials saved;
    QVERIFY(settings::loadCredentials(path, &saved, nullptr));
    QCOMPARE(saved.sn, QStringLiteral("aabbccddeeff"));
    QCOMPARE(statusText(page), QStringLiteral("凭据已保存"));
}

/* FB-384：手改文件后点「重新加载」，输入框整体覆盖为文件值。 */
void TestCloudPage::reloadCredentialsOverwritesInputs()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("credentials.json"));
    settings::CloudCredentials written = settings::defaultCredentials();
    written.appId = QStringLiteral("999");
    QVERIFY(settings::saveCredentials(path, written, nullptr));

    RecordingCloudPage page;
    page.setCredentialsFile(path);
    page.credentialEntry(QStringLiteral("appId"))->setText(QStringLiteral("stale"));
    button(page, QStringLiteral("cloudReloadCredentialsButton"))->click();
    QCOMPARE(page.credentialEntry(QStringLiteral("appId"))->text(), QStringLiteral("999"));
    QCOMPARE(statusText(page), QStringLiteral("凭据已重新加载"));
}

/* FB-385：清 botId 后输入框、文件与标签一起复位。 */
void TestCloudPage::clearBotIdEmptiesFileAndLabel()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("credentials.json"));
    settings::CloudCredentials written = settings::defaultCredentials();
    written.botId = kValidBotId;
    QVERIFY(settings::saveCredentials(path, written, nullptr));

    RecordingCloudPage page;
    page.setCredentialsFile(path);
    QCOMPARE(page.credentialEntry(QStringLiteral("botId"))->text(), kValidBotId);
    button(page, QStringLiteral("cloudClearBotIdButton"))->click();

    QCOMPARE(page.credentialEntry(QStringLiteral("botId"))->text(), QString());
    QCOMPARE(page.findChild<QLabel *>(QStringLiteral("cloudBotIdLabel"))->text(),
             QStringLiteral("botId: 未获取"));
    QCOMPARE(statusText(page), QStringLiteral("botId 已清除, 下次连接自动重新获取"));
    settings::CloudCredentials saved;
    QVERIFY(settings::loadCredentials(path, &saved, nullptr));
    QCOMPARE(saved.botId, QString());
}

/* FB-391：sn 为空时点连接只弹提示，不发任何 HTTP 请求。 */
void TestCloudPage::connectRequiresSn()
{
    QTemporaryDir dir;
    FakeHttpTransport http;
    FakeWsTransport ws;
    RecordingCloudPage page;
    page.setCredentialsFile(dir.filePath(QStringLiteral("credentials.json")));
    page.setHttpTransport(&http);
    page.setWsTransport(&ws);
    page.credentialEntry(QStringLiteral("sn"))->setText(QString());

    button(page, QStringLiteral("cloudConnectButton"))->click();
    QCOMPARE(page.notices.size(), 1);
    QCOMPARE(page.notices.at(0).kind, pages::CloudPage::NoticeKind::Warning);
    QCOMPARE(page.notices.at(0).text,
             QStringLiteral("请先填 sn (在「显示凭据」里填设备 SN/MAC)"));
    QCOMPARE(http.requestCount, 0);
    QCOMPARE(ws.openCount, 0);
}

/* FB-392、393、396、398、398：无 botId 先取 token 再 register，然后建带签名的 WSS 并发会话开始帧。 */
void TestCloudPage::connectFetchesTokenThenWss()
{
    QTemporaryDir dir;
    FakeHttpTransport http;
    FakeWsTransport ws;
    RecordingCloudPage page;
    page.setCredentialsFile(dir.filePath(QStringLiteral("credentials.json")));
    page.setHttpTransport(&http);
    page.setWsTransport(&ws);

    button(page, QStringLiteral("cloudConnectButton"))->click();
    QCOMPARE(http.requestCount, 1);
    QCOMPARE(http.lastRequest.url.toString(),
             QStringLiteral("https://joyinside.jd.com/auth/getToken"));
    QCOMPARE(http.lastRequest.timeoutMs, 10000);
    const QJsonObject tokenBody = QJsonDocument::fromJson(http.lastRequest.body).object();
    QCOMPARE(tokenBody.value(QStringLiteral("accessVersion")).toString(), QStringLiteral("V2"));
    QCOMPARE(tokenBody.value(QStringLiteral("vendorId")).toString(), QStringLiteral("100294"));
    QVERIFY(tokenBody.contains(QStringLiteral("accessSign")));

    replyToken(http);
    QCOMPARE(http.requestCount, 2);
    QCOMPARE(http.lastRequest.url.toString(),
             QStringLiteral("https://joyinside.jd.com/device/register"));
    const QJsonObject registerBody = QJsonDocument::fromJson(http.lastRequest.body).object();
    QCOMPARE(registerBody.value(QStringLiteral("type")).toString(), QStringLiteral("PHYSICAL_ROBOT"));
    QCOMPARE(registerBody.value(QStringLiteral("name")).toString(), QStringLiteral("JD_AIoT"));
    QVERIFY(registerBody.value(QStringLiteral("deviceId")).toString().startsWith(
        QStringLiteral("010203040506#")));

    replyRegister(http);
    QCOMPARE(page.credentialEntry(QStringLiteral("botId"))->text(), kValidBotId);
    QCOMPARE(page.findChild<QLabel *>(QStringLiteral("cloudBotIdLabel"))->text(),
             QStringLiteral("botId: ") + kValidBotId);
    QCOMPARE(ws.openCount, 1);
    QVERIFY(ws.openedUrl.toString().startsWith(
        QStringLiteral("wss://joyinside.jd.com/soulmate/voiceCall/v4?")));
    QVERIFY(ws.openedUrl.toString().contains(QStringLiteral("accessVersion=V2")));
    QVERIFY(ws.openedUrl.toString().contains(QStringLiteral("botId=") + kValidBotId));

    ws.makeOpened();
    QCOMPARE(button(page, QStringLiteral("cloudConnectButton"))->isEnabled(), false);
    QCOMPARE(button(page, QStringLiteral("cloudConnectButton"))->text(), QStringLiteral("已连接"));
    QVERIFY(logText(page, QStringLiteral("cloudFrameLog"))
                .contains(QStringLiteral("↑ TX [EVENT] CLIENT_VOICE_CHAT_UPDATE")));
    QCOMPARE(ws.sentTexts.size(), 1);
    // FB-391：没有 botId 时先记一句，再走 getToken；取到后按 FB-395 记成功。
    const QString chatLog = logText(page, QStringLiteral("cloudChatLog"));
    QVERIFY(chatLog.contains(QStringLiteral("无 botId, 先获取 Token ...")));
    QVERIFY(chatLog.contains(QStringLiteral("获取 botId 成功: ") + kValidBotId));
}

/* FB-395：botId 不是 32 位小写 hex 时不写文件，只记异常日志。 */
void TestCloudPage::rejectsInvalidBotId()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("credentials.json"));
    FakeHttpTransport http;
    FakeWsTransport ws;
    RecordingCloudPage page;
    page.setCredentialsFile(path);
    page.setHttpTransport(&http);
    page.setWsTransport(&ws);

    button(page, QStringLiteral("cloudConnectButton"))->click();
    replyToken(http);
    transport::HttpResponse response;
    response.statusCode = 200;
    response.body = R"({"state":"SUCCESS","data":"test-bot"})";
    emit http.responded(http.lastRequestId, response);

    QVERIFY(logText(page, QStringLiteral("cloudChatLog"))
                .contains(QStringLiteral("botId 异常 ('test-bot'), 不保存")));
    // 非法 botId 不落盘：整轮连接没有写凭据文件的动作，文件因此不存在。
    QCOMPARE(QFile::exists(path), false);
    QCOMPARE(ws.openCount, 0);
}

/* FB-390：未连接时发送、打断都只弹警告，不产生上行帧。 */
void TestCloudPage::notConnectedWarnsOnSendAndInterrupt()
{
    FakeWsTransport ws;
    RecordingCloudPage page;
    page.setWsTransport(&ws);
    page.findChild<QTextEdit *>(QStringLiteral("cloudChatInput"))->setPlainText(QStringLiteral("你好"));

    button(page, QStringLiteral("cloudSendButton"))->click();
    button(page, QStringLiteral("cloudInterruptButton"))->click();
    QCOMPARE(page.notices.size(), 2);
    for (const RecordingCloudPage::Notice &notice : page.notices)
    {
        QCOMPARE(notice.text, QStringLiteral("未连接, 请先点「连接」"));
    }
    QCOMPARE(ws.sentTexts.size(), 0);
}

/* FB-387：回车触发发送动作，Shift+回车不触发发送（换行交给输入框自己）。 */
void TestCloudPage::enterTriggersSendShiftEnterDoesNot()
{
    RecordingCloudPage page;
    QTextEdit *input = page.findChild<QTextEdit *>(QStringLiteral("cloudChatInput"));
    QVERIFY(input != nullptr);
    QCOMPARE(input->lineWrapMode(), QTextEdit::WidgetWidth);
    input->setPlainText(QStringLiteral("你好"));

    QTest::keyClick(input, Qt::Key_Return, Qt::ShiftModifier);
    QCOMPARE(page.notices.size(), 0);
    QTest::keyClick(input, Qt::Key_Return);
    QCOMPARE(page.notices.size(), 1);
}

/* FB-394：四项凭据变了，再连接时清旧 botId 并在日志里说明。 */
void TestCloudPage::credentialChangeClearsBotId()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("credentials.json"));
    settings::CloudCredentials written = settings::defaultCredentials();
    written.botId = kValidBotId;
    QVERIFY(settings::saveCredentials(path, written, nullptr));

    FakeHttpTransport http;
    FakeWsTransport ws;
    RecordingCloudPage page;
    page.setCredentialsFile(path);
    page.setHttpTransport(&http);
    page.setWsTransport(&ws);
    button(page, QStringLiteral("cloudConnectButton"))->click();
    ws.makeOpened();
    button(page, QStringLiteral("cloudDisconnectButton"))->click();

    page.credentialEntry(QStringLiteral("sn"))->setText(QStringLiteral("112233445566"));
    button(page, QStringLiteral("cloudConnectButton"))->click();
    QVERIFY(logText(page, QStringLiteral("cloudChatLog"))
                .contains(QStringLiteral("检测到凭证变更, 清除旧 botId 重新获取 ...")));
    QCOMPARE(page.credentialEntry(QStringLiteral("botId"))->text(), QString());
    settings::CloudCredentials saved;
    QVERIFY(settings::loadCredentials(path, &saved, nullptr));
    QCOMPARE(saved.botId, QString());
}

/* FB-404..409：合成参数默认值与内置音色表条数。 */
void TestCloudPage::synthParamDefaults()
{
    RecordingCloudPage page;
    QLineEdit *volume = page.findChild<QLineEdit *>(QStringLiteral("cloudVolumeEdit"));
    QLineEdit *speed = page.findChild<QLineEdit *>(QStringLiteral("cloudSpeedEdit"));
    QComboBox *voice = page.findChild<QComboBox *>(QStringLiteral("cloudVoiceCombo"));
    QComboBox *rate = page.findChild<QComboBox *>(QStringLiteral("cloudSampleRateCombo"));
    QComboBox *pitch = page.findChild<QComboBox *>(QStringLiteral("cloudPitchCombo"));
    QComboBox *emotion = page.findChild<QComboBox *>(QStringLiteral("cloudEmotionCombo"));
    QCOMPARE(voice->currentText(), QStringLiteral("小犀 (40228)"));
    QCOMPARE(voice->count(), 113);
    QCOMPARE(volume->text(), QStringLiteral("5"));
    QCOMPARE(speed->text(), QStringLiteral("1.0"));
    QCOMPARE(rate->currentText(), QStringLiteral("16000"));
    QCOMPARE(rate->count(), 4);
    QCOMPARE(pitch->count(), 11);
    QCOMPARE(pitch->currentText(), QStringLiteral("0"));
    QCOMPARE(emotion->currentText(), QStringLiteral("中立 (0)"));
    QCOMPARE(emotion->count(), 7);

    const pages::CloudPage::SynthParams params = page.readSynthParams();
    QCOMPARE(params.voiceId, QStringLiteral("40228"));
    QCOMPARE(params.volume, QStringLiteral("5"));
    QCOMPARE(params.speed, QStringLiteral("1.0"));
    QCOMPARE(params.emotion, QStringLiteral("0"));
    QCOMPARE(params.sampleRate, QStringLiteral("16000"));
}

/* FB-411：空值与非法值的回退规则。 */
void TestCloudPage::synthParamFallbacks()
{
    RecordingCloudPage page;
    page.findChild<QComboBox *>(QStringLiteral("cloudVoiceCombo"))->setCurrentText(QString());
    page.findChild<QComboBox *>(QStringLiteral("cloudEmotionCombo"))->setCurrentText(
        QStringLiteral("abc"));
    page.findChild<QLineEdit *>(QStringLiteral("cloudVolumeEdit"))->setText(QString());
    page.findChild<QLineEdit *>(QStringLiteral("cloudSpeedEdit"))->setText(QString());
    page.findChild<QComboBox *>(QStringLiteral("cloudPitchCombo"))->setCurrentText(
        QStringLiteral("-3"));
    page.findChild<QComboBox *>(QStringLiteral("cloudSampleRateCombo"))->setCurrentText(
        QStringLiteral("24000"));

    const pages::CloudPage::SynthParams params = page.readSynthParams();
    QCOMPARE(params.voiceId, QStringLiteral("40228"));
    QCOMPARE(params.emotion, QStringLiteral("0"));
    QCOMPARE(params.volume, QStringLiteral("5"));
    QCOMPARE(params.speed, QStringLiteral("1.0"));
    QCOMPARE(params.pitch, QStringLiteral("-3"));
    QCOMPARE(params.sampleRate, QStringLiteral("24000"));
}

/* FB-412..414：未连接先警告；连上后空文本提示、单条合成按队列跑完并写「完成」。 */
void TestCloudPage::synthGuardsAndQueue()
{
    QTemporaryDir dir;
    FakeHttpTransport http;
    FakeWsTransport ws;
    RecordingCloudPage page;
    page.setCredentialsFile(dir.filePath(QStringLiteral("credentials.json")));
    page.setHttpTransport(&http);
    page.setWsTransport(&ws);
    QPushButton *synthButton = button(page, QStringLiteral("cloudSynthButton"));

    synthButton->click();
    QCOMPARE(page.notices.size(), 1);
    QCOMPARE(page.notices.at(0).text, QStringLiteral("未连接, 请先点「连接」"));

    connectPage(page, http, ws);
    synthButton->click();
    QCOMPARE(page.notices.size(), 2);
    QCOMPARE(page.notices.at(1).text, QStringLiteral("请输入要合成的文本"));

    page.findChild<QTextEdit *>(QStringLiteral("cloudSynthText"))
        ->setPlainText(QStringLiteral("第一行\n第二行"));
    button(page, QStringLiteral("cloudBatchSynthButton"))->click();
    QCOMPARE(page.notices.size(), 2);
    QCOMPARE(page.findChild<QLabel *>(QStringLiteral("cloudSynthStatus"))->text(),
             QStringLiteral("完成"));
    const QString chatLog = logText(page, QStringLiteral("cloudChatLog"));
    QVERIFY(chatLog.contains(QStringLiteral("批量合成 2 条 ...")));
    QVERIFY(chatLog.contains(QStringLiteral("合成[1]: 第一行")));
    QVERIFY(chatLog.contains(QStringLiteral("合成[2]: 第二行")));
    QVERIFY(chatLog.contains(QStringLiteral("合成完成, 文件目录: ")));
}

/* FB-420..431：下行事件改状态条、追加音色、写对话日志并去重。 */
void TestCloudPage::rxEventsUpdateChatLog()
{
    QTemporaryDir dir;
    FakeHttpTransport http;
    FakeWsTransport ws;
    RecordingCloudPage page;
    page.setCredentialsFile(dir.filePath(QStringLiteral("credentials.json")));
    page.setHttpTransport(&http);
    page.setWsTransport(&ws);
    connectPage(page, http, ws);

    ws.makeText(QStringLiteral(R"({"contentType":"EVENT","content":{"eventType":)"
                               R"("SERVER_VOICE_CHAT_UPDATED"}})"));
    QCOMPARE(statusText(page), QStringLiteral("🟢 会话就绪, 可以发文字了"));

    ws.makeText(QStringLiteral(R"({"contentType":"EVENT","content":{"eventType":"CFG_BOT_EVENT",)"
                               R"("eventData":{"timbre":{"voiceId":"90001","voiceName":"测试音"}}}})"));
    QComboBox *voice = page.findChild<QComboBox *>(QStringLiteral("cloudVoiceCombo"));
    QCOMPARE(voice->count(), 114);
    QCOMPARE(voice->itemText(113), QStringLiteral("测试音 (90001)"));

    const QString sentence = QStringLiteral(R"({"contentType":"EVENT","content":{)"
                                            R"("eventType":"TTS_SENTENCE_START",)"
                                            R"("eventData":{"text":"同一句话"}}})");
    ws.makeText(sentence);
    ws.makeText(sentence);
    QCOMPARE(logText(page, QStringLiteral("cloudChatLog"))
                 .count(QStringLiteral("[RX] AI: 同一句话")), 1);

    ws.makeText(QStringLiteral(R"({"contentType":"EXCEPTION","code":400,"msg":"bad botId"})"));
    QVERIFY(logText(page, QStringLiteral("cloudChatLog"))
                .contains(QStringLiteral("服务端异常: code=400 bad botId")));

    ws.makeText(QStringLiteral(R"({"contentType":"ASR","content":{"text":"喂喂"}})"));
    QVERIFY(logText(page, QStringLiteral("cloudChatLog"))
                .contains(QStringLiteral("[RX] AI(ASR): 喂喂")));

    ws.makeText(QStringLiteral(R"({"contentType":"EVENT","content":{)"
                               R"("eventType":"VOICE_CHAT_EXIT_EVENT"}})"));
    QCOMPARE(statusText(page), QStringLiteral("已连接, 会话已结束"));
    QVERIFY(logText(page, QStringLiteral("cloudChatLog")).contains(QStringLiteral("-- 对话结束 --")));

    // 原始帧分页要留下每一帧的原文与摘要。
    const QString frameLog = logText(page, QStringLiteral("cloudFrameLog"));
    QVERIFY(frameLog.contains(QStringLiteral("↓ RX [EVENT] SERVER_VOICE_CHAT_UPDATED")));
    QVERIFY(frameLog.contains(QStringLiteral("↓ RX [EXCEPTION] ")));
}

/* FB-387、410、419、385：卡头与参数区的固定提示文案逐条对齐源码。 */
void TestCloudPage::hintTextsMatchSource()
{
    RecordingCloudPage page;
    QVERIFY(hasLabelText(page, QStringLiteral("回车发送，Shift+回车换行")));
    QVERIFY(hasLabelText(page, QStringLiteral("换产品时需清除旧 botId 重新获取")));
    QVERIFY(hasLabelText(page, QStringLiteral("结果保存到 mp3/ 目录")));
    QVERIFY(hasLabelText(page, QStringLiteral("批量合成: 每行一条文本, 逐条合成保存")));
    QVERIFY(hasLabelText(page, QStringLiteral("(音调/情绪为官方引擎参数, WS 协议未公开, 可能不生效)")));
    QVERIFY(hasLabelText(page, QStringLiteral("对话=收发摘要，原始帧=报文原文")));
    QVERIFY(hasLabelText(page, QStringLiteral("botId: 未获取")));
    QVERIFY(hasLabelText(page, QStringLiteral("未连接")));
    QVERIFY(hasLabelText(page, QStringLiteral("就绪")));

    QTabBar *tabs = page.findChild<QTabBar *>(QStringLiteral("cloudLogTabs"));
    QCOMPARE(tabs->count(), 2);
    QCOMPARE(tabs->tabText(0), QStringLiteral("对话"));
    QCOMPARE(tabs->tabText(1), QStringLiteral("原始帧"));
    tabs->setCurrentIndex(1);
    QCOMPARE(page.findChild<QStackedWidget *>(QStringLiteral("cloudLogPages"))->currentIndex(), 1);
}

QTEST_MAIN(TestCloudPage)
#include "test_cloud_page.moc"
