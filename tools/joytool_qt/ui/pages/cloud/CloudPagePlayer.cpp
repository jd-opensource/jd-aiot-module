// CloudPage 的第 2 个翻译单元：TTS 与有声书共用的播放通道（Win32 MCI）。
// 只放 MCI 命令封装与 CloudPage::Player 的方法；播放不了就返回假，由 CloudPage 按「TTS 播放不可用」降级。

#include "pages/cloud/CloudPage.h"

#include <QDateTime>
#include <QDir>
#include <QFile>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace
{
// 合成音频攒到这么多字节才开始播（约 2.5 秒 mp3，cloud_page.py:56-58）。
constexpr int kTtsStartThreshold = 8192;
// 试听/播书都用 mp3，MCI 按 mpegvideo 打开。
const char kMciType[] = "mpegvideo";
// 两个 MCI 别名：TTS 一条、有声书一条，互不顶替。
const char kMciTtsAlias[] = "joytts";
const char kMciBookAlias[] = "joybook";
// 临时文件名（cloud_page.py:218）。
const char kTtsTempName[] = "joyinside_tts_tmp.mp3";
// MCI 命令入口：winmm.dll 动态加载。这样播 mp3 不必为界面层加链接依赖（CMakeLists 归 lead）。
#ifdef Q_OS_WIN
using MciSendStringFn = unsigned long(__stdcall *)(const wchar_t *, wchar_t *, unsigned int, void *);

// 取 winmm 的 mciSendStringW；取不到返回空，播放按不可用降级。
MciSendStringFn mciEntry()
{
    static MciSendStringFn entry = []() -> MciSendStringFn
    {
        HMODULE module = LoadLibraryW(L"winmm.dll");
        // 业务条件：系统里没有 winmm.dll，播放能力不存在。
        if (module == nullptr)
        {
            return nullptr;
        }
        return reinterpret_cast<MciSendStringFn>(GetProcAddress(module, "mciSendStringW"));
    }();
    return entry;
}

// 执行一条 MCI 命令。参数说明：command 命令文本，status 非空时写回 MCI 的输出。返回成功与否。
bool mciSend(const QString &command, QString *status)
{
    MciSendStringFn entry = mciEntry();
    // 业务条件：mciSendStringW 取不到，命令发不出去。
    if (entry == nullptr)
    {
        if (status != nullptr)
        {
            *status = QStringLiteral("winmm 不可用");
        }
        return false;
    }
    wchar_t buffer[128] = {0};
    const std::wstring text = command.toStdWString();
    const unsigned long code = entry(text.c_str(), buffer, 128, nullptr);
    if (status != nullptr)
    {
        *status = QString::fromWCharArray(buffer);
    }
    return code == 0;
}

// 关掉一个别名，重复关安全。
void mciClose(const char *alias)
{
    mciSend(QStringLiteral("close %1").arg(QLatin1String(alias)), nullptr);
}

// 用某个别名打开并播放一个文件。参数说明：path 文件路径，alias 别名。返回成功与否。
bool mciPlayFile(const QString &path, const char *alias)
{
    mciClose(alias);
    const QString quoted = QStringLiteral("\"%1\"").arg(QDir::toNativeSeparators(path));
    // 业务条件：open 失败（文件坏了或格式不支持），后面 play 也没意义。
    if (!mciSend(QStringLiteral("open %1 type %2 alias %3").arg(quoted, QLatin1String(kMciType),
                                                             QLatin1String(alias)),
                 nullptr))
    {
        return false;
    }
    return mciSend(QStringLiteral("play %1").arg(QLatin1String(alias)), nullptr);
}

// 查某个别名是否还在播。
bool mciIsPlaying(const char *alias)
{
    QString status;
    // 业务条件：status 命令失败（别名没开），按没在播处理。
    if (!mciSend(QStringLiteral("status %1 mode").arg(QLatin1String(alias)), &status))
    {
        return false;
    }
    return status.trimmed() == QLatin1String("playing");
}

// MCI 是否可用：播不了就按 Python「pygame 不可用」的方式降级。
bool mciAvailable()
{
    return mciEntry() != nullptr;
}
#else
// 非 Windows 平台没有 MCI，播放能力统一按不可用处理。
bool mciSend(const QString &, QString *)
{
    return false;
}
void mciClose(const char *)
{
}
bool mciPlayFile(const QString &, const char *)
{
    return false;
}
bool mciIsPlaying(const char *)
{
    return false;
}
bool mciAvailable()
{
    return false;
}
#endif
}

