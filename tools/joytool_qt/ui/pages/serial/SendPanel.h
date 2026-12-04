#pragma once

#include <QByteArray>
#include <QFlags>
#include <QString>
#include <QWidget>

class QCheckBox;
class QLineEdit;
class QPushButton;
class QTimer;

namespace pages
{
class SerialBus;
}

/* core 的命令表是全局类型，这里只前置声明、不引 core 头（对齐全仓其它面板的写法）。 */
class CommandTable;

namespace pages
{

/*
 * 谁在占用串口：一个值表示全部活动，不再用多个 bool 拼状态。
 * 写者只有一个：SerialPage（汇总 FactoryPanel/UpgradePanel/DebugPanel 报上来的信号），
 * 它把结果推给 DebugPanel，DebugPanel 再用 setPortActivity 落到下面这个发送侧读数。
 * 读者：两个发送入口（自由发送与命令表「发送本行」）、循环发送。
 * 类型放这里是因为两个发送入口都要看它，而它们不该反过来包含 SerialPage.h。
 */
enum class PortActivityFlag
{
    None = 0x0,       /* 没有别的任务在占用 */
    Tool = 0x1,       /* 编译/烧录任务（含烧录前释放端口） */
    Factory = 0x2,    /* 产测流程 */
    Upgrade = 0x4,    /* US673 串口升级（CIAS 透传） */
    Recording = 0x8,  /* 录音控制（手动 AT 会抢同命令字回包） */
};
Q_DECLARE_FLAGS(PortActivityFlags, PortActivityFlag)

/* 发送类入口的挡下原因；空串表示可以发 (serial_page.py:3270-3279、3897-3899)。 */
QString sendBlockText(PortActivityFlags activity);
/* 循环发送入口的挡下原因；空串表示可以起循环 (serial_page.py:3940-3953)。 */
QString loopBlockText(PortActivityFlags activity);
/* 记下当前占用状态。写者只有 DebugPanel（它拿的是 SerialPage 推下来的值）。 */
void setPortActivity(PortActivityFlags activity);
/* 当前占用状态。 */
PortActivityFlags portActivity();

/*
 * 按 HEX/文本模式把发送内容解析成字节。
 * 参数说明：data 原始输入，isHex 是否按十六进制解释，appendCrlf 文本模式是否追加 \r\n，
 *           bytes 解析结果，error 失败原因（空数据 / HEX 位数为奇数 / HEX 含非法字符）。
 * 返回：true 表示解析成功。发送面板与命令表「发送本行」共用，两边口径必须一致。
 */
bool parseSendData(const QString &data, bool isHex, bool appendCrlf, QByteArray *bytes,
                   QString *error);

/*
 * 发一次用户数据：被别的任务占着串口/没连接/解析失败/写失败都只在日志里提示，不抛异常。
 * 参数说明：bus 串口总线，data 原始输入，isHex 是否十六进制，appendCrlf 文本模式是否追加 \r\n。
 * 返回：true 表示字节已经写进串口。
 */
bool sendUserData(SerialBus *bus, const QString &data, bool isHex, bool appendCrlf);

/*
 * 发送面板：自由发送（HEX / 加\r\n / 回车即发）+ 命令表循环发送（逐行延时、随时可停）。
 * 功能依据：serial_page.py:3293-3410（_build_send_panel）、3254-3291（_log_tx/_parse_tx/_tx）、
 *          3888-3978（_send_free/_sync_loop_controls/_toggle_loop/_loop_worker）。
 * 线程：全部在界面线程。循环用 QTimer 逐行排下一次发送，不另起线程——
 *       串口写入由 SerialBus 在工作线程里做，日志又必须由界面线程写，起线程反而要跨线程改缓冲。
 * 数据流向（箭头向右表示调用/数据方向）：
 *   发送按钮/回车 ─► sendUserData ─► SerialBus::writeRaw ─► 串口线程
 *   循环发送 ─► QTimer(行延时) ─► 逐行 sendUserData ─► 回到第一行
 * 基线：FB-123、FB-125..FB-130、FB-132..FB-138。
 */
class SendPanel : public QWidget
{
    Q_OBJECT

public:
    /* 构造发送面板。参数说明：bus 是串口总线，table 是命令表（都不接管所有权），parent 是父控件。 */
    explicit SendPanel(SerialBus *bus, CommandTable *table, QWidget *parent = nullptr);

    /* 循环是否在跑。日志卡收起发送面板前要据此拒绝（FB-124）。 */
    bool isLoopRunning() const;

public slots:
    /* 停循环。标签栏右端的「停止循环」与循环按钮共用这条入口（FB-133）。 */
    void stopLoop();

signals:
    /* 循环开始/停止。参数说明：running 为真表示正在逐行循环发送。
       标签栏右端的「停止循环」按钮据此显隐（serial_page.py:3922-3930）。 */
    void loopRunningChanged(bool running);

private:
    /* 造自由发送行。返回：装好输入框与三个开关/按钮的行控件。 */
    QWidget *buildFreeSendRow();
    /* 造循环发送行。返回：装好提示与两个循环按钮的行控件。 */
    QWidget *buildLoopRow();
    /* 点「发送」或输入框回车：发自由输入框的内容。 */
    void sendFree();
    /* 点「循环发送/停止循环」：在跑就停，没跑就起。 */
    void toggleLoop();
    /* 起循环；返回 false 表示没起（未连接或没有可发的行）。 */
    bool startLoop();
    /* 停循环并复位按钮。参数说明：announce 为真时写「=== 循环发送已停止 ===」。 */
    void stopLoopInternal(bool announce);
    /* 发下一行并排下一次；到表尾回到第一行。 */
    void sendNextLoopRow();
    /* 从 from 起找下一个「循环勾选且数据非空」的行，找不到返回 -1。 */
    int nextLoopIndex(int from) const;
    /* 按运行状态刷新循环按钮文字。 */
    void updateLoopControls();

    SerialBus *m_bus = nullptr;             /* 串口总线，不接管所有权 */
    CommandTable *m_table = nullptr;        /* 命令表，不接管所有权 */
    QLineEdit *m_freeEdit = nullptr;        /* 自由发送输入框 */
    QCheckBox *m_hexCheck = nullptr;        /* HEX 开关，默认勾选 */
    QCheckBox *m_crlfCheck = nullptr;       /* 文本模式追加 \r\n，默认不勾 */
    QPushButton *m_sendButton = nullptr;    /* 「发送」 */
    QPushButton *m_loopButton = nullptr;    /* 「循环发送 / 停止循环」 */
    QTimer *m_loopTimer = nullptr;          /* 行间延时：一次只排下一行 */
    int m_loopIndex = -1;                   /* 下一次要发的行号，-1 表示还没开始 */
    bool m_loopRunning = false;             /* 循环是否在跑 */
};
}

Q_DECLARE_OPERATORS_FOR_FLAGS(pages::PortActivityFlags)
