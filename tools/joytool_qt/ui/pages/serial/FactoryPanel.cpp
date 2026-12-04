#include "pages/serial/FactoryPanel.h"

#include <QApplication>
#include <QByteArray>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFontMetrics>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QMutex>
#include <QMutexLocker>
#include <QPlainTextEdit>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSplitter>
#include <QTimer>
#include <QVBoxLayout>
#include <QVector>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <optional>

#include "model/log_buffer.h"
#include "model/paths.h"
#include "model/settings.h"
#include "pages/serial/SerialBus.h"
#include "protocol/at.h"
#include "widgets/controls.h"
#include "widgets/theme.h"

/*
 * 产测页与产测流程（对外行为见 FactoryPanel.h）。
 * 数据流向（箭头向右表示调用/数据方向）：
 *   启动按钮 ─► toggleFactory ─[校验 5 条]─► saveConfig ─► std::thread(FactorySequencer::run)
 *   FactorySequencer ─► sendAtAndWait ─► 串口 ─[回包]─► FactorySequencer ─► FactoryMailbox::post
 *   FactoryMailbox ─► drainEvents(50ms 定时器) ─► 步骤行 / 徽章 / 产测日志 / 人工按钮
 *   人工按钮 ─► condition_variable ─► FactorySequencer::waitManual
 *   恢复出厂按钮 ─► notice(Question) ─► writeAt(0x0203) ─► 串口
 * 为什么中间隔一层信箱：worker 线程不许碰控件，也不许碰 LogBuffer（它只在界面线程用）。
 * 函数目录（按定义顺序）：
 *   nowHms / paintRole / parseVersion / wifiPayload / boolText   纯工具
 *   FactoryMailbox::post / take                                  worker → 界面邮箱
 *   FactorySequencer 的五个步骤 + query/waitManual/收尾          一轮产测
 *   FactoryPanel 的造卡片、校验、事件落地、恢复出厂、停机         界面
 * 基线：FB-204..FB-253。
 */
namespace pages
{
namespace
{
/* 产测命令字与阈值，逐字对齐 serial_page.py:229-252；数字具名，避免散落在流程里。 */
constexpr quint16 kAidFactoryReset = 0x0203;
constexpr quint16 kAidEnter = 0x0F01;
constexpr quint16 kAidWriteWifi = 0x0F02;
constexpr quint16 kAidReadVersion = 0x0F03;
constexpr quint16 kAidReadWifi = 0x0F04;
constexpr quint16 kAidAudio = 0x0F06;
constexpr int kStatusOk = 0;              /* 0F01/0F02 回包首字节 0 = 成功 */
constexpr int kWifiConnected = 0;         /* 0F04 回包 0 = 已连接 */
constexpr int kWifiFailed = 3;            /* 0F04 回包 3 = 失败 */
constexpr int kAudioStop = 0x00;          /* 0F06 负载 0 = 停回环 */
constexpr int kAudioLoop = 0x03;          /* 0F06 负载 3 = MIC+SPK 回环 */
constexpr int kSsidMaxBytes = 31;         /* WiFi 名 UTF-8 字节上限 */
constexpr int kPwdMaxBytes = 63;          /* WiFi 密码 UTF-8 字节上限 */
constexpr int kRespTimeoutMs = 3000;      /* 单条命令回包超时 */
constexpr int kWifiPollMs = 1000;         /* WiFi 状态轮询间隔 */
constexpr int kWifiTimeoutMs = 30000;     /* WiFi 连接总超时 */
constexpr int kManualTimeoutMs = 120000;  /* 人工判定上限 */
constexpr int kManualPollMs = 100;        /* 人工判定每次最多睡这么久，好及时响应取消 */
constexpr int kSleepSliceMs = 50;         /* 可取消 sleep 的片长 */
constexpr int kDrainMs = 50;              /* 信箱轮询节拍 */
constexpr int kStopWaitMs = 6000;         /* 停机时等 worker 退出的上限 */
constexpr int kProcessSliceMs = 20;       /* 停机转事件循环的单片时长 */
constexpr int kHintWrapPx = 420;          /* 人工提示的换行宽 (serial_page.py:4815) */
constexpr int kEntryChars = 22;           /* 两个输入框宽 (serial_page.py:4779、4783) */
constexpr std::array<int, 3> kMinVersion{2, 1, 1};  /* 支持的最低固件版本 */
const char kMinVersionText[] = "V2.1.1";            /* 版本门槛的展示串 */

/* 判定结果五行的键与文案，逐字对齐 serial_page.py:4836-4838。 */
struct StepDef
{
    const char *key;   /* 步骤键，事件与颜色表都用它 */
    const char *name;  /* 行文案（含圈号） */
};

constexpr StepDef kStepDefs[] =
{
    {"version",   "① 固件版本"},
    {"enter",     "② 进入产测"},
    {"wifi_send", "③ 下发 WiFi"},
    {"wifi_conn", "④ WiFi 连接"},
    {"loop",      "⑤ 回环 (MIC+SPK)"},
};
constexpr int kStepCount = static_cast<int>(sizeof(kStepDefs) / sizeof(kStepDefs[0]));

/* 一条界面更新：kind 决定后面哪些字段有效，与 worker 的 _factory_ui 元组一一对应。 */
struct FactoryEvent
{
    enum Kind
    {
        Step,       // 刷新一个步骤行
        Verdict,    // 刷新总判定徽章
        Log,        // 产测日志追加一行
        Manual,     // 进入人工判定阶段（启用两个按钮）
        ManualDone, // 人工判定阶段结束
        StopLoop,   // 下发一帧停回环
        Finish      // 本轮收尾，还原启动按钮
    };

    Kind kind = Log;   /* 这条事件让界面做什么 */
    QString key;       /* Step：步骤键 */
    QString state;     /* Step：run/ok/ng/idle */
    QString text;      /* Step 状态文字 / Log 正文 / Manual 提示 */
    QString verdict;   /* Verdict：testing/PASS/FAIL/idle */
};

/* worker 与界面之间的单向信箱：worker 只追加，界面线程定时整批取走。 */
class FactoryMailbox
{
public:
    /* 追加一条事件。参数说明：event 要投给界面的更新。返回：无。 */
    void post(const FactoryEvent &event)
    {
        QMutexLocker locker(&m_lock);
        m_events.append(event);
    }

