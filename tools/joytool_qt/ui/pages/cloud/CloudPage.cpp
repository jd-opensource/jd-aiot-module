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
// 控制区与日志区的最小高度（像素，cloud_page.py:40-41）。
constexpr int kControlsMinHeight = 260;
constexpr int kLogMinHeight = 140;
// 走查用的间距，对齐 theme.py 的 SP_XS/SP_SM/SP_MD/SP_LG。
constexpr int kSpaceXs = 4;
constexpr int kSpaceSm = 8;
constexpr int kSpaceMd = 12;
constexpr int kSpaceLg = 16;
// 合成输出目录名与凭据文件名（cloud_page.py:421、config.py:27）。
constexpr char kMp3DirName[] = "mp3";
constexpr char kCredentialsFileName[] = "credentials.json";
// 音调下拉范围 -5..5（cloud_page.py:181）。
constexpr int kPitchFirst = -5;
constexpr int kPitchLast = 5;
// 真实 botId 是 32 位小写 hex（cloud_page.py:1211）。
constexpr int kBotIdLength = 32;
// 日志与状态文字里文本的截断长度（cloud_page.py:889-890）。
constexpr int kSynthLogChars = 24;
constexpr int kSynthStatusChars = 18;
// 两个文本框 3 行高的近似像素（cloud_page.py:644、747 的 height=3）。
constexpr int kChatInputMinHeight = 62;
// 合成文本框按 3 行高封顶，窗口变高时多出来的空间留给对话卡（cloud_page.py:610-613）。
constexpr int kSynthTextMaxHeight = 96;
// 参数区小输入框的最大宽度，对齐源码的 width=6（cloud_page.py:790）。
constexpr int kParamEntryWidth = 64;
// 参数区下拉框最小宽度，避免中文名被截成「立 (0)」（cloud_page.py:784-814 的 width）。
constexpr int kVoiceComboWidth = 170;
constexpr int kEmotionComboWidth = 110;
constexpr int kPitchComboWidth = 70;
constexpr int kSampleRateComboWidth = 90;
// 参数区里用来吃掉多余宽度的空列（放在采样率右边，源码没有对应控件）。
constexpr int kParamStretchColumn = 8;
// 状态圆点直径（theme.SP_XS 上下留白里的 10 像素）。
constexpr int kStatusDotSize = 10;
// 合成音频攒到这么多字节才开始播（约 2.5 秒 mp3，cloud_page.py:56-58）。
constexpr int kTtsStartThreshold = 8192;
// 合成 5 秒没有新音频就收尾这条（cloud_page.py:1171）。
constexpr int kSynthTimeoutMs = 5000;
// 播书期间每秒上行一次 AUDIO_BOOK_PING（cloud_page.py:1398）。
constexpr int kBookPingMs = 1000;
// 等本机播放空闲的轮询间隔 100 毫秒（cloud_page.py:1386）。
constexpr int kBookWaitStepMs = 100;
// 等前导 TTS 播完最多 150 拍（15 秒，cloud_page.py:1384）。
constexpr int kBookWaitStartTicks = 150;
// 书被 TTS 顶替后最多等 600 拍（60 秒，cloud_page.py:1406）。
constexpr int kBookWaitBargeTicks = 600;
// 章节音频下载超时 30 秒（cloud_page.py:1373）。
constexpr int kBookDownloadTimeoutMs = 30000;
// 合成文件名清洗：这些字符与控制字符都换成下划线（cloud_page.py:46）。
const char kFileNameRejects[] = "<>:\"/\\|?*";
// 清洗后为空时的兜底文件名（cloud_page.py:46）。
const char kSynthFallbackName[] = "tts";
// 同名文件追加序号的起始值（cloud_page.py:49-52）。
constexpr int kSynthDuplicateStart = 2;
// 试听/播书都用 mp3，MCI 按 mpegvideo 打开。
const char kMciType[] = "mpegvideo";
// 两个 MCI 别名：TTS 一条、有声书一条，互不顶替。
const char kMciTtsAlias[] = "joytts";
const char kMciBookAlias[] = "joybook";
// 临时文件名（cloud_page.py:218、1370）。
const char kTtsTempName[] = "joyinside_tts_tmp.mp3";
const char kBookTempName[] = "joyinside_book_tmp.mp3";
// 原始帧日志的分隔线长度（cloud_page.py:1475）。
constexpr int kFrameDividerChars = 60;
// 状态点四种颜色，对齐 theme.py 的 ok/warn/danger/muted。
constexpr char kStatusColorIdle[] = "#6e6e6e";
constexpr char kStatusColorOk[] = "#4ec9b0";
constexpr char kStatusColorBusy[] = "#d7ba7d";
constexpr char kStatusColorError[] = "#f48771";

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

// 情绪下拉：官方 TTS 工具的 emo 参数 (cloud_page.py:179-180)。
struct EmotionItem
{
    const char *code;   // 括号里的数字
    const char *name;   // 中文名
};

const EmotionItem kEmotions[] =
{
    {"0", "中立"},
    {"1", "高兴"},
    {"2", "恐惧"},
    {"3", "悲伤"},
    {"4", "愤怒"},
    {"5", "厌恶"},
    {"6", "惊讶"},
};

// 采样率四档 (cloud_page.py:797-801)。
const char *const kSampleRates[] = {"8000", "16000", "24000", "32000"};

// 内置音色表：编号与中文名 (cloud_page.py:62-176)，顺序即下拉顺序。
struct TimbreItem
{
    const char *id;     // 音色编号
    const char *name;   // 中文名
};

