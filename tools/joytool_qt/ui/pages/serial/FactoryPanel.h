#pragma once

#include <QHash>
#include <QMutex>
#include <QString>
#include <QVector>
#include <QWidget>

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>

class QGridLayout;
class QHBoxLayout;
class QLabel;
class QPlainTextEdit;
class QTimer;

namespace widgets
{
class RoundedButton;
class RoundedLineEdit;
}

namespace pages
{
class SerialBus;

/*
 * 一条界面更新：kind 决定后面哪些字段有效，与 worker 的 _factory_ui 元组一一对应。
 * 为什么放在头文件：五步序列在 FactoryPanelSequencer.cpp、事件落地在 FactoryPanel.cpp，
 * 两个翻译单元要共用这一份结构，不能各写一份。
 */
struct FactoryEvent
{
    /* 这条事件让界面做什么。 */
    enum Kind
    {
        Step,       /* 刷新一个步骤行 */
        Verdict,    /* 刷新总判定徽章 */
        Log,        /* 产测日志追加一行 */
        Manual,     /* 进入人工判定阶段（启用两个按钮） */
        ManualDone, /* 人工判定阶段结束 */
        StopLoop,   /* 下发一帧停回环 */
        Finish      /* 本轮收尾，还原启动按钮 */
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

/*
 * 产测页：WiFi 参数与操作卡 + 判定结果列表 + 产测日志。
 * 职责：读写产测配置、按 ①→⑤ 跑一轮产测、逐项结果显示与人工确认、恢复出厂设置。
 * 功能依据：serial_page.py:4019-4038（配置读写）、4747-5188（产测页与产测流程）。
 * 线程：控件、配置文件与总线调用都在界面线程；五步产测在子线程跑（sendAtAndWait 禁止界面线程调用），
 *       worker 只往信箱投事件，界面用 50ms 定时器取走，worker 不碰控件、不碰日志缓冲。
 * 数据流向（箭头向右表示调用/数据方向）：
 *   启动按钮 ─► toggleFactory ─► 校验/存配置 ─► std::thread(FactorySequencer::run) ─► 信箱
 *   信箱 ─► drainEvents(50ms) ─► 步骤行/徽章/产测日志/人工按钮
 *   子线程 ─► SerialBus::sendAtAndWait ─► 串口 ─► 回包 ─► 子线程
 * 基线：FB-204..FB-253。
 */
class FactoryPanel : public QWidget
{
    Q_OBJECT

public:
    /* 构造产测页。参数说明：bus 是串口总线（不接管所有权），parent 是父控件。 */
    explicit FactoryPanel(SerialBus *bus, QWidget *parent = nullptr);
    /* 析构：先停产测再拆控件，不让子线程活过本页。返回：无。 */
    ~FactoryPanel() override;

    /* 读配置文件回填 WiFi 名与密码（对应 _load_factory_cfg）。返回：无；读不到时两框保持空值。 */
    void loadConfig();
    /* 改产测配置文件路径，默认 <程序目录>/factory_config.json；单测换临时文件用。参数说明：path 绝对路径。 */
    void setConfigFile(const QString &path);
    /* 单测用：关掉模态提示框，文案记进 lastNotice()，二次确认一律按「是」回答。参数说明：enabled 为假即关闭。 */
    void setDialogsEnabled(bool enabled);
    /* 最近一次提示框的「标题|正文」，没提示过返回空串；单测断言文案用。返回：记录文本。 */
    QString lastNotice() const;
    /* 这一轮产测是否在跑（按钮已变成「停止产测」）。返回：布尔。 */
    bool isTestRunning() const;
    /* 外部中止当前这一轮（连接断开、关窗时用），走与「停止产测」相同的取消路径，不再写监视日志。返回：无。 */
    void abortRunningTest();

signals:
    /* 产测开始/收尾时各发一次，界面据此做按钮互斥。参数说明：running 为真表示刚开始一轮。 */
    void testRunningChanged(bool running);

private:
    /* 提示框种类：错误、警告、二次确认。 */
    enum class Notice
    {
        Error,    // 校验失败，弹错误框
        Warning,  // 前置条件不满足，弹警告框
        Question  // 需要用户点「是/否」
    };