    /* 取走当前全部事件。返回：按投递顺序排列的事件。 */
    QVector<FactoryEvent> take()
    {
        QMutexLocker locker(&m_lock);
        QVector<FactoryEvent> events;
        events.swap(m_events);
        return events;
    }

private:
    QMutex m_lock;                  /* 保护 m_events：worker 写、界面线程读 */
    QVector<FactoryEvent> m_events; /* 还没被界面取走的事件 */
};

/* 日志行首时间戳 HH:MM:SS，对齐 Python _now_hms (serial_page.py:4919)。 */
QString nowHms()
{
    return QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss"));
}

/* 版本门槛的展示串，多行日志都要用。 */
QString minVersionText()
{
    return QString::fromLatin1(kMinVersionText);
}

/* 造一个字段名标签：小字号，对齐 Python _mk_caption。参数：text 文案，parent 父控件。返回：标签。 */
QLabel *makeCaption(const QString &text, QWidget *parent)
{
    QLabel *label = new QLabel(text, parent);
    label->setObjectName(QStringLiteral("factoryCaption"));
    label->setFont(widgets::theme::uiFont(widgets::theme::FS_SM));
    return label;
}

/* 按语义角色给标签上色；role 是 theme 的 token（ok/warn/danger/faint/muted）。 */
void paintRole(QLabel *label, const QString &role)
{
    if (label == nullptr)
    {
        return;
    }
    label->setStyleSheet(QStringLiteral("color: %1;").arg(widgets::theme::getColor(role)));
}

/* 从版本串里抓连续三段数字：'V2.1.1-dirty' 也得 (2,1,1) (serial_page.py:4999-5005)。 */
std::optional<std::array<int, 3>> parseVersion(const QString &text)
{
    static const QRegularExpression pattern(QStringLiteral("(\\d+)\\.(\\d+)\\.(\\d+)"));
    const QRegularExpressionMatch match = pattern.match(text);
    /* 业务条件：整串里找不到三段连续数字，就当版本串无效。 */
    if (!match.hasMatch())
    {
        return std::nullopt;
    }
    return std::array<int, 3>{match.captured(1).toInt(), match.captured(2).toInt(),
                              match.captured(3).toInt()};
}

/* 0F02 负载：[ssid 字节数][ssid][密码字节数][密码]，两个长度各占 1 字节 (serial_page.py:4993-4997)。 */
QByteArray wifiPayload(const QString &ssid, const QString &pwd)
{
    const QByteArray ssidBytes = ssid.toUtf8();
    const QByteArray pwdBytes = pwd.toUtf8();
    QByteArray payload;
    payload.append(static_cast<char>(ssidBytes.size()));
    payload.append(ssidBytes);
    payload.append(static_cast<char>(pwdBytes.size()));
    payload.append(pwdBytes);
    return payload;
}

/* 布尔值写成 Python 那样的 True/False，供终判日志括号内使用。 */
QString boolText(bool value)
{
    return value ? QStringLiteral("True") : QStringLiteral("False");
}

/* 叫醒还在等人工确认的 worker，别让它对着已取消的一轮等满 120 秒。 */
void wakeManual(FactoryRun &run);
}

/* 一轮产测的运行状态：取消标志、终判标志、人工判定与信箱。 */
struct FactoryRun
{
    FactoryMailbox mailbox;              /* worker 投给界面的更新 */
    std::atomic<bool> cancelled{false};  /* 用户点了停止或串口断开 */
    std::atomic<bool> finished{false};   /* worker 已收尾，界面可以 join */
    std::mutex manualLock;               /* 保护 manualResult */
    std::condition_variable manualCv;    /* 人工判定结果到达 */
    int manualResult = 0;                /* 0 未判定、1 正常、-1 异常 */
};

namespace
{
/*
 * 一轮产测的执行者（子线程）：五步序列、回包等待与人工判定都在这里。
 * 只碰总线和信箱：sendAtAndWait 本来就只允许子线程调用，界面不会因为它卡住。
 */
class FactorySequencer
{
public:
    /* 绑定总线与本轮状态。参数说明：bus 串口总线，run 本轮状态与信箱。 */
    FactorySequencer(SerialBus *bus, const std::shared_ptr<FactoryRun> &run);

    /* 跑完 ①..⑤ 并收尾（对应 _factory_worker）。参数说明：ssid 已去空格，pwd 原值。返回：无。 */
    void run(const QString &ssid, const QString &pwd);

private:
    /* 一轮的判定结果：两项都真才是 PASS。 */
    struct Result
    {
        bool wifi = false;  /* ④ WiFi 连上了 */
        bool loop = false;  /* ⑤ 人工判定为正常 */
    };

    /* ① 读版本并过版本门槛。返回：false 表示整轮产测到此结束。 */
    bool stepVersion();
    /* ② 进入产测，看回包首字节 status。返回：false 表示到此结束。 */
    bool stepEnter();
    /* ③ 下发 WiFi 名与密码。参数说明：ssid/pwd 同 run。返回：false 表示到此结束。 */
    bool stepSendWifi(const QString &ssid, const QString &pwd);
    /* ④ 轮询 WiFi 连接状态。参数说明：results 写回 wifi 结果。返回：false 表示设备离线或已取消。 */
    bool stepWaitWifi(Result *results);
    /* ④ 的轮询循环。返回：1 已连接、0 未连接（含取消）、-1 设备离线（步骤行已写「设备离线」）。 */
    int pollWifiUntilConnected();
    /* ⑤ 回环 + 人工确认。参数说明：results 写回 loop 结果。返回：无。 */
    void stepLoop(Result *results);
    /* 五步按顺序走，任一步失败就停。参数说明：results 收结果。返回：无。 */
    void runSteps(const QString &ssid, const QString &pwd, Result *results);
    /* 发一条命令并等回包。参数说明：aid 命令字，payload 负载，replyOut 回包负载。返回：false 表示没回包。 */
    bool query(quint16 aid, const QByteArray &payload, QByteArray *replyOut);
    /* 等人工确认。参数说明：hint 提示文案。返回：1 正常、-1 异常、0 超时或取消。 */
    int waitManual(const QString &hint);
    /* 按 50 毫秒一片睡，取消时马上返回。参数说明：ms 总时长。返回：无。 */
    void sleepCancellable(int ms);
    /* 这一轮是否已被请求取消。返回：布尔。 */
    bool isCancelled() const;
    /* 往信箱投一条任意事件。参数说明：五个字段与 FactoryEvent 同义。返回：无。 */
    void post(FactoryEvent::Kind kind, const QString &key = QString(), const QString &state = QString(),
              const QString &text = QString(), const QString &verdict = QString());
    /* 往产测日志投一行。参数说明：text 日志正文。返回：无。 */
    void postLog(const QString &text);
    /* 往步骤行投一条状态。参数说明：key/state/text 同事件字段。返回：无。 */
    void postStep(const QString &key, const QString &state, const QString &text);
    /* 写终判、结束日志与收尾事件（对应 _factory_finish）。参数说明：results 两项结果。返回：无。 */
    void finish(const Result &results);