const TimbreItem kTimbres[] =
{
    {"40566", "老年"},
    {"40565", "萌音女童-花花酱-fast"},
    {"40502", "元萝卜专用-童声"},
    {"40503", "青年-甜美型"},
    {"32010", "F09-Merge-Happy-ZH-EN"},
    {"40261", "童趣机械"},
    {"40491", "张仲景"},
    {"40490", "猪小弟"},
    {"40489", "猪二哥"},
    {"40488", "猪大哥"},
    {"40487", "猪八戒-学而思专用"},
    {"40486", "唐僧"},
    {"40485", "孙悟空-学而思专用"},
    {"40484", "沙和尚"},
    {"40483", "哪吒-粗声-学而思专用"},
    {"40482", "哪吒-细声-学而思专用"},
    {"40481", "摩比豆-学而思专用"},
    {"40480", "白雪公主-学而思专用"},
    {"40470", "砹客慧销"},
    {"40469", "喜洋洋-阴暗版"},
    {"40468", "F14 青年-温柔型"},
    {"40245", "F25 青年-温情范"},
    {"31076", "天才男童-儿童音"},
    {"40427", "懒洋洋-0812"},
    {"40246", "F45-青年-甜美女"},
    {"40424", "喜洋洋"},
    {"40422", "懒洋洋-兴奋"},
    {"40421", "懒洋洋-正常"},
    {"40420", "xiaoting"},
    {"40418", "兔子警官"},
    {"7002", "京小朵"},
    {"40212", "活泼少女"},
    {"40210", "元气少女"},
    {"40309", "俏皮甜美女生"},
    {"31049", "DB-joydog-happy"},
    {"40229", "F06-少年-萝莉音"},
    {"40366", "爽朗男大"},
    {"40198", "清澈少年"},
    {"31042", "DB-joydog-neutral"},
    {"30067", "精品音色-自然童声-十八"},
    {"40409", "F19-少女-淘气型"},
    {"40407", "上影哪吒-自然版"},
    {"40027", "自然童声-十八"},
    {"40094", "萌宠音-富贵"},
    {"40030", "萌音女童-花花酱"},
    {"40033", "清脆童声-奶芙"},
    {"40408", "上影哪吒-情感丰沛版"},
    {"40252", "纯真少女-TTT"},
    {"40351", "可爱童声-TTT"},
    {"40280", "儒雅上司"},
    {"40283", "美声-男声"},
    {"40230", "F08 少年-淘气型"},
    {"40001", "自然对话风格F12"},
    {"40318", "撒贝宁"},
    {"40169", "中年磁性男"},
    {"40186", "男童声"},
    {"40231", "F14-少年-萝莉可爱型"},
    {"40228", "小犀"},
    {"40200", "男性青年"},
    {"40573", "原神可莉"},
    {"40574", "懒洋洋"},
    {"40575", "洛天依"},
    {"40576", "冰雪奇缘-娜娜"},
    {"40579", "王建华老师"},
    {"40594", "赛赛猫3"},
    {"40596", "哪吒修复版"},
    {"32052", "04-podcast-nan"},
    {"32053", "04-podcast-nv"},
    {"32075", "F09-Merge-Happy-ZH-EN-EMO"},
    {"40614", "京造球球"},
    {"40615", "卢卡"},
    {"40622", "绒创音色复刻"},
    {"40258", "娇羞女友"},
    {"32086", "摩比-中英文音色"},
    {"40578", "傲娇女声"},
    {"40577", "天才儿童"},
    {"40665", "F08 少年-淘气型-英文美式发音优化版"},
    {"40666", "奶凶男童声"},
    {"40664", "定制-丧气牛马"},
    {"40673", "床垫-女声-年轻"},
    {"40674", "BABYGO"},
    {"32094", "liangyucheng-rmsil"},
    {"40678", "qsnd_english_teacher"},
    {"40680", "saisaimao_english_teacher"},
    {"40691", "毛哥"},
    {"40682", "xiaohaigui"},
    {"40683", "xiaohuli"},
    {"40684", "xiaotiane"},
    {"32105", "shulan"},
    {"40686", "xiaozhangyu"},
    {"32110", "xiongmao"},
    {"32099", "huahuajiang_prompt"},
    {"40693", "定制-福尔摩斯"},
    {"32103", "上影哪吒-自然版-英式英语"},
    {"32100", "球球英文"},
    {"32095", "爽朗男大-VC东东英语"},
    {"40726", "WAlulu"},
    {"40730", "hls"},
    {"40775", "宇树R1"},
    {"40779", "TCL复刻音色2.0"},
    {"40795", "上美影孙悟空私"},
    {"40796", "上美影黑猫警长私"},
    {"40801", "TCL复刻音色3.0"},
    {"40807", "TCL复刻音色4.0"},
    {"40808", "zdeer女声"},
    {"40809", "zdeer男声"},
    {"32102", "32102"},
    {"32097", "F08-少年-淘气型"},
    {"32116", "京造娃娃-录制"},
    {"40810", "西高地小狗"},
    {"32104", "xiaoxi_prompt"},
    {"40815", "云朵兔测试"},
    {"40819", "贝乐虎-原声"},
};

// 当前时间戳，格式 HH:mm:ss.zzz（cloud_page.py:1451）。
QString nowStamp()
{
    return QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss.zzz"));
}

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

// 音色下拉项文本："中文名 (编号)"；没有名字时只给编号（cloud_page.py:184-188）。
QString timbreLabel(const QString &voiceId, const QString &voiceName)
{
    // 业务条件：服务端只给了编号没有名字，下拉项就只显示编号。
    if (voiceName.isEmpty())
    {
        return voiceId;
    }
    return QStringLiteral("%1 (%2)").arg(voiceName, voiceId);
}

