// CloudPage 的第 6 个翻译单元：TTS 合成卡的动作、合成队列、mp3 落盘与试听。

#include "pages/cloud/CloudPage.h"

#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QTextEdit>
#include <QTimer>

#include "model/paths.h"

namespace
{
constexpr char kMp3DirName[] = "mp3";
constexpr int kSynthLogChars = 24;
constexpr int kSynthStatusChars = 18;
const char kFileNameRejects[] = "<>:\"/\\|?*";
// 清洗后为空时的兜底文件名（cloud_page.py:46）。
const char kSynthFallbackName[] = "tts";
// 同名文件追加序号的起始值（cloud_page.py:49-52）。
constexpr int kSynthDuplicateStart = 2;

// 批量合成按行切分：逐行去空白、丢掉空行（cloud_page.py:855-857）。
QStringList splitBatchLines(const QString &text)
{
    QStringList lines;
    for (const QString &line : text.split(QLatin1Char('\n')))
    {
        // 业务条件：这一行去掉首尾空白后为空，不算一条文本。
        if (!line.trimmed().isEmpty())
        {
            lines.append(line.trimmed());
        }
    }
    return lines;
}

// 取括号里的数字，例如 "小犀 (40228)" 取到 "40228"（cloud_page.py:830-835）。
QString parenthesizedDigits(const QString &text)
{
    const int left = text.lastIndexOf(QLatin1Char('('));
    const int right = text.lastIndexOf(QLatin1Char(')'));
    // 业务条件：括号缺失或不配对，按没有括号处理。
    if (left < 0 || right < left)
    {
        return QString();
    }
    return text.mid(left + 1, right - left - 1);
}


}