    SerialBus *m_bus;                    /* 串口总线，不接管所有权 */
    std::shared_ptr<FactoryRun> m_run;   /* 本轮状态与信箱 */
};

/*
 * 叫醒还在等人工确认的 worker：取消时用，别让它对着已取消的一轮等满 120 秒。
 * 参数：run 本轮状态。返回：无。
 */
void wakeManual(FactoryRun &run)
{
    run.manualCv.notify_all();
}

/*
 * 绑一轮产测。参数：bus 串口总线，run 本轮状态。返回：无。
 */
FactorySequencer::FactorySequencer(SerialBus *bus, const std::shared_ptr<FactoryRun> &run)
    : m_bus(bus)
    , m_run(run)
{
}

/*
 * 跑完整一轮。参数：ssid 已去空格，pwd 原值。返回：无；无论成败都在最后给终判。
 */
void FactorySequencer::run(const QString &ssid, const QString &pwd)
{
    Result results;
    try
    {
        runSteps(ssid, pwd, &results);
    }
    catch (const std::exception &error)
    {
        postLog(QStringLiteral("!! 产测异常: ") + QString::fromUtf8(error.what()));
    }
    catch (...)
    {
        postLog(QStringLiteral("!! 产测异常: 未知异常"));
    }
    /* 兜底停回环：中途取消时设备可能仍在放音 (serial_page.py:5177-5183)。 */
    post(FactoryEvent::StopLoop);
    finish(results);
}

/*
 * 五步按 ①→⑤ 顺序走。参数：ssid/pwd 同 run，results 收结果。返回：无；任一步失败就停在这里。
 */
void FactorySequencer::runSteps(const QString &ssid, const QString &pwd, Result *results)
{
    if (!stepVersion() || isCancelled())
    {
        return;
    }
    if (!stepEnter() || isCancelled())
    {
        return;
    }
    if (!stepSendWifi(ssid, pwd))
    {
        return;
    }
    if (!stepWaitWifi(results) || isCancelled())
    {
        return;
    }
    stepLoop(results);
}

/*
 * ① 读固件版本并过版本门槛。参数：无。返回：false 表示整轮产测到此结束。
 */
bool FactorySequencer::stepVersion()
{
    postStep(QStringLiteral("version"), QStringLiteral("run"), QStringLiteral("查询中…"));
    postLog(QStringLiteral("→ 0F03 读固件版本"));
    QByteArray reply;
    const bool replied = query(kAidReadVersion, QByteArray(), &reply);
    const QString version = replied ? QString::fromUtf8(reply).trimmed() : QString();
    const std::optional<std::array<int, 3>> parsed = parseVersion(version);
    /* 业务条件：没回包，或版本串里凑不出三段版本号，都算读不到有效版本 (serial_page.py:5102-5105)。 */
    if (!parsed.has_value())
    {
        postStep(QStringLiteral("version"), QStringLiteral("ng"), QStringLiteral("无响应/无法解析"));
        postLog(QStringLiteral("✗ 未读到有效版本 (需 ≥%1), 终止").arg(minVersionText()));
        return false;
    }
    /* 业务条件：版本三元组低于门槛就不支持，直接终止，不进 ② (serial_page.py:5106-5109)。 */
    if (*parsed < kMinVersion)
    {
        postStep(QStringLiteral("version"), QStringLiteral("ng"), version + QStringLiteral(" 不支持"));
        postLog(QStringLiteral("✗ 固件 %1 低于 %2, 不支持, 终止").arg(version, minVersionText()));
        return false;
    }
    postStep(QStringLiteral("version"), QStringLiteral("ok"), version);
    postLog(QStringLiteral("固件版本: %1  (≥%2 OK)").arg(version, minVersionText()));
    return true;
}

/*
 * ② 进入产测。参数：无。返回：false 表示回包缺失或 status 非 0。
 */
bool FactorySequencer::stepEnter()
{
    postStep(QStringLiteral("enter"), QStringLiteral("run"), QStringLiteral("发送中…"));
    postLog(QStringLiteral("→ 0F01 进入产测"));
    QByteArray reply;
    /* 业务条件：回包为空、或首字节 status 不是 0，说明设备没进产测 (serial_page.py:5118-5122)。 */
    if (!query(kAidEnter, QByteArray(), &reply) || reply.isEmpty() || reply.at(0) != kStatusOk)
    {
        postStep(QStringLiteral("enter"), QStringLiteral("ng"), QStringLiteral("无响应/失败"));
        postLog(QStringLiteral("✗ 进入产测失败, 终止"));
        return false;
    }
    postStep(QStringLiteral("enter"), QStringLiteral("ok"), QStringLiteral("OK"));
    return true;
}

/*
 * ③ 下发 WiFi 名与密码。参数：ssid 已去空格，pwd 原值。返回：false 表示参数不合法或没回包。
 */
bool FactorySequencer::stepSendWifi(const QString &ssid, const QString &pwd)
{
    postStep(QStringLiteral("wifi_send"), QStringLiteral("run"), QStringLiteral("发送中…"));
    postLog(QStringLiteral("→ 0F02 下发 WiFi  ssid=%1").arg(ssid));
    QByteArray reply;
    /* 业务条件：回包为空或 status 非 0 表示设备拒了这组参数，后面几步不用再发 (serial_page.py:5130-5135)。 */
    if (!query(kAidWriteWifi, wifiPayload(ssid, pwd), &reply) || reply.isEmpty()
        || reply.at(0) != kStatusOk)
    {
        postStep(QStringLiteral("wifi_send"), QStringLiteral("ng"), QStringLiteral("参数错/无响应"));
        postLog(QStringLiteral("✗ 下发 WiFi 失败, 终止"));
        return false;
    }
    postStep(QStringLiteral("wifi_send"), QStringLiteral("ok"), QStringLiteral("OK"));
    return true;
}

/*
 * ④ 轮询 WiFi 连接状态。参数：results 写回 wifi 结果。返回：false 表示设备离线或已取消。
 */
bool FactorySequencer::stepWaitWifi(Result *results)
{
    postStep(QStringLiteral("wifi_conn"), QStringLiteral("run"), QStringLiteral("连接中…"));
    postLog(QStringLiteral("→ 0F04 轮询 WiFi 状态 (最长 %1s)").arg(kWifiTimeoutMs / 1000));
    const int outcome = pollWifiUntilConnected();
    /* 业务条件：设备离线时步骤行已经写过「设备离线」，这里直接收手，不再覆盖成「失败/超时」。 */
    if (outcome < 0)
    {
        return false;
    }
    const bool connected = (outcome == 1);
    results->wifi = connected;
    postStep(QStringLiteral("wifi_conn"), connected ? QStringLiteral("ok") : QStringLiteral("ng"),
             connected ? QStringLiteral("已连接") : QStringLiteral("失败/超时"));
    postLog(connected ? QStringLiteral("✓ WiFi 已连接") : QStringLiteral("✗ WiFi 未连接"));
    return true;
}

/*
 * ④ 的轮询循环：0 已连接；3 失败并记一行原因；1/2/无回包再等一轮。参数：无。
 * 返回：1 已连接、0 未连接（含取消）、-1 设备离线；离线时已经写过步骤行与日志。
 */
int FactorySequencer::pollWifiUntilConnected()
{
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < kWifiTimeoutMs)
    {
        /* 业务条件：串口/设备任一失效就报设备离线收手（拔线也算），不能让界面一直停在
           「连接中…」(serial_page.py:5143-5148)。放在取消检查前面：断开串口时这里才知道设备走了。 */
        if (!m_bus->isOpen())
        {
            postStep(QStringLiteral("wifi_conn"), QStringLiteral("ng"), QStringLiteral("设备离线"));
            postLog(QStringLiteral("✗ ESP32 已离线，停止等待 WiFi"));
            return -1;
        }
        /* 业务条件：用户点了停止、但串口还开着，就跳出轮询，按未连接收尾。 */
        if (isCancelled())
        {
            break;
        }
        QByteArray reply;
        const int status = query(kAidReadWifi, QByteArray(), &reply) && !reply.isEmpty()
                               ? static_cast<unsigned char>(reply.at(0))
                               : -1;
        /* 业务条件：0 表示已连上，跳出轮询。 */
        if (status == kWifiConnected)
        {
            return 1;
        }
        /* 业务条件：3 表示连接失败，记一行原因后也跳出，结果仍是未连接。 */
        if (status == kWifiFailed)
        {
            postLog(QStringLiteral("✗ WiFi 连接失败 (密码或 SSID 错误?)"));
            break;
        }
        /* 1 断开、2 连接中、没回包都还没好，睡一轮再问 (serial_page.py:5157)。 */
        sleepCancellable(kWifiPollMs);
    }
    return 0;
}

/*
 * ⑤ 回环 + 人工确认。参数：results 写回 loop 结果。返回：无。
 */
void FactorySequencer::stepLoop(Result *results)
{
    postStep(QStringLiteral("loop"), QStringLiteral("run"), QStringLiteral("回环, 请对 MIC 说话"));
    postLog(QStringLiteral("→ 0F06 回环, 对 MIC 说话, 听扬声器是否有回放"));
    /* 回环启动的回包不参与判定，超时也照常进人工确认（FB-246 记录的源码行为）。 */
    query(kAidAudio, QByteArray(1, static_cast<char>(kAudioLoop)), nullptr);
    const int manual = waitManual(QStringLiteral("对 MIC 说话是否有回放? 点 正常 / 异常"));
    post(FactoryEvent::StopLoop);
    results->loop = (manual == 1);
    postStep(QStringLiteral("loop"), results->loop ? QStringLiteral("ok") : QStringLiteral("ng"),
             results->loop ? QStringLiteral("正常") : QStringLiteral("异常/未确认"));
    postLog(results->loop ? QStringLiteral("✓ 回环正常") : QStringLiteral("✗ 回环异常/未确认"));
}

/*
 * 发一条产测命令并等回包。参数：aid 命令字，payload 负载，replyOut 回包负载。
 * 返回：false 表示串口不在、没回包或已被取消。
 */
bool FactorySequencer::query(quint16 aid, const QByteArray &payload, QByteArray *replyOut)
{
    /* 业务条件：串口已经不在，命令写不出去，按「发送失败」记一行 (serial_page.py:5007-5013)。 */
    if (!m_bus->isOpen())
    {
        postLog(QStringLiteral("!! 发送失败: 串口未打开"));
        return false;
    }
    protocol::AtFrame frame;
    /* 业务条件：超时或被取消都拿不到回包，调用方按这一步失败处理。 */
    if (!m_bus->sendAtAndWait(aid, payload, kRespTimeoutMs, &frame))
    {
        return false;
    }
    if (replyOut != nullptr)
    {
        *replyOut = frame.payload;
    }
    return true;
}

/*
 * 等人工判定。参数：hint 提示文案。返回：1 正常、-1 异常、0 超时或取消 (serial_page.py:5042-5056)。
 */
int FactorySequencer::waitManual(const QString &hint)
{
    post(FactoryEvent::Manual, QString(), QString(), hint);
    QElapsedTimer clock;
    clock.start();
    int result = 0;
    std::unique_lock<std::mutex> lock(m_run->manualLock);
    while (!m_run->cancelled.load() && clock.elapsed() < kManualTimeoutMs)
    {
        /* 业务条件：用户点了按钮就取结果；睡满一片就回去重看取消与超时。 */
        if (m_run->manualCv.wait_for(lock, std::chrono::milliseconds(kManualPollMs),
                                     [this]() { return m_run->manualResult != 0; }))
        {
            result = m_run->manualResult;
            break;
        }
    }
    lock.unlock();
    post(FactoryEvent::ManualDone);
    return result;
}

/*
 * 按片睡，取消时马上返回。参数：ms 总时长。返回：无。
 */
void FactorySequencer::sleepCancellable(int ms)
{
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < ms && !isCancelled())
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(kSleepSliceMs));
    }
}