// 内置音色表的下拉项，顺序与源码字典的插入顺序一致（cloud_page.py:62-176）。
QStringList timbreLabels()
{
    static const QStringList labels = []
    {
        QStringList items;
        for (const TimbreItem &item : kTimbres)
        {
            items.append(timbreLabel(QString::fromUtf8(item.id), QString::fromUtf8(item.name)));
        }
        return items;
    }();
    return labels;
}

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

// 页面统一的样式：只用 qss，不引第三方控件（Gate 0 主题色，待 FB-439 换 token）。
QString pageStyleSheet()
{
    return QStringLiteral(
        "#cloudPage { background-color: #1e1e1e; }"
        "#cloudCredentialCard, #cloudChatCard, #cloudSynthCard, #cloudLogCard {"
        " background-color: #252526; border: 1px solid #3c3c3c; border-radius: 8px; }"
        "#cloudCardTitle { font-size: 11pt; font-weight: 600; color: #ffffff; }"
        "#cloudHint, #cloudBotIdLabel, #cloudFieldLabel, #cloudSynthStatus { color: #a0a0a0; }"
        "#cloudLinkPill { color: #a0a0a0; padding-left: 8px; }"
        "QLineEdit, QComboBox, QTextEdit, QPlainTextEdit {"
        " background-color: #2d2d30; color: #d4d4d4; border: 1px solid #3c3c3c;"
        " border-radius: 4px; padding: 2px 4px; selection-background-color: #04395e; }"
        "QLineEdit#cloudChatInput, QTextEdit#cloudChatInput { border: 1px solid #1177bb; }"
        "QPushButton { background-color: #2d2d30; color: #d4d4d4; border: 1px solid #3c3c3c;"
        " border-radius: 6px; padding: 4px 10px; }"
        "QPushButton:hover { background-color: #37373d; }"
        "QPushButton:checked { background-color: #04395e; color: #ffffff; }"
        "QPushButton#cloudSendButton { background-color: #0e639c; color: #ffffff; }"
        "QPushButton#cloudClearBotIdButton { background-color: #5a1d1d; color: #f48771; }"
        "QPlainTextEdit#cloudChatLog, QPlainTextEdit#cloudFrameLog {"
        " border: none; font-family: \"Consolas\", \"Microsoft YaHei UI\"; font-size: 9pt; }"
        "QTabBar::tab { color: #a0a0a0; padding: 3px 10px; border: 1px solid transparent;"
        " border-radius: 6px; }"
        "QTabBar::tab:selected { color: #ffffff; background-color: #04395e; }"
        "#cloudStatusBar { background-color: #252526; border-top: 1px solid #3c3c3c; }");
}
}

namespace pages
{
/*
 * TTS 与播书共用的播放通道：边收边写临时 mp3，攒够阈值才开播（对齐 cloud_page.py:191-300 的 TtsPlayer）。
 * 播放器不可用时 available() 为假，调用方按 Python「pygame 不可用」的文案降级，不影响落盘。
 */
struct CloudPage::Player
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