namespace pages
{
// 开新一轮 TTS 收集：清缓冲，换一个临时文件。
void CloudPage::Player::begin()
{
    m_buffer.clear();
    m_started = false;
    m_ttsPath = QDir::tempPath() + QLatin1Char('/') + QLatin1String(kTtsTempName);
    QFile file(m_ttsPath);
    // 业务条件：旧文件被上次播放占着写不进去，按源码换带时间戳的文件名，绝不复用旧内容。
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        m_ttsPath = QDir::tempPath() + QStringLiteral("/joyinside_tts_%1.mp3")
                                            .arg(QDateTime::currentMSecsSinceEpoch());
    }
}

// 收一段音频：进缓冲、追加写盘，攒够阈值才开播。
void CloudPage::Player::feed(const QByteArray &data)
{
    // 业务条件：播放通道不可用（没有 winmm），只留缓冲不播，落盘由合成逻辑自己负责。
    m_buffer.append(data);
    QFile file(m_ttsPath);
    // 业务条件：临时文件能被追加打开，才把这段音频写进去。
    if (!m_ttsPath.isEmpty() && file.open(QIODevice::Append))
    {
        file.write(data);
    }
    // 业务条件：还没开播且缓冲够了，开播（开播后不重启，避免 SDL 提前 EOF 造成重复开头）。
    if (!m_started && m_buffer.size() >= kTtsStartThreshold)
    {
        m_started = playFile(m_ttsPath);
        m_ttsPlayed = m_started;
    }
}

// 兜底播放（TTS_COMPLETE / COMPLETE 时调用）。
bool CloudPage::Player::play()
{
    // 业务条件：已经在播，不用再开。
    if (mciIsPlaying(kMciTtsAlias))
    {
        return true;
    }
    // 业务条件：本轮已经播过或没有数据，不重启。
    if (m_started || m_buffer.isEmpty() || m_ttsPath.isEmpty())
    {
        return false;
    }
    m_started = playFile(m_ttsPath);
    m_ttsPlayed = m_started;
    return m_started;
}

// 停掉 TTS 播放。
void CloudPage::Player::stopTts()
{
    mciClose(kMciTtsAlias);
}

// 播一个 mp3 文件；失败把原因记下来给日志用。
bool CloudPage::Player::playFile(const QString &path)
{
    // 业务条件：文件不存在或播放通道不可用，直接算失败。
    if (path.isEmpty() || !QFile::exists(path) || !available())
    {
        m_error = available() ? QStringLiteral("文件不存在: ") + path : QStringLiteral("winmm 不可用");
        return false;
    }
    // 业务条件：MCI 打不开或播不了（格式不支持、没有音频设备）。
    if (!mciPlayFile(path, kMciTtsAlias))
    {
        m_error = QStringLiteral("MCI 播放失败");
        return false;
    }
    return true;
}

// 播有声书：用 book 别名，TTS 顶不掉它。
bool CloudPage::Player::playBook(const QString &path)
{
    // 业务条件：文件不存在或播放通道不可用，直接算失败。
    if (path.isEmpty() || !QFile::exists(path) || !available())
    {
        m_error = available() ? QStringLiteral("文件不存在: ") + path : QStringLiteral("winmm 不可用");
        return false;
    }
    // 业务条件：MCI 打不开或播不了。
    if (!mciPlayFile(path, kMciBookAlias))
    {
        m_error = QStringLiteral("MCI 播放失败");
        return false;
    }
    return true;
}

// 有声书是否还在播。
bool CloudPage::Player::bookPlaying() const
{
    return mciIsPlaying(kMciBookAlias);
}

// 本机是否有声音在放：TTS 或书任意一个在播。
bool CloudPage::Player::busy() const
{
    return mciIsPlaying(kMciTtsAlias) || mciIsPlaying(kMciBookAlias);
}

// 停掉有声书播放。
void CloudPage::Player::stopBook()
{
    mciClose(kMciBookAlias);
}
}

// 播放通道是否可用：拿得到 mciSendStringW 才算可用。
bool pages::CloudPage::Player::available() const
{
    return mciAvailable();
}