/*
 * 这一轮是否已被请求取消。参数：无。返回：布尔。
 */
bool FactorySequencer::isCancelled() const
{
    return m_run->cancelled.load();
}

/*
 * 投一条任意事件。参数：kind 事件类型，key/state/text/verdict 按 kind 取用。返回：无。
 */
void FactorySequencer::post(FactoryEvent::Kind kind, const QString &key, const QString &state,
                            const QString &text, const QString &verdict)
{
    FactoryEvent event;
    event.kind = kind;
    event.key = key;
    event.state = state;
    event.text = text;
    event.verdict = verdict;
    m_run->mailbox.post(event);
}

/*
 * 投一行产测日志。参数：text 日志正文。返回：无。
 */
void FactorySequencer::postLog(const QString &text)
{
    post(FactoryEvent::Log, QString(), QString(), text);
}

/*
 * 投一条步骤状态。参数：key 步骤键，state run/ok/ng/idle，text 状态文字。返回：无。
 */
void FactorySequencer::postStep(const QString &key, const QString &state, const QString &text)
{
    post(FactoryEvent::Step, key, state, text);
}

/*
 * 写终判、结束日志与收尾事件。参数：results 两项结果。返回：无 (serial_page.py:5084-5089)。
 */
void FactorySequencer::finish(const Result &results)
{
    const bool passed = results.wifi && results.loop;
    const QString verdict = passed ? QStringLiteral("PASS") : QStringLiteral("FAIL");
    post(FactoryEvent::Verdict, QString(), QString(), QString(), verdict);
    postLog(QStringLiteral("=== 产测结束: %1  (wifi=%2 loop=%3) ===")
                .arg(verdict, boolText(results.wifi), boolText(results.loop)));
    post(FactoryEvent::Finish);
    m_run->finished.store(true);
}
}

/*
 * 构造产测页。参数：bus 串口总线，parent 父控件。返回：无。
 */
FactoryPanel::FactoryPanel(SerialBus *bus, QWidget *parent)
    : QWidget(parent)
    , m_bus(bus)
{
    setObjectName(QStringLiteral("factoryPanel"));
    m_configFile = QDir(paths::appDir()).filePath(QStringLiteral("factory_config.json"));

    QVBoxLayout *layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 12, 16, 16);
    layout->setSpacing(10);
    layout->addWidget(buildBody(), 1);

    connect(m_startButton, &QPushButton::clicked, this, &FactoryPanel::toggleFactory);
    connect(m_okButton, &QPushButton::clicked, this, [this]() { answerManual(true); });
    connect(m_ngButton, &QPushButton::clicked, this, [this]() { answerManual(false); });
    connect(m_resetButton, &QPushButton::clicked, this, &FactoryPanel::resetFactory);
    /* 断开串口时中止产测，否则各步要耗完自己的超时才退出 (serial_page.py:2541-2542)。 */
    connect(m_bus, &SerialBus::disconnected, this, &FactoryPanel::abortRunningTest);
    connect(widgets::theme::Theme::instance(), &widgets::theme::Theme::changed,
            this, &FactoryPanel::refreshColors);
    /* 退出程序时先停产测：SerialPage 析构时串口总线先于本页销毁，worker 不能活到那之后。 */
    connect(qApp, &QCoreApplication::aboutToQuit, this, &FactoryPanel::stopAndJoin);

    loadConfig();
    m_drainTimer = new QTimer(this);
    m_drainTimer->setInterval(kDrainMs);
    connect(m_drainTimer, &QTimer::timeout, this, &FactoryPanel::drainEvents);
    m_drainTimer->start();
}

