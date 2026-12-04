#include <QComboBox>
#include <QFile>
#include <QFileInfo>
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

    /* 造一条下行二进制帧（合成 mp3 与 TTS 音频都走它）。 */
    void makeBinary(const QByteArray &data)
    {
        emit binaryReceived(data);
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
    void sendTextChatSendsFourFrames();
    void interruptSendsTwoFrames();
    void synthSendsConfigThenSynthesisFrames();
    void synthRejectsNonNumericParams();
    void synthAudioLandsInMp3WithCleanName();
    void bookPlayAndStopSendFrames();
    void synthTimeoutEndsCurrentItem();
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
    /* 第一条已经发出去，状态是「合成中 1: ...」，等音频回来才收尾 */
    QCOMPARE(page.findChild<QLabel *>(QStringLiteral("cloudSynthStatus"))->text(),
             QStringLiteral("合成中 1: 第一行 ..."));
    const QString chatLog = logText(page, QStringLiteral("cloudChatLog"));
    QVERIFY(chatLog.contains(QStringLiteral("批量合成 2 条 ...")));
    QVERIFY(chatLog.contains(QStringLiteral("合成[1]: 第一行")));

    /* 每条都喂一段音频 + TTS_COMPLETE 收尾，队列跑完后状态写「完成」 */
    page.setMp3Directory(dir.filePath(QStringLiteral("mp3")));
    for (int round = 0; round < 2; ++round)
    {
        ws.makeBinary(QByteArray(2048, 'm'));
        ws.makeText(QStringLiteral(R"({"contentType":"EVENT","content":{)"
                                   R"("eventType":"TTS_COMPLETE"}})"));
    }
    QCOMPARE(page.findChild<QLabel *>(QStringLiteral("cloudSynthStatus"))->text(),
             QStringLiteral("完成"));
    QVERIFY(logText(page, QStringLiteral("cloudChatLog"))
                .contains(QStringLiteral("合成[2]: 第二行")));
    QVERIFY(logText(page, QStringLiteral("cloudChatLog"))
                .contains(QStringLiteral("合成完成, 文件目录: ")));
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

/* FB-388：点「发送」按 AUDIO_FINISH → INTERRUPT → VOICE_CHAT_UPDATE → TEXT 四条顺序上行。 */
void TestCloudPage::sendTextChatSendsFourFrames()
{
    QTemporaryDir dir;
    FakeHttpTransport http;
    FakeWsTransport ws;
    RecordingCloudPage page;
    page.setCredentialsFile(dir.filePath(QStringLiteral("credentials.json")));
    page.setHttpTransport(&http);
    page.setWsTransport(&ws);
    connectPage(page, http, ws);
    QCOMPARE(ws.sentTexts.size(), 1); /* 会话开始帧 */

    QTextEdit *input = page.findChild<QTextEdit *>(QStringLiteral("cloudChatInput"));
    input->setPlainText(QStringLiteral("你好"));
    button(page, QStringLiteral("cloudSendButton"))->click();

    QCOMPARE(ws.sentTexts.size(), 5);
    const QJsonObject finish = QJsonDocument::fromJson(ws.sentTexts.at(1).toUtf8()).object();
    QCOMPARE(finish.value(QStringLiteral("content")).toObject()
                 .value(QStringLiteral("eventType")).toString(),
             QStringLiteral("CLIENT_AUDIO_FINISH"));
    const QJsonObject interrupt = QJsonDocument::fromJson(ws.sentTexts.at(2).toUtf8()).object();
    QCOMPARE(interrupt.value(QStringLiteral("content")).toObject()
                 .value(QStringLiteral("eventType")).toString(),
             QStringLiteral("CLIENT_INTERRUPT"));
    const QJsonObject session = QJsonDocument::fromJson(ws.sentTexts.at(3).toUtf8()).object();
    QCOMPARE(session.value(QStringLiteral("content")).toObject()
                 .value(QStringLiteral("eventType")).toString(),
             QStringLiteral("CLIENT_VOICE_CHAT_UPDATE"));
    const QJsonObject text = QJsonDocument::fromJson(ws.sentTexts.at(4).toUtf8()).object();
    QCOMPARE(text.value(QStringLiteral("contentType")).toString(), QStringLiteral("TEXT"));
    QCOMPARE(text.value(QStringLiteral("content")).toObject()
                 .value(QStringLiteral("input")).toString(),
             QStringLiteral("你好"));
    /* TEXT 用新的 mid，和会话帧的 mid 不是一个 */
    QVERIFY(text.value(QStringLiteral("mid")).toString()
            != session.value(QStringLiteral("mid")).toString());

    QCOMPARE(input->toPlainText(), QString());
    QVERIFY(logText(page, QStringLiteral("cloudChatLog")).contains(QStringLiteral("[TX] 我: 你好")));
    QCOMPARE(statusText(page), QStringLiteral("已发送, 等待 AI 回复 ..."));
}

/* FB-389：点「打断」上行两条中断帧、写日志并把状态改成「已打断」。 */
void TestCloudPage::interruptSendsTwoFrames()
{
    QTemporaryDir dir;
    FakeHttpTransport http;
    FakeWsTransport ws;
    RecordingCloudPage page;
    page.setCredentialsFile(dir.filePath(QStringLiteral("credentials.json")));
    page.setHttpTransport(&http);
    page.setWsTransport(&ws);
    connectPage(page, http, ws);

    button(page, QStringLiteral("cloudInterruptButton"))->click();
    QCOMPARE(ws.sentTexts.size(), 3);
    const QJsonObject finish = QJsonDocument::fromJson(ws.sentTexts.at(1).toUtf8()).object();
    QCOMPARE(finish.value(QStringLiteral("content")).toObject()
                 .value(QStringLiteral("eventType")).toString(),
             QStringLiteral("CLIENT_AUDIO_FINISH"));
    const QJsonObject interrupt = QJsonDocument::fromJson(ws.sentTexts.at(2).toUtf8()).object();
    QCOMPARE(interrupt.value(QStringLiteral("content")).toObject()
                 .value(QStringLiteral("eventType")).toString(),
             QStringLiteral("CLIENT_INTERRUPT"));
    QVERIFY(logText(page, QStringLiteral("cloudChatLog")).contains(QStringLiteral("-- 已打断 --")));
    QCOMPARE(statusText(page), QStringLiteral("已打断"));
}

/* FB-402/415：合成先发语音配置帧（采样率字符串、音量语速数字），再发合成帧（pitch/emotion）。 */
void TestCloudPage::synthSendsConfigThenSynthesisFrames()
{
    QTemporaryDir dir;
    FakeHttpTransport http;
    FakeWsTransport ws;
    RecordingCloudPage page;
    page.setCredentialsFile(dir.filePath(QStringLiteral("credentials.json")));
    page.setHttpTransport(&http);
    page.setWsTransport(&ws);
    page.setMp3Directory(dir.filePath(QStringLiteral("mp3")));
    connectPage(page, http, ws);

    page.findChild<QTextEdit *>(QStringLiteral("cloudSynthText"))
        ->setPlainText(QStringLiteral("第一句"));
    button(page, QStringLiteral("cloudSynthButton"))->click();
    QCOMPARE(ws.sentTexts.size(), 3);

    const QJsonObject config = QJsonDocument::fromJson(ws.sentTexts.at(1).toUtf8()).object();
    QCOMPARE(config.value(QStringLiteral("content")).toObject()
                 .value(QStringLiteral("eventType")).toString(),
             QStringLiteral("CLIENT_VOICE_CHAT_UPDATE"));
    const QJsonObject audio = config.value(QStringLiteral("content")).toObject()
                                  .value(QStringLiteral("eventData")).toObject()
                                  .value(QStringLiteral("audio")).toObject();
    QCOMPARE(audio.value(QStringLiteral("output")).toObject()
                 .value(QStringLiteral("codec")).toString(),
             QStringLiteral("mp3"));
    /* 采样率在源码里是字符串（joyinside_client.py:354），不能写成数字 */
    QCOMPARE(audio.value(QStringLiteral("output")).toObject()
                 .value(QStringLiteral("sampleRate")).toString(),
             QStringLiteral("16000"));
    const QJsonObject timbre = audio.value(QStringLiteral("timbre")).toObject();
    QCOMPARE(timbre.value(QStringLiteral("voiceId")).toString(), QStringLiteral("40228"));
    QCOMPARE(timbre.value(QStringLiteral("voiceSpeed")).toDouble(), 1.0);
    QCOMPARE(timbre.value(QStringLiteral("voiceVolume")).toDouble(), 5.0);

    const QJsonObject synth = QJsonDocument::fromJson(ws.sentTexts.at(2).toUtf8()).object();
    QCOMPARE(synth.value(QStringLiteral("content")).toObject()
                 .value(QStringLiteral("eventType")).toString(),
             QStringLiteral("CLIENT_INPUT_TEXT_TO_SPEECH"));
    const QJsonObject data = synth.value(QStringLiteral("content")).toObject()
                                 .value(QStringLiteral("eventData")).toObject();
    QCOMPARE(data.value(QStringLiteral("text")).toString(), QStringLiteral("第一句"));
    QCOMPARE(data.value(QStringLiteral("pitch")).toDouble(), 0.0);
    QCOMPARE(data.value(QStringLiteral("emotion")).toString(), QStringLiteral("0"));
}

/* FB-411 裁决：任数值参数不是数字 → 中断本轮并提示，不下发任何帧（不再静默按 0 下发）。 */
void TestCloudPage::synthRejectsNonNumericParams()
{
    QTemporaryDir dir;
    FakeHttpTransport http;
    FakeWsTransport ws;
    RecordingCloudPage page;
    page.setCredentialsFile(dir.filePath(QStringLiteral("credentials.json")));
    page.setHttpTransport(&http);
    page.setWsTransport(&ws);
    page.setMp3Directory(dir.filePath(QStringLiteral("mp3")));
    connectPage(page, http, ws);
    const int framesAfterConnect = ws.sentTexts.size();

    QTextEdit *text = page.findChild<QTextEdit *>(QStringLiteral("cloudSynthText"));
    QLineEdit *volume = page.findChild<QLineEdit *>(QStringLiteral("cloudVolumeEdit"));
    QLineEdit *speed = page.findChild<QLineEdit *>(QStringLiteral("cloudSpeedEdit"));
    QComboBox *pitch = page.findChild<QComboBox *>(QStringLiteral("cloudPitchCombo"));
    QComboBox *emotion = page.findChild<QComboBox *>(QStringLiteral("cloudEmotionCombo"));
    text->setPlainText(QStringLiteral("第一句"));

    /* 四个数值全空：按默认值发（音量 5、语速 1.0），音调与情绪不传。 */
    volume->clear();
    speed->clear();
    pitch->setCurrentIndex(-1);
    emotion->setCurrentText(QString());
    button(page, QStringLiteral("cloudSynthButton"))->click();
    QCOMPARE(ws.sentTexts.size(), framesAfterConnect + 2);
    const QJsonObject emptyConfig = QJsonDocument::fromJson(
        ws.sentTexts.at(framesAfterConnect).toUtf8()).object();
    const QJsonObject emptyTimbre = emptyConfig.value(QStringLiteral("content")).toObject()
                                        .value(QStringLiteral("eventData")).toObject()
                                        .value(QStringLiteral("audio")).toObject()
                                        .value(QStringLiteral("timbre")).toObject();
    QCOMPARE(emptyTimbre.value(QStringLiteral("voiceVolume")).toDouble(), 5.0);
    QCOMPARE(emptyTimbre.value(QStringLiteral("voiceSpeed")).toDouble(), 1.0);
    const QJsonObject emptySynth = QJsonDocument::fromJson(
        ws.sentTexts.at(framesAfterConnect + 1).toUtf8()).object();
    const QJsonObject emptyData = emptySynth.value(QStringLiteral("content")).toObject()
                                      .value(QStringLiteral("eventData")).toObject();
    QVERIFY2(!emptyData.contains(QStringLiteral("pitch")), "音调空表示不传");
    QVERIFY2(!emptyData.contains(QStringLiteral("emotion")), "情绪空表示不传");
    /* 喂一段音频让这一条收尾，否则下一轮会被「合成进行中」挡住。 */
    ws.makeBinary(QByteArray(1024, 'm'));
    ws.makeText(QStringLiteral(R"({"contentType":"EVENT","content":{)"
                                R"("eventType":"TTS_COMPLETE"}})"));

    /* 音量填 abc：一帧都不发，提示里点名「音量」。 */
    volume->setText(QStringLiteral("abc"));
    button(page, QStringLiteral("cloudSynthButton"))->click();
    QCOMPARE(ws.sentTexts.size(), framesAfterConnect + 2);
    QVERIFY(!page.notices.isEmpty());
    QVERIFY2(page.notices.last().text.contains(QStringLiteral("音量")),
             qPrintable(page.notices.last().text));
    QVERIFY(page.findChild<QLabel *>(QStringLiteral("cloudSynthStatus"))->text()
                .contains(QStringLiteral("音量")));
    QVERIFY(logText(page, QStringLiteral("cloudChatLog")).contains(QStringLiteral("音量")));

    /* 语速填 fast 同样拦住。 */
    volume->setText(QStringLiteral("8"));
    speed->setText(QStringLiteral("fast"));
    button(page, QStringLiteral("cloudSynthButton"))->click();
    QCOMPARE(ws.sentTexts.size(), framesAfterConnect + 2);
    QVERIFY2(page.notices.last().text.contains(QStringLiteral("语速")),
             qPrintable(page.notices.last().text));

    /* 情绪填 abc 也拦住。 */
    speed->setText(QStringLiteral("1.0"));
    emotion->setCurrentText(QStringLiteral("abc"));
    button(page, QStringLiteral("cloudSynthButton"))->click();
    QCOMPARE(ws.sentTexts.size(), framesAfterConnect + 2);
    QVERIFY2(page.notices.last().text.contains(QStringLiteral("情绪")),
             qPrintable(page.notices.last().text));

    /* 合法值照旧：配置帧 + 合成帧两帧，pitch/emotion 按输入带出去；超范围值原样下发（不做范围校验）。 */
    volume->setText(QStringLiteral("12.5"));
    speed->setText(QStringLiteral("3"));
    pitch->setCurrentText(QStringLiteral("2"));
    emotion->setCurrentText(QStringLiteral("高兴 (1)"));
    button(page, QStringLiteral("cloudSynthButton"))->click();
    QCOMPARE(ws.sentTexts.size(), framesAfterConnect + 4);
    const QJsonObject config = QJsonDocument::fromJson(
        ws.sentTexts.at(framesAfterConnect + 2).toUtf8()).object();
    const QJsonObject timbre = config.value(QStringLiteral("content")).toObject()
                                   .value(QStringLiteral("eventData")).toObject()
                                   .value(QStringLiteral("audio")).toObject()
                                   .value(QStringLiteral("timbre")).toObject();
    QCOMPARE(timbre.value(QStringLiteral("voiceVolume")).toDouble(), 12.5);
    QCOMPARE(timbre.value(QStringLiteral("voiceSpeed")).toDouble(), 3.0);
    const QJsonObject synth = QJsonDocument::fromJson(ws.sentTexts.last().toUtf8()).object();
    const QJsonObject data = synth.value(QStringLiteral("content")).toObject()
                                 .value(QStringLiteral("eventData")).toObject();
    QCOMPARE(data.value(QStringLiteral("pitch")).toDouble(), 2.0);
    QCOMPARE(data.value(QStringLiteral("emotion")).toString(), QStringLiteral("1"));
}

/* FB-416：BINARY 音频按清洗后的文件名落盘，同名再合成时追加 _2。 */
void TestCloudPage::synthAudioLandsInMp3WithCleanName()
{
    QTemporaryDir dir;
    const QString mp3Dir = dir.filePath(QStringLiteral("mp3"));
    FakeHttpTransport http;
    FakeWsTransport ws;
    RecordingCloudPage page;
    page.setCredentialsFile(dir.filePath(QStringLiteral("credentials.json")));
    page.setHttpTransport(&http);
    page.setWsTransport(&ws);
    page.setMp3Directory(mp3Dir);
    connectPage(page, http, ws);

    const QString text = QStringLiteral("a/b:c*?");
    for (int round = 1; round <= 2; ++round)
    {
        page.findChild<QTextEdit *>(QStringLiteral("cloudSynthText"))->setPlainText(text);
        button(page, QStringLiteral("cloudSynthButton"))->click();
        ws.makeBinary(QByteArray(1024, 'm'));
        ws.makeText(QStringLiteral(R"({"contentType":"EVENT","content":{)"
                                   R"("eventType":"TTS_COMPLETE"}})"));
    }

    const QString first = mp3Dir + QStringLiteral("/a_b_c__.mp3");
    const QString second = mp3Dir + QStringLiteral("/a_b_c___2.mp3");
    QVERIFY2(QFile::exists(first), "文件名里的斜杠冒号星号问号要换成下划线");
    QVERIFY2(QFile::exists(second), "同名文件要追加 _2");
    QCOMPARE(QFileInfo(first).size(), qint64(1024));
    const QString log = logText(page, QStringLiteral("cloudChatLog"));
    QVERIFY(log.contains(QStringLiteral("合成[1] 已保存: ")));
    /* 两条都落盘：对话日志写完整路径，末条处理完后状态条是「完成」 */
    QVERIFY(log.contains(QStringLiteral("a_b_c__.mp3")));
    QVERIFY(log.contains(QStringLiteral("a_b_c___2.mp3")));
    QCOMPARE(page.findChild<QLabel *>(QStringLiteral("cloudSynthStatus"))->text(),
             QStringLiteral("完成"));
}

/* FB-433/434/438：播书 PLAY 记日志并上行 AUDIO_BOOK_PLAY，STOP 上行 finish=false 的停止帧。 */
void TestCloudPage::bookPlayAndStopSendFrames()
{
    QTemporaryDir dir;
    FakeHttpTransport http;
    FakeWsTransport ws;
    RecordingCloudPage page;
    page.setCredentialsFile(dir.filePath(QStringLiteral("credentials.json")));
    page.setHttpTransport(&http);
    page.setWsTransport(&ws);
    connectPage(page, http, ws);

    ws.makeText(QStringLiteral(
        R"({"contentType":"AUDIO_BOOK","content":{"eventType":"AUDIO_BOOK_PLAY",)"
        R"("eventData":{"bookId":"B1","chapterId":"C2","audioURL":"http://127.0.0.1:1/x.mp3",)"
        R"("includeTTS":false}}})"));
    QVERIFY(logText(page, QStringLiteral("cloudChatLog"))
                .contains(QStringLiteral("云端下发播书: book=B1 chapter=C2 includeTTS=False")));
    QVERIFY(logText(page, QStringLiteral("cloudChatLog"))
                .contains(QStringLiteral("开始播书: 上行 AUDIO_BOOK_PLAY, 下载章节音频 ...")));
    QCOMPARE(ws.sentTexts.size(), 2);
    const QJsonObject play = QJsonDocument::fromJson(ws.sentTexts.at(1).toUtf8()).object();
    QCOMPARE(play.value(QStringLiteral("contentType")).toString(), QStringLiteral("AUDIO_BOOK"));
    const QJsonObject playData = play.value(QStringLiteral("content")).toObject()
                                     .value(QStringLiteral("eventData")).toObject();
    QCOMPARE(play.value(QStringLiteral("content")).toObject()
                 .value(QStringLiteral("eventType")).toString(),
             QStringLiteral("AUDIO_BOOK_PLAY"));
    QCOMPARE(playData.value(QStringLiteral("bookId")).toString(), QStringLiteral("B1"));
    QCOMPARE(playData.value(QStringLiteral("chapterId")).toString(), QStringLiteral("C2"));
    QVERIFY(!play.value(QStringLiteral("t")).toString().isEmpty());

    ws.makeText(QStringLiteral(R"({"contentType":"AUDIO_BOOK","content":{)"
                               R"("eventType":"AUDIO_BOOK_STOP"}})"));
    QVERIFY(logText(page, QStringLiteral("cloudChatLog"))
                .contains(QStringLiteral("云端下发停止播书")));
    QVERIFY(logText(page, QStringLiteral("cloudChatLog")).contains(QStringLiteral("有声书已停止")));
    QCOMPARE(ws.sentTexts.size(), 3);
    const QJsonObject stop = QJsonDocument::fromJson(ws.sentTexts.at(2).toUtf8()).object();
    const QJsonObject stopData = stop.value(QStringLiteral("content")).toObject()
                                     .value(QStringLiteral("eventData")).toObject();
    QCOMPARE(stop.value(QStringLiteral("content")).toObject()
                 .value(QStringLiteral("eventType")).toString(),
             QStringLiteral("AUDIO_BOOK_STOP"));
    QCOMPARE(stopData.value(QStringLiteral("finish")).toBool(true), false);
    QCOMPARE(stopData.value(QStringLiteral("progress")).toInt(-1), 0);
}

/* FB-417：5 秒没有音频帧就收尾本条并继续队列。 */
void TestCloudPage::synthTimeoutEndsCurrentItem()
{
    QTemporaryDir dir;
    FakeHttpTransport http;
    FakeWsTransport ws;
    RecordingCloudPage page;
    page.setCredentialsFile(dir.filePath(QStringLiteral("credentials.json")));
    page.setHttpTransport(&http);
    page.setWsTransport(&ws);
    page.setMp3Directory(dir.filePath(QStringLiteral("mp3")));
    connectPage(page, http, ws);

    page.findChild<QTextEdit *>(QStringLiteral("cloudSynthText"))->setPlainText(QStringLiteral("不喂音频"));
    button(page, QStringLiteral("cloudSynthButton"))->click();
    QTest::qWait(5600);

    QVERIFY(logText(page, QStringLiteral("cloudChatLog"))
                .contains(QStringLiteral("合成[1] 超时(5s 无音频), 结束本条")));
    QVERIFY(logText(page, QStringLiteral("cloudChatLog"))
                .contains(QStringLiteral("合成[1] 无音频返回")));
    QCOMPARE(page.findChild<QLabel *>(QStringLiteral("cloudSynthStatus"))->text(),
             QStringLiteral("完成"));
}

QTEST_MAIN(TestCloudPage)
#include "test_cloud_page.moc"
