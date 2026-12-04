// CloudPage 的第 7 个翻译单元：下行帧解析、事件表分派、AI 文本显示与二进制分流。

#include "pages/cloud/CloudPage.h"

#include <QComboBox>
#include <QLabel>
#include <QPushButton>

#include "transport/joy_json.h"

namespace
{
constexpr int kBotIdLength = 32;

// 按 Python %r 的样子给字符串加单引号，botId 异常日志要用（cloud_page.py:1221）。
QString pythonRepr(const QString &text)
{
    return QLatin1Char('\'') + text + QLatin1Char('\'');
}

// 真实 botId 是 32 位小写 hex（cloud_page.py:1211）。
bool isValidBotId(const QString &botId)
{
    // 业务条件：长度不是 32，一定不是合法 botId。
    if (botId.size() != kBotIdLength)
    {
        return false;
    }
    for (const QChar &symbol : botId)
    {
        // 业务条件：出现 0-9、a-f 之外的字符，就不是合法 botId。
        if (!((symbol >= QLatin1Char('0') && symbol <= QLatin1Char('9'))
              || (symbol >= QLatin1Char('a') && symbol <= QLatin1Char('f'))))
        {
            return false;
        }
    }
    return true;
}

}

namespace pages
{
// ---- 下行事件 -------------------------------------------------------------

// 客户端日志：一律进原始帧分页，与源码把 client 日志当调试细节一致（cloud_page.py:1182-1184）。
void CloudPage::onLogLine(const QString &level, const QString &text)
{
    appendFrameLine(level, text);
}

// 链路状态变化：按钮、链路标签、状态条与原始帧日志一起更新（cloud_page.py:1185-1198）。
void CloudPage::onConnectionChanged(bool connected)
{
    m_connecting = false;
    m_connectButton->setEnabled(!connected);
    m_connectButton->setText(connected ? QStringLiteral("已连接") : QStringLiteral("连接"));
    m_linkPill->setText(connected ? QStringLiteral("已连接") : QStringLiteral("未连接"));
    // 业务条件：链路连上，状态条换成已连接并等会话就绪。
    if (connected)
    {
        setStatus(QStringLiteral("🟢 已连接 JOYINSIDE, 等待会话就绪 ..."), Tone::Ok);
        appendChatLine(QStringLiteral("JOYINSIDE 已连接"));
    }
    else
    {
        m_chatReady = false;
        setStatus(QStringLiteral("已断开"), Tone::Idle);
    }
    appendFrameLine(QStringLiteral("I"),
                    QStringLiteral("state: connected=%1").arg(connected ? QStringLiteral("true")
                                                                        : QStringLiteral("false")));
}

// 取到 token 与 botId：校验 32 位 hex 才落盘，然后接着建 WSS（FB-395）。
void CloudPage::onTokenReady(const QString &accessToken, const QString &botId)
{
    Q_UNUSED(accessToken);
    // 业务条件：botId 不是 32 位小写 hex，只显示不落盘，避免污染凭据文件。
    if (!isValidBotId(botId))
    {
        appendChatLine(QStringLiteral("botId 异常 (%1), 不保存").arg(pythonRepr(botId)));
    }
    else
    {
        m_credentials.botId = botId;
        setCredentialText(QStringLiteral("botId"), botId);
        refreshBotIdLabel();
        saveCredentialsFile();
    }
    // 源码在非法 botId 分支之后仍打印这一行（FB-395 记录的疑似缺陷，原样复刻）。
    appendChatLine(QStringLiteral("获取 botId 成功: %1").arg(botId));
    // 业务条件：连接流程在等这一步，且链路还没连上，接着建 WSS。
    if (m_connecting)
    {
        m_client->setCredentials(toJoyCredentials());
        // 业务条件：botId 不合法时凭据不全，建不了 WSS，按源码的失败文案收尾。
        if (m_credentials.botId.isEmpty())
        {
            appendFrameLine(QStringLiteral("E"),
                            QStringLiteral("连接失败: WS 凭据不全 (accessKey/botId)"));
            finishConnecting();
            return;
        }
        startWss();
    }
}

// 取 token 或 register 失败：记「连接失败」并放开按钮（cloud_page.py:1090-1093）。
void CloudPage::onTokenFailed(const QString &error)
{
    appendFrameLine(QStringLiteral("E"), QStringLiteral("连接失败: ") + error);
    finishConnecting();
    // 源码在这里不改状态条，界面会停在「连接中 ...」；属疑似缺陷，按原样复刻不修。
}

// 上行帧：原始帧分页写一条 TX 记录（cloud_page.py:1465-1479）。
void CloudPage::onTxFrame(const QString &contentType, const QString &summary, const QString &rawJson)
{
    appendFrameRecord(QStringLiteral("↑ TX"), contentType, summary, rawJson);
}

// 下行帧：先全量写原始帧，再按 contentType 分派到对话分页（cloud_page.py:1229-1244）。
void CloudPage::onRxFrame(const QString &contentType, const QString &summary, const QString &rawJson)
{
    appendFrameRecord(QStringLiteral("↓ RX"), contentType, summary, rawJson);
    // 业务条件：二进制帧只带摘要，合成落盘与 TTS 播放等 t13 接 core 的 binaryReceived（FB-432）。
    if (contentType == QLatin1String("BINARY"))
    {
        return;
    }
    const QJsonDocument document = QJsonDocument::fromJson(rawJson.toUtf8());
    // 业务条件：原文不是 JSON 对象，只留原始帧记录，不进对话分页。
    if (!document.isObject())
    {
        return;
    }
    handleChatEvent(contentType, document.object());
}

// 按 contentType 分派：EVENT 走事件表，其它类型各自处理（FB-420..433）。
void CloudPage::handleChatEvent(const QString &contentType, const QJsonObject &root)
{
    const QJsonObject content = root.value(QStringLiteral("content")).toObject();
    const QJsonObject eventData = content.value(QStringLiteral("eventData")).toObject();
    // 业务条件：EVENT 帧按事件名查表分派。
    if (contentType == QLatin1String("EVENT"))
    {
        dispatchCloudEvent(content.value(QStringLiteral("eventType")).toString(), eventData);
        return;
    }
    handleContentType(contentType, content, root);
}

// EVENT 帧事件表分派；表里没有的事件直接忽略（对齐源码的 elif 链）。
void CloudPage::dispatchCloudEvent(const QString &eventType, const QJsonObject &eventData)
{
    // 表里项的次序即源码 cloud_page.py:1254-1310 的分支次序。
    static const EventHandler handlers[] =
    {
        {"SERVER_VOICE_CHAT_UPDATED", &CloudPage::onServerVoiceChatUpdated},
        {"CFG_BOT_EVENT",             &CloudPage::onCfgBotEvent            },
        {"CALL_AGENT_START_EVENT",    &CloudPage::onCallAgentStart         },
        {"TTS_SENTENCE_START",        &CloudPage::onTtsSentenceStart       },
        {"TTS_COMPLETE",              &CloudPage::onTtsComplete            },
        {"COMPLETE",                  &CloudPage::onReplyComplete          },
        {"CALL_AGENT_INTERRUPTED",    &CloudPage::onCallAgentInterrupted   },
        {"INTERRUPT",                 &CloudPage::onInterrupt              },
        {"VOICE_CHAT_EXIT_EVENT",     &CloudPage::onVoiceChatExit          },
        {"EMPTY_CONTENT",             &CloudPage::onEmptyContent           },
    };
    for (const EventHandler &entry : handlers)
    {
        // 业务条件：事件名与表项一致，交给对应处理函数。
        if (eventType == QLatin1String(entry.eventType))
        {
            (this->*entry.handler)(eventData);
            return;
        }
    }
}

// 非 EVENT 帧：服务端异常、ASR 回显、AGENT 文本与有声书事件（FB-429..433）。
void CloudPage::handleContentType(const QString &contentType, const QJsonObject &content,
                                  const QJsonObject &root)
{
    // 业务条件：服务端异常帧，写异常码与消息。
    if (contentType == QLatin1String("EXCEPTION"))
    {
        appendChatLine(QStringLiteral("服务端异常: code=%1 %2")
                           .arg(transport::jsonScalarText(root.value(QStringLiteral("code"))),
                                root.value(QStringLiteral("msg")).toString()));
        return;
    }
    // 业务条件：ASR 回显帧，只显示非空文本。
    if (contentType == QLatin1String("ASR"))
    {
        const QString text = content.value(QStringLiteral("text")).toString();
        if (!text.isEmpty())
        {
            appendChatLine(QStringLiteral("[RX] AI(ASR): %1").arg(text));
        }
        return;
    }
    // 业务条件：AGENT 帧带 eventType 时只记事件名，否则把 content 当 AI 文本显示。
    if (contentType == QLatin1String("AGENT"))
    {
        const QString eventType = content.value(QStringLiteral("eventType")).toString();
        if (!eventType.isEmpty())
        {
            appendChatLine(QStringLiteral("AGENT: %1").arg(eventType));
            return;
        }
        showAiText(content.value(QStringLiteral("content")).toString());
        return;
    }
    // 业务条件：有声书三类下发事件走播书处理。
    if (contentType == QLatin1String("AUDIO_BOOK"))
    {
        handleBookEvent(content.value(QStringLiteral("eventType")).toString(),
                        content.value(QStringLiteral("eventData")).toObject());
    }
}

// 会话就绪：下发 SERVER_VOICE_CHAT_UPDATED 后才算能发文字（FB-420）。
void CloudPage::onServerVoiceChatUpdated(const QJsonObject &eventData)
{
    Q_UNUSED(eventData);
    m_chatReady = true;
    setStatus(QStringLiteral("🟢 会话就绪, 可以发文字了"), Tone::Ok);
}

// 服务端下发默认音色：追加到音色下拉末尾，不重复（FB-421）。
void CloudPage::onCfgBotEvent(const QJsonObject &eventData)
{
    const QJsonObject timbre = eventData.value(QStringLiteral("timbre")).toObject();
    appendTimbreOption(timbre.value(QStringLiteral("voiceId")).toString(),
                       timbre.value(QStringLiteral("voiceName")).toString());
}

// AI 开始处理（FB-422）。
void CloudPage::onCallAgentStart(const QJsonObject &eventData)
{
    Q_UNUSED(eventData);
    appendChatLine(QStringLiteral("AI 开始处理 ..."));
}

// 字幕开始：置在途标志并显示文本（FB-423）。
void CloudPage::onTtsSentenceStart(const QJsonObject &eventData)
{
    m_replyInflight = true;
    showAiText(eventData.value(QStringLiteral("text")).toString());
}

// 一条 TTS 收完：合成模式收尾本条，对话模式兜底播放（FB-424）。
void CloudPage::onTtsComplete(const QJsonObject &eventData)
{
    Q_UNUSED(eventData);
    // 业务条件：合成模式只由 TTS_COMPLETE 或超时收尾本条，不进对话状态。
    if (m_synthActive)
    {
        finishCurrentSynth();
        return;
    }
    m_replyInflight = false;
    // 业务条件：本轮有音频且还没播，兜底播一次；播不了按源码记「本轮无 TTS 音频」。
    if (m_player->play())
    {
        appendChatLine(QStringLiteral("(TTS 音频播放中 ... %1 KB)").arg(m_player->bufferedKb()));
    }
    else
    {
        appendChatLine(QStringLiteral("(本轮无 TTS 音频, 跳过播放)"));
    }
    setStatus(QStringLiteral("AI 回复播放中 ..."), Tone::Ok);
    // 业务条件：有等待中的书且还没开始下行，前导 TTS 收完就启动章节下载。
    if (!m_book.url.isEmpty() && !m_book.started)
    {
        startBook();
    }
}

// 一轮回复结束：清在途标志并回到会话就绪（FB-425）。
void CloudPage::onReplyComplete(const QJsonObject &eventData)
{
    Q_UNUSED(eventData);
    // 业务条件：合成模式忽略 COMPLETE，只由 TTS_COMPLETE 或超时收尾。
    if (m_synthActive)
    {
        return;
    }
    m_replyInflight = false;
    // 业务条件：音频晚到（TTS_COMPLETE 时还没收完），在这里补播一次。
    if (m_player->play())
    {
        appendChatLine(QStringLiteral("(TTS 音频播放中 ...)"));
    }
    setStatus(QStringLiteral("🟢 会话就绪, 可以发文字了"), Tone::Ok);
}

// 服务端打断（FB-426）。
void CloudPage::onCallAgentInterrupted(const QJsonObject &eventData)
{
    Q_UNUSED(eventData);
    appendChatLine(QStringLiteral("-- AI 回复被打断 (服务端) --"));
}

// 服务端对 CLIENT_INTERRUPT 的回执：只在有在途回复时提示（FB-426）。
void CloudPage::onInterrupt(const QJsonObject &eventData)
{
    Q_UNUSED(eventData);
    // 业务条件：只有上一轮回复还在途，才写「打断上轮回复」。
    if (m_replyInflight)
    {
        appendChatLine(QStringLiteral("-- 打断上轮回复 --"));
    }
    m_replyInflight = false;
}

// 会话结束：清就绪标志、停播放、写日志与状态（FB-427）。
void CloudPage::onVoiceChatExit(const QJsonObject &eventData)
{
    Q_UNUSED(eventData);
    m_chatReady = false;
    // 业务条件：会话结束时停掉本机还在放的声音（FB-427）。
    m_player->stopTts();
    m_player->stopBook();
    appendChatLine(QStringLiteral("-- 对话结束 --"));
    setStatus(QStringLiteral("已连接, 会话已结束"), Tone::Ok);
}

// 空回复（FB-428）。
void CloudPage::onEmptyContent(const QJsonObject &eventData)
{
    Q_UNUSED(eventData);
    appendChatLine(QStringLiteral("(空回复, 无内容)"));
}


// AI 文本统一入口：与上一条相同则不重复写（FB-423）。
void CloudPage::showAiText(const QString &text)
{
    // 业务条件：文本为空，不写日志。
    if (text.isEmpty())
    {
        return;
    }
    // 业务条件：与上一条 AI 文本相同，视为同一条字幕，跳过。
    if (text == m_lastAiText)
    {
        return;
    }
    m_lastAiText = text;
    appendChatLine(QStringLiteral("[RX] AI: %1").arg(text));
}

// 把服务端下发的音色追加到音色下拉末尾，已存在则不重复（FB-421）。
void CloudPage::appendTimbreOption(const QString &voiceId, const QString &voiceName)
{
    // 业务条件：编号或名字缺一个，下拉项拼不出来，直接忽略。
    if (voiceId.isEmpty() || voiceName.isEmpty())
    {
        return;
    }
    const QString label = timbreLabel(voiceId, voiceName);
    // 业务条件：下拉里已经有同名项，不重复追加。
    if (m_voiceCombo->findText(label) < 0)
    {
        m_voiceCombo->addItem(label);
    }
    // 业务条件：下拉当前是空文本，自动选中新学到的音色。
    if (m_voiceCombo->currentText().isEmpty())
    {
        m_voiceCombo->setCurrentText(label);
    }
}

// 下行二进制帧：合成中进本条缓冲，否则交播放通道（FB-432）。
void CloudPage::onBinaryData(const QByteArray &bytes)
{
    // 业务条件：合成模式，音频进本条缓冲并刷新 5 秒超时。
    if (m_synthActive)
    {
        m_synthBuffer.append(bytes);
        m_synthTimeout->start();
        return;
    }
    // 业务条件：对话模式，音频交本机播放通道边收边播。
    m_player->feed(bytes);
}

// 把客户端信号接到本页（连接流程与收发帧都靠它）。
}