/*
 * 析构产测页。参数：无。返回：无；先停产测再拆控件。
 */
FactoryPanel::~FactoryPanel()
{
    stopAndJoin();
}

/*
 * 按源码比例拼上下分栏：参数卡只按内容高度铺开，多出来的空间留在卡片外
 * （对齐源码的 pack(fill=X)）。参数：无。返回：装好的上下分栏。
 */
QWidget *FactoryPanel::buildBody()
{
    QSplitter *body = new QSplitter(Qt::Vertical, this);
    body->setObjectName(QStringLiteral("factorySplitter"));
    QWidget *paramHolder = new QWidget(this);
    QVBoxLayout *paramLayout = new QVBoxLayout(paramHolder);
    paramLayout->setContentsMargins(0, 0, 0, 0);
    paramLayout->addWidget(buildParamCard());
    paramLayout->addStretch(1);
    paramHolder->setMinimumHeight(190);
    body->addWidget(paramHolder);
    body->addWidget(buildLowerArea());
    /* 源码上下比例 0.30 : 0.70 (serial_page.py:4755)。 */
    body->setStretchFactor(0, 30);
    body->setStretchFactor(1, 70);
    body->setSizes({300, 700});
    return body;
}

/*
 * 读配置回填两个输入框。参数：无。返回：无 (serial_page.py:4022-4029)。
 */
void FactoryPanel::loadConfig()
{
    settings::FactoryConfig config = settings::defaultFactoryConfig();
    QString error;
    /* 业务条件：没有配置文件或文件坏掉都静默用空值，源码同样忽略异常 (serial_page.py:4028-4029)。 */
    if (!settings::loadFactoryConfig(m_configFile, &config, &error))
    {
        config = settings::defaultFactoryConfig();
    }
    m_ssidEdit->setText(config.wifiSsid);
    m_pwdEdit->setText(config.wifiPassword);
}

/*
 * 换配置文件路径。参数：path 绝对路径。返回：无。
 */
void FactoryPanel::setConfigFile(const QString &path)
{
    m_configFile = path;
}

/*
 * 开关模态提示框。参数：enabled 为假即关闭。返回：无。
 */
void FactoryPanel::setDialogsEnabled(bool enabled)
{
    m_dialogsEnabled = enabled;
}

/*
 * 最近一次提示框文案。参数：无。返回：「标题|正文」，没提示过是空串。
 */
QString FactoryPanel::lastNotice() const
{
    return m_lastNotice;
}

/*
 * 这一轮是否在跑。参数：无。返回：布尔。
 */
bool FactoryPanel::isTestRunning() const
{
    return m_running;
}

/*
 * 外部中止当前这一轮。参数：无。返回：无；只置取消标志，界面收尾仍由 drainEvents 走 finish 事件。
 */
void FactoryPanel::abortRunningTest()
{
    /* 业务条件：没有在跑的一轮，没什么可中止的。 */
    if (m_run == nullptr)
    {
        return;
    }
    m_run->cancelled.store(true);
    wakeManual(*m_run);
}

/*
 * 造参数卡。参数：无。返回：徽章、两个输入框、四个按钮与状态行装好的卡片。
 */
QWidget *FactoryPanel::buildParamCard()
{
    widgets::Card *card = new widgets::Card(QStringLiteral("card"), QStringLiteral("border_soft"), this);
    card->setObjectName(QStringLiteral("factoryParamCard"));
    QVBoxLayout *layout = new QVBoxLayout(card);
    layout->setContentsMargins(12, 12, 12, 12);
    layout->setSpacing(8);
    layout->addLayout(buildHeadRow(card));
    layout->addLayout(buildWifiRow(card));
    layout->addLayout(buildActionRow(card));
    layout->addLayout(buildStateRow(card));
    return card;
}

/*
 * 造参数卡标题行：左边分组标题，右边总判定徽章（8 字宽、大号加粗）。
 * 参数：card 承载它的卡片。返回：横向布局 (serial_page.py:4764-4772)。
 */
QHBoxLayout *FactoryPanel::buildHeadRow(QWidget *card)
{
    QHBoxLayout *head = new QHBoxLayout;
    head->addWidget(widgets::sectionTitle(QStringLiteral("产测参数"), QStringLiteral("card"), card));
    head->addStretch(1);
    m_verdictLabel = new QLabel(QStringLiteral("未测试"), card);
    m_verdictLabel->setObjectName(QStringLiteral("factoryVerdictLabel"));
    m_verdictLabel->setFont(widgets::theme::uiFont(widgets::theme::FS_LG, true));
    m_verdictLabel->setFixedWidth(QFontMetrics(m_verdictLabel->font()).averageCharWidth() * 8);
    /* 未测试时徽章是 muted (serial_page.py:4771)；记住角色，换配色时同色重刷。 */
    m_verdictRole = QStringLiteral("muted");
    paintRole(m_verdictLabel, m_verdictRole);
    head->addWidget(m_verdictLabel);
    return head;
}

/*
 * 造 WiFi 参数行：名称与密码各一个 22 字宽的输入框，密码按源码不掩码。
 * 参数：card 承载它的卡片。返回：横向布局 (serial_page.py:4777-4784)。
 */
QHBoxLayout *FactoryPanel::buildWifiRow(QWidget *card)
{
    QHBoxLayout *wifiRow = new QHBoxLayout;
    wifiRow->addWidget(makeCaption(QStringLiteral("WiFi 名"), card));
    m_ssidEdit = widgets::entry(card);
    m_ssidEdit->setObjectName(QStringLiteral("factorySsidEdit"));
    m_ssidEdit->setFixedWidth(QFontMetrics(m_ssidEdit->font()).averageCharWidth() * kEntryChars);
    wifiRow->addWidget(m_ssidEdit);
    wifiRow->addSpacing(widgets::theme::SP_MD);
    wifiRow->addWidget(makeCaption(QStringLiteral("密码"), card));
    m_pwdEdit = widgets::entry(card);
    m_pwdEdit->setObjectName(QStringLiteral("factoryPasswordEdit"));
    m_pwdEdit->setFixedWidth(QFontMetrics(m_pwdEdit->font()).averageCharWidth() * kEntryChars);
    wifiRow->addWidget(m_pwdEdit);
    wifiRow->addStretch(1);
    return wifiRow;
}

/*
 * 造操作行：启动产测、两个初始禁用的人工判定、恢复出厂。
 * 参数：card 承载它的卡片。返回：横向布局 (serial_page.py:4789-4803)。
 */