    bool available() const
    {
        return mciAvailable();
    }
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

// ---- 小工具 ---------------------------------------------------------------

// 取合成结果的落盘目录：单测可指到临时目录，默认 <数据目录>/mp3（cloud_page.py:421）。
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
    const char *color = kStatusColorIdle;
    switch (tone)
    {
    case Tone::Ok:
        color = kStatusColorOk;
        break;
    case Tone::Busy:
        color = kStatusColorBusy;
        break;
    case Tone::Error:
        color = kStatusColorError;
        break;
    default:
        break;
    }
    m_statusDot->setStyleSheet(QStringLiteral("background-color: %1; border-radius: 5px;")
                                   .arg(QLatin1String(color)));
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

// ---- 界面搭建 -------------------------------------------------------------

// 一张卡：圆角框 + 纵向内容区，bodyLayout 返回给调用方往里放控件。
QWidget *CloudPage::buildCard(const QString &objectName, QVBoxLayout **bodyLayout)
{
    QFrame *card = new QFrame(this);
    card->setObjectName(objectName);
    card->setFrameShape(QFrame::NoFrame);
    QVBoxLayout *layout = new QVBoxLayout(card);
    layout->setContentsMargins(kSpaceMd, kSpaceMd, kSpaceMd, kSpaceMd);
    layout->setSpacing(kSpaceSm);
    *bodyLayout = layout;
    return card;
}

// 卡片标题标签，字号加粗（theme.FS_MD + bold）。
QLabel *CloudPage::makeTitleLabel(const QString &text)
{
    QLabel *label = new QLabel(text, this);
    label->setObjectName(QStringLiteral("cloudCardTitle"));
    return label;
}

// 右对齐的浅色提示文字（theme.FS_XS + faint）。
QLabel *CloudPage::makeHintLabel(const QString &text)
{
    QLabel *label = new QLabel(text, this);
    label->setObjectName(QStringLiteral("cloudHint"));
    return label;
}

// 参数区字段名，浅色小字（cloud_page.py:766-779）。
QLabel *CloudPage::makeFieldLabel(const QString &text)
{
    QLabel *label = new QLabel(text, this);
    label->setObjectName(QStringLiteral("cloudFieldLabel"));
    return label;
}

// 凭据卡：标题行固定显示 botId 与「显示凭据」，展开后是 7 个字段（FB-380..385）。
QWidget *CloudPage::buildCredentialCard()
{
    QVBoxLayout *body = nullptr;
    QWidget *card = buildCard(QStringLiteral("cloudCredentialCard"), &body);

    QHBoxLayout *header = new QHBoxLayout();
    header->setSpacing(kSpaceMd);
    m_botIdLabel = new QLabel(QStringLiteral("botId: 未获取"), card);
    m_botIdLabel->setObjectName(QStringLiteral("cloudBotIdLabel"));
    m_credentialChip = new QPushButton(QStringLiteral("显示凭据"), card);
    m_credentialChip->setObjectName(QStringLiteral("cloudCredentialChip"));
    m_credentialChip->setCheckable(true);
    connect(m_credentialChip, &QPushButton::clicked, this, &CloudPage::toggleCredentialArea);
    header->addWidget(makeTitleLabel(QStringLiteral("JOYINSIDE 凭据")));
    header->addWidget(m_botIdLabel);
    header->addStretch(1);
    header->addWidget(m_credentialChip);
    body->addLayout(header);

    m_credentialFrame = buildCredentialBody(card);
    m_credentialFrame->setVisible(false);
    body->addWidget(m_credentialFrame);
    return card;
}

// 凭据折叠区：7 行「标签 + 输入框」与三个动作按钮（cloud_page.py:522-552）。
QWidget *CloudPage::buildCredentialBody(QWidget *parent)
{
    QWidget *frame = new QWidget(parent);
    frame->setObjectName(QStringLiteral("cloudCredentialBody"));
    QVBoxLayout *layout = new QVBoxLayout(frame);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(kSpaceXs);

    QGridLayout *grid = new QGridLayout();
    grid->setHorizontalSpacing(kSpaceSm);
    grid->setVerticalSpacing(kSpaceXs);
    grid->setColumnStretch(1, 1);
    int row = 0;
    for (const CredentialField &field : kCredentialFields)
    {
        QLineEdit *entry = new QLineEdit(frame);
        entry->setObjectName(QStringLiteral("cloudCredential_%1").arg(QLatin1String(field.key)));
        grid->addWidget(makeFieldLabel(QString::fromUtf8(field.label)), row, 0);
        grid->addWidget(entry, row, 1);
        m_credentialInputs.append(entry);
        m_credentialKeys.append(QString::fromUtf8(field.key));
        ++row;
    }
    layout->addLayout(grid);
    layout->addLayout(buildCredentialActions(frame));
    return frame;
}

// 凭据动作行：保存、重新加载、清除 botId，右侧固定提示（cloud_page.py:537-552）。
QHBoxLayout *CloudPage::buildCredentialActions(QWidget *parent)
{
    QHBoxLayout *actions = new QHBoxLayout();
    actions->setSpacing(kSpaceSm);
    QPushButton *save = new QPushButton(QStringLiteral("保存凭据"), parent);
    save->setObjectName(QStringLiteral("cloudSaveCredentialsButton"));
    QPushButton *reload = new QPushButton(QStringLiteral("重新加载"), parent);
    reload->setObjectName(QStringLiteral("cloudReloadCredentialsButton"));
    QPushButton *clear = new QPushButton(QStringLiteral("清除 botId"), parent);
    clear->setObjectName(QStringLiteral("cloudClearBotIdButton"));
    connect(save, &QPushButton::clicked, this, &CloudPage::saveCredentials);
    connect(reload, &QPushButton::clicked, this, &CloudPage::reloadCredentials);
    connect(clear, &QPushButton::clicked, this, &CloudPage::clearBotId);
    actions->addWidget(save);
    actions->addWidget(reload);
    actions->addWidget(clear);
    actions->addWidget(makeHintLabel(QStringLiteral("换产品时需清除旧 botId 重新获取")));
    actions->addStretch(1);
    return actions;
}

// 对话卡：连接行、文字输入框、发送/打断动作行（cloud_page.py:600-668）。
QWidget *CloudPage::buildChatCard()
{
    QVBoxLayout *body = nullptr;
    QWidget *card = buildCard(QStringLiteral("cloudChatCard"), &body);

    QHBoxLayout *header = new QHBoxLayout();
    header->addWidget(makeTitleLabel(QStringLiteral("文字对话")));
    header->addStretch(1);
    header->addWidget(makeHintLabel(QStringLiteral("回车发送，Shift+回车换行")));
    body->addLayout(header);
    body->addLayout(buildConnectRow(card));

    m_chatInput = new QTextEdit(card);
    m_chatInput->setObjectName(QStringLiteral("cloudChatInput"));
    m_chatInput->setAcceptRichText(false);
    m_chatInput->setLineWrapMode(QTextEdit::WidgetWidth);
    m_chatInput->setMinimumHeight(kChatInputMinHeight);
    body->addWidget(m_chatInput, 1);

    QHBoxLayout *actions = new QHBoxLayout();
    actions->setSpacing(kSpaceSm);
    m_sendButton = new QPushButton(QStringLiteral("发送"), card);
    m_sendButton->setObjectName(QStringLiteral("cloudSendButton"));
    m_interruptButton = new QPushButton(QStringLiteral("打断"), card);
    m_interruptButton->setObjectName(QStringLiteral("cloudInterruptButton"));
    connect(m_sendButton, &QPushButton::clicked, this, &CloudPage::sendTextChat);
    connect(m_interruptButton, &QPushButton::clicked, this, &CloudPage::interruptReply);
    actions->addWidget(m_sendButton);
    actions->addWidget(m_interruptButton);
    actions->addStretch(1);
    body->addLayout(actions);
    return card;
}

// 连接行：连接、断开两个按钮与链路状态（cloud_page.py:627-640）。
QHBoxLayout *CloudPage::buildConnectRow(QWidget *parent)
{
    QHBoxLayout *row = new QHBoxLayout();
    row->setSpacing(kSpaceSm);
    m_connectButton = new QPushButton(QStringLiteral("连接"), parent);
    m_connectButton->setObjectName(QStringLiteral("cloudConnectButton"));
    QPushButton *disconnect = new QPushButton(QStringLiteral("断开"), parent);
    disconnect->setObjectName(QStringLiteral("cloudDisconnectButton"));
    m_linkPill = new QLabel(QStringLiteral("未连接"), parent);
    m_linkPill->setObjectName(QStringLiteral("cloudLinkPill"));
    connect(m_connectButton, &QPushButton::clicked, this, &CloudPage::connectCloud);
    connect(disconnect, &QPushButton::clicked, this, &CloudPage::disconnectCloud);
    row->addWidget(m_connectButton);
    row->addWidget(disconnect);
    row->addWidget(m_linkPill);
    row->addStretch(1);
    return row;
}

// 合成卡：动作行、文本框、用法说明与参数区（cloud_page.py:703-824）。
QWidget *CloudPage::buildSynthCard()
{
    QVBoxLayout *body = nullptr;
    QWidget *card = buildCard(QStringLiteral("cloudSynthCard"), &body);

    QHBoxLayout *header = new QHBoxLayout();
    header->addWidget(makeTitleLabel(QStringLiteral("TTS 合成")));
    header->addStretch(1);
    header->addWidget(makeHintLabel(QStringLiteral("结果保存到 mp3/ 目录")));
    body->addLayout(header);
    body->addLayout(buildSynthActions(card));

    m_synthText = new QTextEdit(card);
    m_synthText->setObjectName(QStringLiteral("cloudSynthText"));
    m_synthText->setAcceptRichText(false);
    m_synthText->setLineWrapMode(QTextEdit::WidgetWidth);
    m_synthText->setMinimumHeight(kChatInputMinHeight);
    m_synthText->setMaximumHeight(kSynthTextMaxHeight);
    body->addWidget(m_synthText);
    body->addWidget(makeHintLabel(QStringLiteral("批量合成: 每行一条文本, 逐条合成保存")));
    body->addLayout(buildSynthParams(card));
    return card;
}

// 合成动作行：合成、批量合成、试听与右侧状态文字（cloud_page.py:727-742）。
QHBoxLayout *CloudPage::buildSynthActions(QWidget *parent)
{
    QHBoxLayout *actions = new QHBoxLayout();
    actions->setSpacing(kSpaceSm);
    QPushButton *single = new QPushButton(QStringLiteral("合成"), parent);
    single->setObjectName(QStringLiteral("cloudSynthButton"));
    QPushButton *batch = new QPushButton(QStringLiteral("批量合成"), parent);
    batch->setObjectName(QStringLiteral("cloudBatchSynthButton"));
    QPushButton *preview = new QPushButton(QStringLiteral("试听"), parent);
    preview->setObjectName(QStringLiteral("cloudPreviewButton"));
    m_synthStatus = new QLabel(QString(), parent);
    m_synthStatus->setObjectName(QStringLiteral("cloudSynthStatus"));
    connect(single, &QPushButton::clicked, this, [this]() { beginSynth(false); });
    connect(batch, &QPushButton::clicked, this, [this]() { beginSynth(true); });
    connect(preview, &QPushButton::clicked, this, &CloudPage::previewLastSynth);
    actions->addWidget(single);
    actions->addWidget(batch);
    actions->addWidget(preview);
    actions->addWidget(m_synthStatus, 1);
    return actions;
}

// 参数区两行：音色/音量/语速/采样率，音调/情绪与引擎参数说明（cloud_page.py:781-818）。
QGridLayout *CloudPage::buildSynthParams(QWidget *parent)
{
    QGridLayout *grid = new QGridLayout();
    grid->setHorizontalSpacing(kSpaceMd);
    grid->setVerticalSpacing(kSpaceXs);
    // 参数只占左边，多余宽度留给末尾的空列，字段之间才不会出现大片空白。
    grid->setColumnStretch(kParamStretchColumn, 1);
    addTimbreRow(grid, parent);
    addEmotionRow(grid, parent);
    return grid;
}

// 参数区第一行：音色、音量、语速、采样率（cloud_page.py:781-801）。
void CloudPage::addTimbreRow(QGridLayout *grid, QWidget *parent)
{
    m_voiceCombo = new QComboBox(parent);
    m_voiceCombo->setObjectName(QStringLiteral("cloudVoiceCombo"));
    m_voiceCombo->setEditable(true);
    m_voiceCombo->setMinimumWidth(kVoiceComboWidth);
    m_voiceCombo->addItems(timbreLabels());
    m_voiceCombo->setCurrentText(QStringLiteral("小犀 (40228)"));
    m_volumeEdit = makeParamEntry(parent, QStringLiteral("cloudVolumeEdit"), QStringLiteral("5"));
    m_speedEdit = makeParamEntry(parent, QStringLiteral("cloudSpeedEdit"), QStringLiteral("1.0"));
    m_sampleRateCombo = new QComboBox(parent);
    m_sampleRateCombo->setObjectName(QStringLiteral("cloudSampleRateCombo"));
    m_sampleRateCombo->setMinimumWidth(kSampleRateComboWidth);
    for (const char *rate : kSampleRates)
    {
        m_sampleRateCombo->addItem(QLatin1String(rate));
    }
    m_sampleRateCombo->setCurrentText(QStringLiteral("16000"));

    grid->addWidget(makeFieldLabel(QStringLiteral("音色")), 0, 0);
    grid->addWidget(m_voiceCombo, 0, 1);
    grid->addWidget(makeFieldLabel(QStringLiteral("音量0.5-10")), 0, 2);
    grid->addWidget(m_volumeEdit, 0, 3);
    grid->addWidget(makeFieldLabel(QStringLiteral("语速0.8-1.2")), 0, 4);
    grid->addWidget(m_speedEdit, 0, 5);
    grid->addWidget(makeFieldLabel(QStringLiteral("采样率")), 0, 6);
    grid->addWidget(m_sampleRateCombo, 0, 7);
}

// 参数区第二行：音调、情绪与引擎参数说明（cloud_page.py:803-818）。
void CloudPage::addEmotionRow(QGridLayout *grid, QWidget *parent)
{
    m_pitchCombo = new QComboBox(parent);
    m_pitchCombo->setObjectName(QStringLiteral("cloudPitchCombo"));
    m_pitchCombo->setMinimumWidth(kPitchComboWidth);
    for (int value = kPitchFirst; value <= kPitchLast; ++value)
    {
        m_pitchCombo->addItem(QString::number(value));
    }
    m_pitchCombo->setCurrentText(QStringLiteral("0"));
    m_emotionCombo = new QComboBox(parent);
    m_emotionCombo->setObjectName(QStringLiteral("cloudEmotionCombo"));
    m_emotionCombo->setEditable(true);
    m_emotionCombo->setMinimumWidth(kEmotionComboWidth);
    for (const EmotionItem &item : kEmotions)
    {
        m_emotionCombo->addItem(QStringLiteral("%1 (%2)")
                                    .arg(QString::fromUtf8(item.name), QLatin1String(item.code)));
    }
    m_emotionCombo->setCurrentText(QStringLiteral("中立 (0)"));

    grid->addWidget(makeFieldLabel(QStringLiteral("音调-5~5")), 1, 0);
    grid->addWidget(m_pitchCombo, 1, 1);
    grid->addWidget(makeFieldLabel(QStringLiteral("情绪")), 1, 2);
    grid->addWidget(m_emotionCombo, 1, 3);
    grid->addWidget(makeHintLabel(QStringLiteral("(音调/情绪为官方引擎参数, WS 协议未公开, 可能不生效)")),
                    1, 4, 1, 4);
}

// 参数区的小输入框，宽 6 列（cloud_page.py:790-796）。
QLineEdit *CloudPage::makeParamEntry(QWidget *parent, const QString &objectName, const QString &text)
{
    QLineEdit *entry = new QLineEdit(parent);
    entry->setObjectName(objectName);
    entry->setMaximumWidth(kParamEntryWidth);
    entry->setText(text);
    return entry;
}

// 日志卡：分页标签 + 两页日志 + 清空/复制（cloud_page.py:936-1008）。
QWidget *CloudPage::buildLogCard()
{
    QVBoxLayout *body = nullptr;
    QWidget *card = buildCard(QStringLiteral("cloudLogCard"), &body);
    buildLogTabRow(card, body);

    m_logPages = new QStackedWidget(card);
    m_logPages->setObjectName(QStringLiteral("cloudLogPages"));
    m_chatLog = makeLogView(QStringLiteral("cloudChatLog"), m_logPages);
    m_frameLog = makeLogView(QStringLiteral("cloudFrameLog"), m_logPages);
    m_logPages->addWidget(m_chatLog);
    m_logPages->addWidget(m_frameLog);
    body->addWidget(m_logPages, 1);
    m_logTabs->setCurrentIndex(0);
    return card;
}

// 日志卡的表头与分页标签行：标题、说明、两个分页标签与清空/复制按钮（cloud_page.py:951-971）。
void CloudPage::buildLogTabRow(QWidget *card, QVBoxLayout *body)
{
    QHBoxLayout *header = new QHBoxLayout();
    header->addWidget(makeTitleLabel(QStringLiteral("日志")));
    header->addStretch(1);
    header->addWidget(makeHintLabel(QStringLiteral("对话=收发摘要，原始帧=报文原文")));
    body->addLayout(header);

    m_logTabs = new QTabBar(card);
    m_logTabs->setObjectName(QStringLiteral("cloudLogTabs"));
    m_logTabs->setDrawBase(false);
    m_logTabs->addTab(QStringLiteral("对话"));
    m_logTabs->addTab(QStringLiteral("原始帧"));
    QPushButton *clear = new QPushButton(QStringLiteral("清空"), card);
    clear->setObjectName(QStringLiteral("cloudClearLogButton"));
    QPushButton *copy = new QPushButton(QStringLiteral("复制"), card);
    copy->setObjectName(QStringLiteral("cloudCopyLogButton"));
    connect(clear, &QPushButton::clicked, this, &CloudPage::clearCurrentLog);
    connect(copy, &QPushButton::clicked, this, &CloudPage::copyCurrentLog);
    connect(m_logTabs, &QTabBar::currentChanged, this, &CloudPage::showLogTab);

    QHBoxLayout *tabRow = new QHBoxLayout();
    tabRow->setSpacing(kSpaceSm);
    tabRow->addWidget(m_logTabs);
    tabRow->addStretch(1);
    tabRow->addWidget(clear);
    tabRow->addWidget(copy);
    body->addLayout(tabRow);
}

// 一页只读日志框：不换行折叠、按词换行（cloud_page.py:984-990）。
QPlainTextEdit *CloudPage::makeLogView(const QString &objectName, QWidget *parent)
{
    QPlainTextEdit *view = new QPlainTextEdit(parent);
    view->setObjectName(objectName);
    view->setReadOnly(true);
    view->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    return view;
}

// 页面主体：上半控制区（可滚动）+ 下半日志区（cloud_page.py:449-462）。
QWidget *CloudPage::buildBody()
{
    QSplitter *splitter = new QSplitter(Qt::Vertical, this);
    splitter->setObjectName(QStringLiteral("cloudSplitter"));
    splitter->setChildrenCollapsible(false);
    QWidget *controls = buildControlsArea();
    controls->setMinimumHeight(kControlsMinHeight);
    QWidget *log = buildLogCard();
    log->setMinimumHeight(kLogMinHeight);
    splitter->addWidget(controls);
    splitter->addWidget(log);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    return splitter;
}

// 控制区滚动容器：窗口变矮时靠滚动条看全三张卡（cloud_page.py:455-460）。
QWidget *CloudPage::buildControlsArea()
{
    QScrollArea *scroll = new QScrollArea(this);
    scroll->setObjectName(QStringLiteral("cloudControlsScroll"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    QWidget *body = new QWidget(scroll);
    body->setObjectName(QStringLiteral("cloudControlsBody"));
    QVBoxLayout *layout = new QVBoxLayout(body);
    layout->setContentsMargins(kSpaceLg, kSpaceLg, kSpaceSm, kSpaceSm);
    layout->setSpacing(kSpaceMd);
    layout->addWidget(buildCredentialCard());
    layout->addWidget(buildChatCard(), 1);
    layout->addWidget(buildSynthCard());
    scroll->setWidget(body);
    return scroll;
}

// 底部状态条：状态点 + 状态文字，先占住底部（cloud_page.py:442-447）。
void CloudPage::buildStatusBar(QVBoxLayout *pageLayout)
{
    QWidget *bar = new QWidget(this);
    QHBoxLayout *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(kSpaceMd, kSpaceXs, kSpaceMd, kSpaceXs);
    layout->setSpacing(kSpaceSm);
    m_statusDot = new QLabel(bar);
    m_statusDot->setObjectName(QStringLiteral("cloudStatusDot"));
    m_statusDot->setFixedSize(kStatusDotSize, kStatusDotSize);
    m_statusText = new QLabel(QStringLiteral("就绪"), bar);
    m_statusText->setObjectName(QStringLiteral("cloudStatusText"));
    layout->addWidget(m_statusDot);
    layout->addWidget(m_statusText);
    layout->addStretch(1);
    pageLayout->addWidget(bar);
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

// 有声书下发事件：PLAY 记参数并按 includeTTS 决定是否立刻开始，STOP 停止（FB-433）。
void CloudPage::handleBookEvent(const QString &eventType, const QJsonObject &eventData)
{
    // 业务条件：下发播书，先落参数再决定什么时候开始下载。
    if (eventType == QLatin1String("AUDIO_BOOK_PLAY"))
    {
        m_book.bookId = eventData.value(QStringLiteral("bookId")).toString();
        m_book.chapterId = eventData.value(QStringLiteral("chapterId")).toString();
        m_book.url = eventData.value(QStringLiteral("audioURL")).toString();
        m_book.includeTts = eventData.value(QStringLiteral("includeTTS")).toBool(true);
        m_book.started = false;
        appendChatLine(QStringLiteral("云端下发播书: book=%1 chapter=%2 includeTTS=%3")
                           .arg(m_book.bookId, m_book.chapterId,
                                m_book.includeTts ? QStringLiteral("True") : QStringLiteral("False")));
        // 业务条件：没有前导 TTS，直接开始下载播放。
        if (!m_book.includeTts)
        {
            startBook();
        }
        return;
    }
    // 业务条件：下发停止播书。
    if (eventType == QLatin1String("AUDIO_BOOK_STOP"))
    {
        appendChatLine(QStringLiteral("云端下发停止播书"));
        stopBook();
        return;
    }
    // AUDIO_BOOK_PANG 是服务端保活回执，源码直接忽略。
}

// 开始播书：上行 AUDIO_BOOK_PLAY 并起章节下载（FB-434）。
void CloudPage::startBook()
{
    // 业务条件：没有音频地址或已经启动过，不重复上行。
    if (m_book.url.isEmpty() || m_book.started)
    {
        return;
    }
    m_book.started = true;
    appendChatLine(QStringLiteral("开始播书: 上行 AUDIO_BOOK_PLAY, 下载章节音频 ..."));
    m_client->bookPlay(m_book.bookId, m_book.chapterId);
    startBookDownload();
}

// 拉章节音频到临时文件（FB-435）：超时 30 秒，边收边写。
void CloudPage::startBookDownload()
{
    m_bookTempPath = QDir::tempPath() + QLatin1Char('/') + QLatin1String(kBookTempName);
    m_bookFile = new QFile(m_bookTempPath, this);
    // 业务条件：临时文件打不开，按播书失败收尾。
    if (!m_bookFile->open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        appendFrameLine(QStringLiteral("E"), QStringLiteral("播书失败: 写不了临时文件"));
        clearBook();
        return;
    }
    QNetworkRequest request{QUrl(m_book.url)};
    request.setTransferTimeout(kBookDownloadTimeoutMs);
    m_bookReply = m_network->get(request);
    connect(m_bookReply, &QNetworkReply::readyRead, this, [this]()
    {
        // 业务条件：文件还开着就把新收到的字节写进去。
        if (m_bookFile != nullptr)
        {
            m_bookFile->write(m_bookReply->readAll());
        }
    });
    connect(m_bookReply, &QNetworkReply::finished, this, &CloudPage::onBookDownloadFinished);
}

// 章节下载结束：失败记「播书失败」，成功就等本机播放空闲（FB-435）。
void CloudPage::onBookDownloadFinished()
{
    // 先把成员摘下来再处理：abort() 会同步再发一次 finished，不摘指针就会重入。
    QNetworkReply *reply = m_bookReply;
    QFile *file = m_bookFile;
    m_bookReply = nullptr;
    m_bookFile = nullptr;
    if (reply != nullptr)
    {
        reply->disconnect(this);
    }
    if (file != nullptr)
    {
        file->close();
        file->deleteLater();
    }
    QString error;
    // 业务条件：回复对象还在且出错，取原因文本。
    if (reply != nullptr && reply->error() != QNetworkReply::NoError)
    {
        error = reply->errorString();
    }
    if (reply != nullptr)
    {
        reply->deleteLater();
    }
    // 业务条件：下载失败，按源码往原始帧写「播书失败: <原因>」并放弃这一本。
    if (!error.isEmpty())
    {
        appendFrameLine(QStringLiteral("E"), QStringLiteral("播书失败: %1").arg(error));
        clearBook();
        return;
    }
    // 业务条件：播放通道不可用，按 Python「pygame 不可用」的口径记一条并放弃。
    if (!m_player->available())
    {
        appendChatLine(QStringLiteral("TTS 播放不可用, 无法播放有声书"));
        clearBook();
        return;
    }
    waitForTtsIdle(BookWaitPurpose::BeforeStart);
}

// 等本机播放空闲：100 毫秒一拍，直到空闲或到上限（cloud_page.py:1384-1389、1406-1409）。
void CloudPage::waitForTtsIdle(BookWaitPurpose purpose)
{
    m_bookWaitPurpose = purpose;
    m_bookWaitTicks = 0;
    m_bookWaitTimer->start();
}

// 等空闲的轮询回调：空闲后按用途开播或从头重放（FB-435、FB-437）。
void CloudPage::bookWaitTick()
{
    m_bookWaitTicks += 1;
    const int limit = (m_bookWaitPurpose == BookWaitPurpose::BeforeStart) ? kBookWaitStartTicks
                                                                         : kBookWaitBargeTicks;
    // 业务条件：本机还在放声音且没等够上限，继续等下一拍。
    if (m_player->busy() && m_bookWaitTicks < limit)
    {
        return;
    }
    m_bookWaitTimer->stop();
    // 业务条件：等的是「开始放书」，直接开播。
    if (m_bookWaitPurpose == BookWaitPurpose::BeforeStart)
    {
        beginBookPlayback();
        return;
    }
    // 业务条件：等的是「被 TTS 顶替后重放」，书还在就从头重放并继续保活。
    if (!m_bookTempPath.isEmpty() && m_player->playBook(m_bookTempPath))
    {
        m_bookPingTimer->start();
    }
}

// 真正开始放书：开播并起 1 秒保活（FB-435）。
void CloudPage::beginBookPlayback()
{
    // 业务条件：播不了（文件坏、没有播放设备），记一条并放弃这一本。
    if (!m_player->playBook(m_bookTempPath))
    {
        appendChatLine(QStringLiteral("TTS 播放不可用, 无法播放有声书"));
        clearBook();
        return;
    }
    appendChatLine(QStringLiteral("🎵 有声书开始播放"));
    m_bookPingTimer->start();
}

// 播书保活：每秒上行一次 PING，并判断书是播完还是被 TTS 顶替（FB-436、FB-437）。
void CloudPage::bookPingTick()
{
    m_client->bookPing();
    // 业务条件：书还在播，只发保活。
    if (m_player->bookPlaying())
    {
        return;
    }
    // 业务条件：本轮 TTS 播过（用户插话触发的 barge-in），书是被顶替的，不算播完。
    if (m_player->ttsWasPlaying())
    {
        m_player->resetTtsFlag();
        waitForTtsIdle(BookWaitPurpose::AfterBargeIn);
        return;
    }
    finishBookNaturally();
}

// 自然播完：补发 finish=true 的 STOP 并清状态（FB-436）。
void CloudPage::finishBookNaturally()
{
    m_bookPingTimer->stop();
    m_bookWaitTimer->stop();
    // 业务条件：还连着且当前这本书没被换掉，才补发播完上报。
    if (m_client->isConnected() && !m_book.bookId.isEmpty())
    {
        m_client->bookStop(m_book.bookId, m_book.chapterId, 0, true);
    }
    appendChatLine(QStringLiteral("有声书播放结束"));
    clearBook();
}

// 停止播书：停保活、停播放、按连接状决定是否上行 finish=false 的 STOP（FB-438）。
void CloudPage::stopBook()
{
    m_bookPingTimer->stop();
    m_bookWaitTimer->stop();
    m_player->stopBook();
    // 业务条件：还连着且有当前书，才上行「停止」帧。
    if (m_client->isConnected() && !m_book.bookId.isEmpty())
    {
        m_client->bookStop(m_book.bookId, m_book.chapterId, 0, false);
    }
    appendChatLine(QStringLiteral("有声书已停止"));
    clearBook();
}

// 清掉当前书参数与下载句柄；不动上行帧，调用方决定发什么。
void CloudPage::clearBook()
{
    m_book = BookState();
    m_bookTempPath.clear();
    // 先摘成员再 abort：abort() 会同步触发 finished，重入时不能还看到旧指针。
    QNetworkReply *reply = m_bookReply;
    QFile *file = m_bookFile;
    m_bookReply = nullptr;
    m_bookFile = nullptr;
    if (reply != nullptr)
    {
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
    if (file != nullptr)
    {
        file->close();
        file->deleteLater();
    }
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