    /* 造上半参数卡：徽章、两个输入框、四个按钮、汇总行与人工提示。返回：装好的卡片。 */
    QWidget *buildParamCard();
    /* 造参数卡标题行：分组标题 + 总判定徽章。参数说明：card 承载它的卡片。返回：横向布局。 */
    QHBoxLayout *buildHeadRow(QWidget *card);
    /* 造 WiFi 参数行：两个 22 字宽的输入框。参数说明：card 承载它的卡片。返回：横向布局。 */
    QHBoxLayout *buildWifiRow(QWidget *card);
    /* 造操作行：启动产测、✓ 正常、✗ 异常、恢复出厂设置。参数说明：card 承载它的卡片。返回：横向布局。 */
    QHBoxLayout *buildActionRow(QWidget *card);
    /* 造状态行：版本/WiFi 汇总 + 人工提示。参数说明：card 承载它的卡片。返回：横向布局。 */
    QHBoxLayout *buildStateRow(QWidget *card);
    /* 把参数卡与下半区按源码比例拼起来。返回：装好的上下分栏。 */
    QWidget *buildBody();
    /* 造左下判定结果卡：五行「圆点 + 步骤名 + 状态」。返回：装好的卡片。 */
    QWidget *buildResultCard();
    /* 造右下产测日志卡：标题 + 只读文本框。返回：装好的卡片。 */
    QWidget *buildLogCard();
    /* 把结果列表与日志区按源码比例拼起来。返回：下半区容器。 */
    QWidget *buildLowerArea();
    /* 往结果表里加一行。参数说明：grid 结果表，row 行号，key 步骤键，name 步骤文案（含圈号）。返回：无。 */
    void addStepRow(QGridLayout *grid, int row, const QString &key, const QString &name);
    /* 把当前输入框内容写回配置文件（对应 _save_factory_cfg）。返回：无；失败只写监视日志。 */
    void saveConfig();
    /* 启动/停止按钮回调（对应 _factory_start）。返回：无。 */
    void toggleFactory();
    /* 启动前置校验（空值/超长/串口被占用/未连接）。参数说明：ssid 已去空格，pwd 原值。
       返回：true 表示可以启动；不通过时已经弹过提示。 */
    bool validateStart(const QString &ssid, const QString &pwd);
    /* 通过全部校验后起子线程跑这一轮。参数说明：ssid 已去首尾空格，pwd 原值。返回：无。 */
    void launchRun(const QString &ssid, const QString &pwd);
    /* 请求停止当前这一轮，并写监视日志。返回：无。 */
    void requestStop();
    /* 恢复出厂设置按钮回调（对应 _factory_reset_now）。返回：无。 */
    void resetFactory();
    /* 人工判定按钮回调。参数说明：normal 为真是「✓ 正常」。返回：无。 */
    void answerManual(bool normal);
    /* 把启动前的界面复位成「测试中…」(对应 serial_page.py:4975-4985)。返回：无。 */
    void resetRunUi();
    /* 定时器回调：把信箱里的事件按顺序落到控件。返回：无。 */
    void drainEvents();
    /* 刷新一个步骤行。参数说明：key/state/text 与 worker 事件同义。返回：无。 */
    void applyStep(const QString &key, const QString &state, const QString &text);
    /* 刷新总判定徽章。参数说明：verdict 取 testing/PASS/FAIL/idle。返回：无。 */
    void applyVerdict(const QString &verdict);
    /* 追加一行产测日志（带 [HH:MM:SS] 前缀并滚到底）。参数说明：text 日志正文。返回：无。 */
    void appendFactoryLog(const QString &text);
    /* 进/出人工判定阶段。参数说明：hint 提示文案，空串表示阶段结束。返回：无。 */
    void setManualStage(const QString &hint);
    /* 只刷新参数卡汇总行（版本 + WiFi 两行）。返回：无。 */
    void updateSummary();
    /* 下发一帧停回环（0F06 payload 0）。返回：无；设备已断开就不写。 */
    void sendStopLoop();
    /* 收尾：还原启动按钮。返回：无。 */
    void onRunFinished();
    /* 换配色后按记住的角色重刷颜色。返回：无。 */
    void refreshColors();
    /* 弹（或记账）一个提示框。参数说明：kind 种类，title 标题，text 正文。返回：确认框是否点了「是」。 */
    bool notice(Notice kind, const QString &title, const QString &text);
    /* 置取消标志并等子线程退出；退出超时就 detach。返回：无。 */
    void stopAndJoin();
    /* 起子线程跑一轮产测；实现在 FactoryPanelSequencer.cpp，线程拿到的是总线与本轮状态。 */
    static std::thread spawnWorker(SerialBus *bus, const std::shared_ptr<FactoryRun> &run,
                                   const QString &ssid, const QString &pwd);
    /* 按语义角色给标签上色；role 是 theme 的 token（ok/warn/danger/faint/muted）。 */
    static void paintRole(QLabel *label, const QString &role);

    SerialBus *m_bus = nullptr;                       /* 串口总线，不接管所有权 */
    widgets::RoundedLineEdit *m_ssidEdit = nullptr;   /* WiFi 名输入框 */
    widgets::RoundedLineEdit *m_pwdEdit = nullptr;    /* WiFi 密码输入框，按源码不掩码 */
    widgets::RoundedButton *m_startButton = nullptr;  /* 「启动产测」与「停止产测」一键切换 */
    widgets::RoundedButton *m_okButton = nullptr;     /* 「✓ 正常」，只在回环步骤可用 */
    widgets::RoundedButton *m_ngButton = nullptr;     /* 「✗ 异常」，只在回环步骤可用 */
    widgets::RoundedButton *m_resetButton = nullptr;  /* 「恢复出厂设置」，不随产测启停变文案 */
    QLabel *m_verdictLabel = nullptr;                 /* 总判定徽章，初始「未测试」 */
    QLabel *m_summaryLabel = nullptr;                 /* 版本与 WiFi 汇总行 */
    QLabel *m_manualHintLabel = nullptr;              /* 人工判定提示 */
    QPlainTextEdit *m_logView = nullptr;              /* 产测日志，只读 */
    QHash<QString, QLabel *> m_stepLabels;            /* 步骤键 -> 状态标签 */
    QHash<QString, QLabel *> m_stepDots;              /* 步骤键 -> 左侧圆点 */
    QHash<QString, QString> m_stepRoles;              /* 步骤键 -> 当前颜色角色，换配色时重刷 */
    QTimer *m_drainTimer = nullptr;                   /* 信箱轮询定时器 */
    QString m_configFile;                             /* 产测配置文件绝对路径 */
    QString m_verdictRole;                            /* 徽章当前颜色角色 */
    QString m_lastNotice;                             /* 最近一次提示框「标题|正文」 */
    std::shared_ptr<FactoryRun> m_run;                /* 当前这一轮的运行状态与信箱 */
    std::thread m_worker;                             /* 跑五步产测的子线程 */
    bool m_running = false;                           /* 是否有一轮产测在跑 */
    bool m_dialogsEnabled = true;                     /* 是否弹模态提示框（单测关掉） */
    bool m_draining = false;                          /* 是否正在落事件（防重入） */
};
}