QHBoxLayout *FactoryPanel::buildActionRow(QWidget *card)
{
    QHBoxLayout *actionRow = new QHBoxLayout;
    m_startButton = new widgets::RoundedButton(QStringLiteral("启动产测"),
                                              widgets::RoundedButton::Primary, card);
    m_startButton->setObjectName(QStringLiteral("factoryStartButton"));
    m_okButton = new widgets::RoundedButton(QStringLiteral("✓ 正常"),
                                            widgets::RoundedButton::Primary, card);
    m_okButton->setObjectName(QStringLiteral("factoryOkButton"));
    m_okButton->setEnabled(false);
    m_ngButton = new widgets::RoundedButton(QStringLiteral("✗ 异常"),
                                            widgets::RoundedButton::Danger, card);
    m_ngButton->setObjectName(QStringLiteral("factoryNgButton"));
    m_ngButton->setEnabled(false);
    m_resetButton = new widgets::RoundedButton(QStringLiteral("恢复出厂设置"),
                                               widgets::RoundedButton::Ghost, card);
    m_resetButton->setObjectName(QStringLiteral("factoryResetButton"));
    actionRow->addWidget(m_startButton);
    actionRow->addSpacing(widgets::theme::SP_SM);
    actionRow->addWidget(m_okButton);
    actionRow->addSpacing(widgets::theme::SP_XS);
    actionRow->addWidget(m_ngButton);
    actionRow->addSpacing(widgets::theme::SP_MD);
    actionRow->addWidget(m_resetButton);
    actionRow->addStretch(1);
    return actionRow;
}

/*
 * 造状态行：左侧版本与 WiFi 汇总，右侧人工提示（换行宽 420）。
 * 参数：card 承载它的卡片。返回：横向布局 (serial_page.py:4805-4817)。
 */
QHBoxLayout *FactoryPanel::buildStateRow(QWidget *card)
{
    QHBoxLayout *stateRow = new QHBoxLayout;
    m_summaryLabel = new QLabel(QStringLiteral("版本 —  ·  WiFi —"), card);
    m_summaryLabel->setObjectName(QStringLiteral("factorySummaryLabel"));
    m_summaryLabel->setFont(widgets::theme::uiFont(widgets::theme::FS_SM));
    paintRole(m_summaryLabel, QStringLiteral("muted"));
    m_manualHintLabel = new QLabel(QStringLiteral("(回环步骤时启用)"), card);
    m_manualHintLabel->setObjectName(QStringLiteral("factoryManualHintLabel"));
    m_manualHintLabel->setFont(widgets::theme::uiFont(widgets::theme::FS_SM));
    paintRole(m_manualHintLabel, QStringLiteral("faint"));
    m_manualHintLabel->setWordWrap(true);
    m_manualHintLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    m_manualHintLabel->setMaximumWidth(kHintWrapPx);
    stateRow->addWidget(m_summaryLabel);
    stateRow->addSpacing(widgets::theme::SP_LG);
    stateRow->addWidget(m_manualHintLabel);
    stateRow->addStretch(1);
    return stateRow;
}

/*
 * 造判定结果卡。参数：无。返回：五行「圆点 + 步骤名 + 状态」装好的卡片。
 */
QWidget *FactoryPanel::buildResultCard()
{
    widgets::Card *card = new widgets::Card(QStringLiteral("card"), QStringLiteral("border_soft"), this);
    card->setObjectName(QStringLiteral("factoryResultCard"));
    QVBoxLayout *layout = new QVBoxLayout(card);
    layout->setContentsMargins(12, 12, 12, 12);
    layout->setSpacing(6);
    layout->addWidget(widgets::sectionTitle(QStringLiteral("判定结果"), QStringLiteral("card"), card));

    QGridLayout *grid = new QGridLayout;
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(8);
    grid->setColumnStretch(2, 1);   /* 只有状态列随窗口拉伸，圆点与名称列不动 */
    for (int row = 0; row < kStepCount; ++row)
    {
        addStepRow(grid, row, QString::fromLatin1(kStepDefs[row].key),
                   QString::fromUtf8(kStepDefs[row].name));
    }
    layout->addLayout(grid);
    layout->addStretch(1);
    card->setMinimumWidth(300);
    return card;
}

/*
 * 造产测日志卡。参数：无。返回：标题 + 只读文本框装好的卡片。
 */
QWidget *FactoryPanel::buildLogCard()
{
    widgets::Card *card = new widgets::Card(QStringLiteral("card"), QStringLiteral("border_soft"), this);
    card->setObjectName(QStringLiteral("factoryLogCard"));
    QVBoxLayout *layout = new QVBoxLayout(card);
    layout->setContentsMargins(12, 10, 12, 12);
    layout->setSpacing(6);

    QLabel *title = new QLabel(QStringLiteral("产测日志"), card);
    title->setObjectName(QStringLiteral("factoryLogTitle"));
    title->setFont(widgets::theme::uiFont(widgets::theme::FS_MD, true));
    layout->addWidget(title);

    m_logView = new QPlainTextEdit(card);
    m_logView->setObjectName(QStringLiteral("factoryLogView"));
    m_logView->setReadOnly(true);
    m_logView->setFont(widgets::theme::monoFont(widgets::theme::FS_BASE));
    m_logView->setFrameShape(QFrame::NoFrame);
    layout->addWidget(m_logView, 1);
    card->setMinimumWidth(360);
    return card;
}

/*
 * 造下半区。参数：无。返回：判定结果与日志左右排列的容器。
 */
QWidget *FactoryPanel::buildLowerArea()
{
    QSplitter *lower = new QSplitter(Qt::Horizontal, this);
    lower->setObjectName(QStringLiteral("factoryLowerSplitter"));
    lower->addWidget(buildResultCard());
    lower->addWidget(buildLogCard());
    /* 源码左右比例 0.36 : 0.64 (serial_page.py:4820-4822)。 */
    lower->setStretchFactor(0, 36);
    lower->setStretchFactor(1, 64);
    lower->setSizes({360, 640});
    lower->setMinimumHeight(196);
    return lower;
}

/*
 * 加一行判定结果。参数：grid 结果表，row 行号，key 步骤键，name 步骤文案。返回：无。
 */
void FactoryPanel::addStepRow(QGridLayout *grid, int row, const QString &key, const QString &name)
{
    QLabel *dot = new QLabel(QStringLiteral("●"), this);
    dot->setObjectName(QStringLiteral("factoryDot_") + key);
    dot->setFont(widgets::theme::uiFont(widgets::theme::FS_BASE));
    grid->addWidget(dot, row, 0, Qt::AlignLeft | Qt::AlignVCenter);

    QLabel *caption = new QLabel(name, this);
    caption->setObjectName(QStringLiteral("factoryStepName_") + key);
    caption->setFont(widgets::theme::uiFont(widgets::theme::FS_BASE));
    grid->addWidget(caption, row, 1, Qt::AlignLeft | Qt::AlignVCenter);

    QLabel *state = new QLabel(QStringLiteral("—"), this);
    state->setObjectName(QStringLiteral("factoryStep_") + key);
    state->setFont(widgets::theme::uiFont(widgets::theme::FS_BASE));
    grid->addWidget(state, row, 2, Qt::AlignLeft | Qt::AlignVCenter);

    /* 初始两列都是 muted，启动产测后才转 faint/warn/ok/danger (serial_page.py:4839-4853)。 */
    paintRole(dot, QStringLiteral("muted"));
    paintRole(state, QStringLiteral("muted"));
    m_stepDots.insert(key, dot);
    m_stepLabels.insert(key, state);
    m_stepRoles.insert(key, QStringLiteral("muted"));
}