namespace pages
{
QString CloudPage::mp3Dir() const
{
    // 业务条件：单测指定了别的目录，就写到那里。
    if (!m_mp3DirOverride.isEmpty())
    {
        return m_mp3DirOverride;
    }
    return paths::appDir() + QLatin1Char('/') + QLatin1String(kMp3DirName);
}

// 单测用：改合成结果的落盘目录；空串回到数据目录下的 mp3。
void CloudPage::setMp3Directory(const QString &directory)
{
    m_mp3DirOverride = directory;
}

// 追加一行日志，并按上限裁剪，只留最近的若干行。
void CloudPage::beginSynth(bool batch)
{
    // 业务条件：上一轮还在合成，提示等待完成。
    if (m_synthActive)
    {
        showNotice(NoticeKind::Info, QStringLiteral("提示"),
                   QStringLiteral("合成进行中, 请等待完成"));
        return;
    }
    // 业务条件：未连接时统一弹未连接警告。
    if (!requireConnected())
    {
        return;
    }
    const QString text = m_synthText->toPlainText().trimmed();
    // 业务条件：合成文本框为空，提示先输入文本。
    if (text.isEmpty())
    {
        showNotice(NoticeKind::Info, QStringLiteral("提示"),
                   QStringLiteral("请输入要合成的文本"));
        return;
    }
    if (!fillSynthQueue(text, batch))
    {
        return;
    }
    m_synthSeq = 0;
    startNextSynth();
}

// 把合成文本装进队列：单条把内部换行换成全角逗号，批量按行切分（FB-412、FB-413）。
bool CloudPage::fillSynthQueue(const QString &text, bool batch)
{
    // 业务条件：单条合成，整段文本当一条。
    if (!batch)
    {
        m_synthQueue = QStringList{QString(text).replace(QLatin1Char('\n'), QStringLiteral("，"))};
        return true;
    }
    m_synthQueue = splitBatchLines(text);
    // 业务条件：按行切完一行有效文本都没有，提示批量的写法。
    if (m_synthQueue.isEmpty())
    {
        showNotice(NoticeKind::Info, QStringLiteral("提示"),
                   QStringLiteral("批量合成: 每行一条文本"));
        return false;
    }
    appendChatLine(QStringLiteral("批量合成 %1 条 ...").arg(m_synthQueue.size()));
    return true;
}

// 推进合成队列：取一条、发两条上行帧，然后等音频回来（FB-413、FB-415）。
void CloudPage::startNextSynth()
{
    // 业务条件：队列已空，整轮结束，状态写「完成」。
    if (m_synthQueue.isEmpty())
    {
        m_synthActive = false;
        m_synthStatus->setText(QStringLiteral("完成"));
        appendChatLine(QStringLiteral("合成完成, 文件目录: %1").arg(mp3Dir()));
        return;
    }
    m_synthCurrentText = m_synthQueue.takeFirst();
    m_synthSeq += 1;
    m_synthActive = true;
    m_synthBuffer.clear();
    logSynthStart();
    // 业务条件：两条帧都发出去了，等二进制音频与 TTS_COMPLETE 收尾。
    if (sendSynthFrames())
    {
        m_synthTimeout->start();
        return;
    }
    // 业务条件：帧没发出去（断线或没有会话 mid），这条不算「无音频返回」，停掉队列并说明原因。
    m_synthActive = false;
    m_synthQueue.clear();
    m_synthStatus->setText(QStringLiteral("发送失败"));
    appendChatLine(QStringLiteral("合成[%1] 未发送: 连接已断开或没有会话 mid").arg(m_synthSeq));
}

// 记一条合成开始：对话日志写前 24 字，状态写前 18 字（FB-415、FB-418）。
void CloudPage::logSynthStart()
{
    appendChatLine(QStringLiteral("合成[%1]: %2")
                       .arg(m_synthSeq)
                       .arg(m_synthCurrentText.left(kSynthLogChars)));
    m_synthStatus->setText(QStringLiteral("合成中 %1: %2 ...")
                               .arg(m_synthSeq)
                               .arg(m_synthCurrentText.left(kSynthStatusChars)));
}

// 发语音配置帧与合成帧；返回假表示有帧没发出去（FB-402、FB-415）。
bool CloudPage::sendSynthFrames()
{
    const SynthParams params = readSynthParams();
    // 语音配置：采样率按整数传，语速/音量按浮点传，0 值与空音色由 core 决定不写字段（FB-402）。
    const bool configured = m_client->updateVoiceConfig(
        params.sampleRate.toInt(), params.speed.toDouble(), params.volume.toDouble(),
        params.voiceId, QString());
    std::optional<double> pitch;
    // 业务条件：音调下拉不是空文本，才把 pitch 按浮点带上（cloud_page.py:887）。
    if (!params.pitch.isEmpty())
    {
        pitch = params.pitch.toDouble();
    }
    const bool requested = m_client->sendTtsSynthesis(m_synthCurrentText, pitch, params.emotion);
    return configured && requested;
}

// 当前条收尾：有音频就落盘，然后推进队列（FB-416、FB-417）。
void CloudPage::finishCurrentSynth()
{
    // 业务条件：不在合成里，重复收尾直接返回。
    if (!m_synthActive)
    {
        return;
    }
    m_synthTimeout->stop();
    m_synthActive = false;
    // 业务条件：本轮一帧音频都没有，按源码提示检查参数并进入下一条。
    if (m_synthBuffer.isEmpty())
    {
        appendChatLine(QStringLiteral("合成[%1] 无音频返回 (检查参数/服务端)").arg(m_synthSeq));
        startNextSynth();
        return;
    }
    QDir().mkpath(mp3Dir());
    const QString path = synthOutputPath(m_synthCurrentText);
    QFile file(path);
    // 业务条件：文件写不进去，记一条保存失败并继续下一条。
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        appendChatLine(QStringLiteral("保存失败: %1").arg(file.errorString()));
        startNextSynth();
        return;
    }
    file.write(m_synthBuffer);
    file.close();
    m_lastSynthPath = path;
    appendChatLine(QStringLiteral("合成[%1] 已保存: %2 (%3 KB)")
                       .arg(m_synthSeq)
                       .arg(path)
                       .arg(m_synthBuffer.size() / 1024));
    m_synthStatus->setText(QStringLiteral("已保存: %1").arg(QFileInfo(path).fileName()));
    startNextSynth();
}

// 5 秒没有新音频帧：按源码收尾本条（FB-417）。
void CloudPage::handleSynthTimeout()
{
    // 业务条件：音频刚收完、已经不在合成里，超时不再重复收尾。
    if (!m_synthActive)
    {
        return;
    }
    appendChatLine(QStringLiteral("合成[%1] 超时(5s 无音频), 结束本条").arg(m_synthSeq));
    finishCurrentSynth();
}

