// FactoryPanel 的第二翻译单元：产测协议常量与五步序列（子线程），以及运行结果落地（事件分派、步骤/徽章/日志/汇总、收尾按钮）。
#include "pages/serial/FactoryPanel.h"

#include <QByteArray>
#include <QDateTime>
#include <QElapsedTimer>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>

#include <array>
#include <chrono>
#include <exception>
#include <optional>
#include <thread>

#include "pages/serial/SerialBus.h"
#include "protocol/at.h"
#include "widgets/controls.h"

/*
 * 产测五步序列与结果落地（与 FactoryPanel.cpp 同一个类，只是拆成第二个 TU）。
 * 数据流向（箭头向右表示调用/数据方向）：
 *   启动按钮 ─► FactoryPanel::spawnWorker ─► FactorySequencer::run（子线程）
 *   FactorySequencer ─► sendAtAndWait ─► 串口 ─[回包]─► FactorySequencer ─► FactoryMailbox::post
 *   FactoryMailbox ─► FactoryPanel::drainEvents(50ms) ─► 步骤行 / 徽章 / 日志 / 人工按钮
 *   人工按钮 ─► condition_variable ─► FactorySequencer::waitManual
 * 为什么中间隔一层信箱：worker 不许碰控件，也不许碰 LogBuffer（它只在界面线程用）。
 * 函数目录（按定义顺序）：
 *   nowHms / minVersionText / parseVersion / wifiPayload / boolText   纯工具
 *   FactorySequencer 的五个步骤 + query/waitManual/收尾               一轮产测（子线程）
 *   spawnWorker                                                       子线程入口
 *   FactoryPanel 的事件落地与收尾                                      界面
 * 基线：FB-204..FB-253。
 */
namespace pages
{
namespace
{
/* 产测命令字与阈值，逐字对齐 serial_page.py:229-252；数字具名，避免散落在流程里。 */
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
constexpr int kRespTimeoutMs = 3000;      /* 单条命令回包超时 */
constexpr int kWifiPollMs = 1000;         /* WiFi 状态轮询间隔 */
constexpr int kWifiTimeoutMs = 30000;     /* WiFi 连接总超时 */
constexpr int kManualTimeoutMs = 120000;  /* 人工判定上限 */
constexpr int kManualPollMs = 100;        /* 人工判定每次最多睡这么久，好及时响应取消 */
constexpr int kSleepSliceMs = 50;         /* 可取消 sleep 的片长 */
constexpr std::array<int, 3> kMinVersion{2, 1, 1};  /* 支持的最低固件版本 */
const char kMinVersionText[] = "V2.1.1";            /* 版本门槛的展示串 */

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
 * 起子线程跑一轮产测。参数：bus 串口总线，run 本轮状态，ssid 已去空格，pwd 原值。
 * 返回：还没启动的线程；调用方持有并负责 join。
 */
std::thread FactoryPanel::spawnWorker(SerialBus *bus, const std::shared_ptr<FactoryRun> &run,
                                      const QString &ssid, const QString &pwd)
{
    return std::thread([bus, run, ssid, pwd]()
    {
        FactorySequencer sequencer(bus, run);
        sequencer.run(ssid, pwd);
    });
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
}