/*
 * 存产测配置。参数：无。返回：无；失败只写监视日志 (serial_page.py:4031-4038)。
 */
void FactoryPanel::saveConfig()
{
    settings::FactoryConfig config;
    config.wifiSsid = m_ssidEdit->text().trimmed();
    config.wifiPassword = m_pwdEdit->text();
    QString error;
    /* 业务条件：写文件失败只提示一句，不打断产测，源码同样不弹窗。 */
    if (!settings::saveFactoryConfig(m_configFile, config, &error))
    {
        m_bus->log(joytool::LogLevel::Monitor, QStringLiteral("!! 保存产测配置失败: ") + error);
    }
}

/*
 * 启动/停止产测。参数：无。返回：无 (serial_page.py:4942-4989)。
 */
void FactoryPanel::toggleFactory()
{
    /* 业务条件：已经在跑，这一下就是请求停止，不重启流程。 */
    if (m_running)
    {
        requestStop();
        return;
    }
    const QString ssid = m_ssidEdit->text().trimmed();
    const QString pwd = m_pwdEdit->text();
    /* 业务条件：WiFi 名或密码为空都拒绝启动（源码先去 ssid 首尾空格再判空）。 */
    if (ssid.isEmpty() || pwd.isEmpty())
    {
        notice(Notice::Error, QStringLiteral("产测"), QStringLiteral("请先填写 WiFi 名和密码"));
        return;
    }
    /* 业务条件：UTF-8 字节数超上限拒绝：WiFi 名 31 字节、密码 63 字节 (serial_page.py:4952-4957)。 */
    if (ssid.toUtf8().size() > kSsidMaxBytes)
    {
        notice(Notice::Error, QStringLiteral("产测"),
               QStringLiteral("WiFi 名超长 (UTF-8 最多 %1 字节)").arg(kSsidMaxBytes));
        return;
    }
    if (pwd.toUtf8().size() > kPwdMaxBytes)
    {
        notice(Notice::Error, QStringLiteral("产测"),
               QStringLiteral("WiFi 密码超长 (最多 %1 字节)").arg(kPwdMaxBytes));
        return;
    }
    /* 业务条件：串口没连上就不启动，产测命令没地方发 (serial_page.py:4961-4963)。 */
    if (!m_bus->isOpen())
    {
        notice(Notice::Warning, QStringLiteral("产测"), QStringLiteral("串口未连接, 请先在调试界面连接设备"));
        return;
    }
    saveConfig();
    resetRunUi();
    launchRun(ssid, pwd);
}

/*
 * 起子线程跑这一轮。参数：ssid 已去空格，pwd 原值。返回：无。
 */
void FactoryPanel::launchRun(const QString &ssid, const QString &pwd)
{
    /* 上一轮的线程若还没收掉，先等它退出，免得两轮同时抢串口。 */
    if (m_worker.joinable())
    {
        stopAndJoin();
    }
    m_run = std::make_shared<FactoryRun>();
    m_running = true;
    m_startButton->setText(QStringLiteral("停止产测"));
    emit testRunningChanged(true);
    /* worker 只拿总线与本轮状态，不拿 this：页面销毁时它也不会碰到控件。 */
    SerialBus *bus = m_bus;
    const std::shared_ptr<FactoryRun> run = m_run;
    m_worker = std::thread([bus, run, ssid, pwd]()
    {
        FactorySequencer sequencer(bus, run);
        sequencer.run(ssid, pwd);
    });
}

/*
 * 请求停止这一轮。参数：无。返回：无 (serial_page.py:4942-4946)。
 */
void FactoryPanel::requestStop()
{
    /* 业务条件：没有在跑的一轮，点了也不该记一条停止日志。 */
    if (m_run == nullptr)
    {
        return;
    }
    abortRunningTest();
    /* 这条走监视页日志（_emit_monitor），不是产测日志框。 */
    m_bus->log(joytool::LogLevel::Monitor, QStringLiteral("=== 请求停止产测 ==="));
}

/*
 * 恢复出厂设置。参数：无。返回：无 (serial_page.py:5066-5082)。
 */
void FactoryPanel::resetFactory()
{
    /* 业务条件：先看串口，再看是否正在产测，最后才问用户——顺序与源码一致。 */
    if (!m_bus->isOpen())
    {
        notice(Notice::Warning, QStringLiteral("恢复出厂"),
               QStringLiteral("串口未连接, 请先在调试界面连接设备"));
        return;
    }
    /* 业务条件：产测运行中不许下发 0x0203，设备一重启这轮就废了。 */
    if (m_running)
    {
        notice(Notice::Warning, QStringLiteral("恢复出厂"),
               QStringLiteral("产测进行中, 请先停止产测再操作"));
        return;
    }
    /* 业务条件：用户点「否」就到此为止，一帧都不发。 */
    if (!notice(Notice::Question, QStringLiteral("恢复出厂设置"),
                QStringLiteral("将向设备下发恢复出厂 (0x0203), 设备会立即重启并清除配置。\n确认执行?")))
    {
        return;
    }
    /* 不等回包：设备收到就重启，等重连太慢 (serial_page.py:5078-5080)。 */
    if (!m_bus->writeAt(kAidFactoryReset))
    {
        notice(Notice::Error, QStringLiteral("恢复出厂"), QStringLiteral("发送失败: 串口未打开"));
        return;
    }
    m_bus->log(joytool::LogLevel::Monitor,
               QStringLiteral("=== 已下发恢复出厂设置 (0203), 设备将重启 ==="));
}

/*
 * 人工判定按钮。参数：normal 为真是「✓ 正常」。返回：无 (serial_page.py:4880-4883)。
 */
void FactoryPanel::answerManual(bool normal)
{
    /* 业务条件：没有在跑的一轮就没有等待方，点了也不留结果。 */
    if (m_run == nullptr)
    {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(m_run->manualLock);
        m_run->manualResult = normal ? 1 : -1;
    }
    wakeManual(*m_run);
}

/*
 * 启动前复位界面。参数：无。返回：无 (serial_page.py:4975-4985)。
 */
void FactoryPanel::resetRunUi()
{
    for (int row = 0; row < kStepCount; ++row)
    {
        applyStep(QString::fromLatin1(kStepDefs[row].key), QStringLiteral("idle"), QStringLiteral("—"));
    }
    applyVerdict(QStringLiteral("testing"));
    m_logView->clear();
    /* 人工提示与两个按钮先回到不可用，等 worker 走到 ⑤ 再打开。 */
    setManualStage(QString());
}

/*
 * 把信箱里的事件落到控件。参数：无。返回：无。
 */
void FactoryPanel::drainEvents()
{
    /* 业务条件：还没有一轮、或正在落事件（停机时转事件循环会重入）就直接返回。 */
    if (m_run == nullptr || m_draining)
    {
        return;
    }
    m_draining = true;
    const QVector<FactoryEvent> events = m_run->mailbox.take();
    for (const FactoryEvent &event : events)
    {
        switch (event.kind)
        {
        case FactoryEvent::Step:
            applyStep(event.key, event.state, event.text);
            break;
        case FactoryEvent::Verdict:
            applyVerdict(event.verdict);
            break;
        case FactoryEvent::Log:
            appendFactoryLog(event.text);
            break;
        case FactoryEvent::Manual:
            setManualStage(event.text);
            break;
        case FactoryEvent::ManualDone:
            setManualStage(QString());
            break;
        case FactoryEvent::StopLoop:
            sendStopLoop();
            break;
        case FactoryEvent::Finish:
            onRunFinished();
            break;
        }
    }
    m_draining = false;
}