// 合成结果路径：按 cloud_page.py:46 清洗文件名并处理同名（FB-416）。
QString CloudPage::synthOutputPath(const QString &text) const
{
    QString name;
    for (const QChar symbol : text)
    {
        // 业务条件：文件系统敏感字符与控制字符都换成下划线。
        const bool reject = symbol < QChar(0x20)
            || QLatin1String(kFileNameRejects).contains(symbol);
        name.append(reject ? QLatin1Char('_') : symbol);
    }
    name = name.trimmed();
    // 业务条件：源码还去掉结尾的点和空格（Windows 文件名不允许以它们结尾）。
    while (name.endsWith(QLatin1Char('.')) || name.endsWith(QLatin1Char(' ')))
    {
        name.chop(1);
    }
    // 业务条件：清洗完什么都不剩，用固定兜底名。
    if (name.isEmpty())
    {
        name = QLatin1String(kSynthFallbackName);
    }
    // 业务条件：名字本身以 .mp3 结尾，先去掉再拼，避免出现 xx.mp3.mp3。
    if (name.endsWith(QLatin1String(".mp3"), Qt::CaseInsensitive))
    {
        name.chop(4);
    }
    QString path = mp3Dir() + QLatin1Char('/') + name + QLatin1String(".mp3");
    int index = kSynthDuplicateStart;
    // 业务条件：同名文件已存在，依次追加 _2、_3…（上限 999 防死循环）。
    while (QFile::exists(path) && index < 1000)
    {
        path = mp3Dir() + QLatin1Char('/') + name + QStringLiteral("_%1.mp3").arg(index);
        ++index;
    }
    return path;
}

// 点「试听」：播最近一次合成结果（FB-419 试听按钮）。
void CloudPage::previewLastSynth()
{
    // 业务条件：还没有合成结果，按源码提示先点「合成」。
    if (m_lastSynthPath.isEmpty() || !QFile::exists(m_lastSynthPath))
    {
        showNotice(NoticeKind::Info, QStringLiteral("提示"),
                   QStringLiteral("还没有合成结果, 先点「合成」"));
        return;
    }
    // 业务条件：播放通道不可用，按 Python「pygame 不可用」的口径提示。
    if (!m_player->available())
    {
        showNotice(NoticeKind::Info, QStringLiteral("提示"),
                   QStringLiteral("TTS 播放不可用, 无法试听"));
        return;
    }
    m_player->playFile(m_lastSynthPath);
    appendChatLine(QStringLiteral("试听: %1").arg(m_lastSynthPath));
}

// 清空当前日志分页。
CloudPage::SynthParams CloudPage::readSynthParams() const
{
    SynthParams params;
    const QString voiceText = m_voiceCombo->currentText().trimmed();
    const QString voiceDigits = parenthesizedDigits(voiceText);
    // 业务条件：下拉项括号里没有数字，退成整串文本；整串也空时用 40228。
    params.voiceId = voiceDigits.isEmpty()
        ? (voiceText.isEmpty() ? QStringLiteral("40228") : voiceText)
        : voiceDigits;
    const QString emotionText = m_emotionCombo->currentText().trimmed();
    const QString emotionDigits = parenthesizedDigits(emotionText);
    // 业务条件：情绪取括号内数字；没有括号时纯数字按原文，其余回退 "0"。
    params.emotion = emotionDigits.isEmpty()
        ? (emotionText.isEmpty() || !emotionText.toLongLong(nullptr) ? QStringLiteral("0") : emotionText)
        : emotionDigits;
    params.volume = m_volumeEdit->text().trimmed().isEmpty()
        ? QStringLiteral("5") : m_volumeEdit->text().trimmed();
    params.pitch = m_pitchCombo->currentText().trimmed().isEmpty()
        ? QStringLiteral("0") : m_pitchCombo->currentText().trimmed();
    params.speed = m_speedEdit->text().trimmed().isEmpty()
        ? QStringLiteral("1.0") : m_speedEdit->text().trimmed();
    params.sampleRate = m_sampleRateCombo->currentText();
    return params;
}

}