/*
 * 刷新一个步骤行。参数：key 步骤键，state run/ok/ng/idle，text 状态文字。返回：无。
 */
void FactoryPanel::applyStep(const QString &key, const QString &state, const QString &text)
{
    QLabel *label = m_stepLabels.value(key);
    QLabel *dot = m_stepDots.value(key);
    /* 业务条件：表里没有这个键（配置写错或后续新增步骤）就忽略，不崩界面。 */
    if (label == nullptr)
    {
        return;
    }
    /* 状态到颜色角色：run=warn、ok=ok、ng=danger、idle 与未知都按 faint (serial_page.py:4896-4898)。 */
    QString role = QStringLiteral("faint");
    if (state == QStringLiteral("run"))
    {
        role = QStringLiteral("warn");
    }
    else if (state == QStringLiteral("ok"))
    {
        role = QStringLiteral("ok");
    }
    else if (state == QStringLiteral("ng"))
    {
        role = QStringLiteral("danger");
    }
    label->setText(text);
    m_stepRoles.insert(key, role);
    paintRole(label, role);
    paintRole(dot, role);
    /* 业务条件：只有版本与 WiFi 两行同时汇到参数卡的汇总行 (serial_page.py:4906-4911)。 */
    if (key == QStringLiteral("version") || key == QStringLiteral("wifi_conn"))
    {
        updateSummary();
    }
}

/*
 * 刷新总判定徽章。参数：verdict 取 testing/PASS/FAIL/idle。返回：无 (serial_page.py:4912-4917)。
 */
void FactoryPanel::applyVerdict(const QString &verdict)
{
    QString text = QStringLiteral("?");
    QString role = QStringLiteral("faint");
    if (verdict == QStringLiteral("testing"))
    {
        text = QStringLiteral("测试中…");
        role = QStringLiteral("warn");
    }
    else if (verdict == QStringLiteral("PASS"))
    {
        text = QStringLiteral("PASS");
        role = QStringLiteral("ok");
    }
    else if (verdict == QStringLiteral("FAIL"))
    {
        text = QStringLiteral("FAIL");
        role = QStringLiteral("danger");
    }
    else if (verdict == QStringLiteral("idle"))
    {
        text = QStringLiteral("未测试");
        role = QStringLiteral("faint");
    }
    m_verdictLabel->setText(text);
    m_verdictRole = role;
    paintRole(m_verdictLabel, role);
}

/*
 * 追加一行产测日志。参数：text 日志正文。返回：无 (serial_page.py:4918-4923)。
 */
void FactoryPanel::appendFactoryLog(const QString &text)
{
    m_logView->appendPlainText(QStringLiteral("[%1] %2").arg(nowHms(), text));
    /* 源码每次都 see(END)，这里同样强制贴底。 */
    QScrollBar *bar = m_logView->verticalScrollBar();
    bar->setValue(bar->maximum());
}

/*
 * 进/出人工判定阶段。参数：hint 提示文案，空串表示阶段结束。返回：无 (serial_page.py:4924-4931)。
 */
void FactoryPanel::setManualStage(const QString &hint)
{
    m_manualHintLabel->setText(hint);
    const bool waiting = !hint.isEmpty();
    m_okButton->setEnabled(waiting);
    m_ngButton->setEnabled(waiting);
}

/*
 * 刷新汇总行。参数：无。返回：无。
 */
void FactoryPanel::updateSummary()
{
    m_summaryLabel->setText(QStringLiteral("版本 %1  ·  WiFi %2")
                                .arg(m_stepLabels.value(QStringLiteral("version"))->text(),
                                     m_stepLabels.value(QStringLiteral("wifi_conn"))->text()));
}

/*
 * 下发一帧停回环。参数：无。返回：无；设备已断开就不写 (serial_page.py:5177-5183)。
 */
void FactoryPanel::sendStopLoop()
{
    /* 业务条件：串口已关就不写，源码同样先判连接状态。 */
    if (m_bus->isOpen())
    {
        m_bus->writeAt(kAidAudio, QByteArray(1, static_cast<char>(kAudioStop)));
    }
}

/*
 * 收尾时还原启动按钮。参数：无。返回：无 (serial_page.py:4932-4935)。
 */
void FactoryPanel::onRunFinished()
{
    m_running = false;
    m_startButton->setText(QStringLiteral("启动产测"));
    emit testRunningChanged(false);
}

/*
 * 换配色后重刷颜色。参数：无。返回：无。
 */
void FactoryPanel::refreshColors()
{
    for (auto it = m_stepRoles.constBegin(); it != m_stepRoles.constEnd(); ++it)
    {
        paintRole(m_stepLabels.value(it.key()), it.value());
        paintRole(m_stepDots.value(it.key()), it.value());
    }
    paintRole(m_verdictLabel, m_verdictRole);
    paintRole(m_summaryLabel, QStringLiteral("muted"));
    paintRole(m_manualHintLabel, QStringLiteral("faint"));
}

/*
 * 弹一个提示框或在单测里只记账。参数：kind 种类，title 标题，text 正文。
 * 返回：确认框是否选了「是」；错误与警告返回 false。
 */
bool FactoryPanel::notice(Notice kind, const QString &title, const QString &text)
{
    m_lastNotice = title + QStringLiteral("|") + text;
    /* 业务条件：单测关掉弹窗，确认框当「是」处理，好让下发路径也能测。 */
    if (!m_dialogsEnabled)
    {
        return kind == Notice::Question;
    }
    /* 业务条件：二次确认要带回按钮结果，只有它关心是否被点过。 */
    if (kind == Notice::Question)
    {
        return QMessageBox::question(this, title, text, QMessageBox::Yes | QMessageBox::No)
            == QMessageBox::Yes;
    }
    if (kind == Notice::Error)
    {
        QMessageBox::critical(this, title, text);
    }
    else
    {
        QMessageBox::warning(this, title, text);
    }
    return false;
}

/*
 * 置取消标志并等 worker 退出。参数：无。返回：无；退出超时就 detach，worker 只往信箱投事件。
 */
void FactoryPanel::stopAndJoin()
{
    /* 业务条件：还没跑过一轮，没有要等的东西。 */
    if (m_run == nullptr)
    {
        return;
    }
    m_run->cancelled.store(true);
    wakeManual(*m_run);
    if (!m_worker.joinable())
    {
        return;
    }
    QElapsedTimer clock;
    clock.start();
    while (!m_run->finished.load() && clock.elapsed() < kStopWaitMs)
    {
        /* worker 可能正等回包：它的登记请求排在界面线程上，这里转事件循环替它处理。 */
        QCoreApplication::processEvents(QEventLoop::AllEvents, kProcessSliceMs);
    }
    if (m_run->finished.load())
    {
        m_worker.join();
    }
    else
    {
        m_worker.detach();
    }
}
}
