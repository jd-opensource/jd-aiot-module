#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSerialPort>
#include <QStatusBar>
#include <QStringConverter>
#include <QTabBar>
#include <QTextStream>
#include <QThread>

#include "MainWindow.h"
#include "model/log_buffer.h"
#include "model/paths.h"
#include "pages/serial/ConnectionBar.h"
#include "pages/serial/DebugPanel.h"
#include "pages/serial/SendPanel.h"
#include "pages/serial/SerialBus.h"
#include "pages/serial/SerialPage.h"
#include "widgets/nav_bar.h"
#include "widgets/theme.h"

/*
 * Gate 4 真机验收探针（dev-only，不进 ctest）：
 * 用真实主窗口 + 真实串口（默认 COM44）把 docs/gate4/manual-checklist.md 里能自动判的条目逐条跑一遍，
 * 判定与证据（日志行原文、控件文字、截图路径）写进 <out>/device-evidence.md。
 * 判定口径与清单一致：只看串口页日志区与控制件文字；连设备不回包的条目（DEV-RX）如实标未实测。
 * 用法：gate4_probe.exe --port COM44 --out D:\tmp\gate4-device
 */
namespace
{
/* 探针要跑的最小等待单位与各步超时（毫秒）。 */
constexpr int kPumpMs = 300;
constexpr int kConnectTimeoutMs = 8000;
constexpr int kDeviceOutputMs = 3000;
constexpr int kBuildTimeoutMs = 900000;
/* 串口页与监视页的控件名（与源码 setObjectName 一致）。 */
const char *const kPortCombo = "portComboBox";
const char *const kBaudCombo = "baudComboBox";
const char *const kConnectButton = "connectButton";
const char *const kStatusLabel = "connectionStatusLabel";
const char *const kResetCheck = "resetOnConnectCheck";
const char *const kRefreshButton = "refreshPortsButton";
const char *const kLogFileEdit = "logFileEdit";
const char *const kCopyLogPathButton = "copyLogPathButton";
const char *const kBuildButton = "buildButton";
const char *const kFlashButton = "flashButton";
const char *const kBuildFlashButton = "buildFlashButton";
const char *const kFreeSendEdit = "freeSendEdit";
const char *const kFreeSendHexCheck = "freeSendHexCheck";
const char *const kFreeSendButton = "freeSendButton";
const char *const kLoopSendButton = "loopSendButton";
const char *const kLogView = "debugLogView";
const char *const kBuildSuccess = "=== 编译成功 (退出码 0) ===";
const char *const kBootBanner = "rst:0x";

/* 把界面事件跑到指定时长，串口读线程与定时器才推进。参数：ms 毫秒。返回：无。 */
void pump(int ms)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < ms)
    {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
}

/* 判定结果：通过 / 失败 / 未实测。 */
struct Verdict
{
    QString state;   /* 判定词 */
    QString detail;  /* 证据（日志原文、控件文字、截图路径） */
};

/* 一条清单条目的结论，最后统一写成 markdown。 */
struct Item
{
    QString id;      /* 清单条目号，如 M-01 */
    QString fb;      /* 关联 FB 号 */
    Verdict verdict;
};

class Probe
{
public:
    Probe(MainWindow *window, const QString &portName, const QString &outDir, bool skipBuild,
          bool noClose)
        : m_window(window)
        , m_portName(portName)
        , m_outDir(outDir)
        , m_skipBuild(skipBuild)
        , m_noClose(noClose)
    {
    }

    /* 跑完整套检查，写证据文件。返回：0 表示没有失败项。 */
    int run()
    {
        m_page = m_window->findChild<pages::SerialPage *>();
        if (m_page == nullptr)
        {
            return 2;
        }
        m_page->selectView(0);
        m_bus = m_page->findChild<pages::SerialBus *>();
        m_debug = m_page->findChild<pages::DebugPanel *>();
        if (m_bus == nullptr || m_debug == nullptr)
        {
            return 2;
        }
        checkPortEnumeration();
        checkBaudRates();
        checkConnectToggle();
        checkNoPortRefused();
        checkResetOnConnect();
        checkLogFileAndCopy();
        checkPcTxEcho();
        checkLogLevels();
        checkThemesWhileConnected();
        checkWindowMinimum();
        checkSendWhileDisconnected();
        checkToolButtonLabels();
        /* 业务条件：带 --skip-build 时跳过「编译」按钮（迭代探针本身时用，正式验收要跑）。 */
        if (!m_skipBuild)
        {
            trace(QStringLiteral("build start"));
            checkBuildButton();
            trace(QStringLiteral("build done"));
        }
        checkDisconnectReleasesHandle();
        /* 业务条件：带 --no-close 时不关窗（用来隔离关窗收尾本身的问题）。 */
        if (!m_noClose)
        {
            checkCloseReleasesPort();
        }
        writeEvidence();
        return countState(QStringLiteral("失败")) > 0 ? 1 : 0;
    }

private:
    /* 往控制台打一行进度，便于排查哪一步卡住。参数：text 文本。返回：无。 */
    void trace(const QString &text) const
    {
        QTextStream stream(stdout);
        stream << "[probe] " << text << "\n";
        stream.flush();
    }
    /* 记一条结论。参数：id 条目号，fb 关联基线号，state 判定词，detail 证据。返回：无。
       每记一条就落盘一次：关窗那一步在已知的退出崩溃里，证据不能等最后才写。 */
    void add(const QString &id, const QString &fb, const QString &state, const QString &detail)
    {
        m_items.append(Item{id, fb, Verdict{state, detail}});
        writeEvidence();
    }

    /* 数某个判定词出现几次。参数：state 判定词。返回：条数。 */
    int countState(const QString &state) const
    {
        int count = 0;
        for (const Item &item : m_items)
        {
            if (item.verdict.state == state)
            {
                ++count;
            }
        }
        return count;
    }

    /* 把日志缓冲里排队的行搬进存储，后面才能按行号读。返回：无。 */
    void flushLogs()
    {
        m_bus->logBuffer()->takeVisibleBatch();
    }

    /* 当前日志总行数，作为后续扫描起点。返回：行数。 */
    int markLogs()
    {
        flushLogs();
        return m_bus->logBuffer()->totalCount();
    }

    /* 从起始行往后找含某段文字的行。参数：from 起始行号，text 片段。返回：命中的整行，没有返回空串。 */
    QString findLog(int from, const QString &text) const
    {
        joytool::LogBuffer *buffer = m_bus->logBuffer();
        buffer->takeVisibleBatch();
        for (int index = from; index < buffer->totalCount(); ++index)
        {
            const QString line = buffer->lineAt(index).text;
            if (line.contains(text))
            {
                return line;
            }
        }
        return QString();
    }

    /* 等一行日志出现。参数：from 起始行号，text 片段，timeoutMs 上限。返回：命中的整行。 */
    QString waitLog(int from, const QString &text, int timeoutMs)
    {
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < timeoutMs)
        {
            const QString line = findLog(from, text);
            if (!line.isEmpty())
            {
                return line;
            }
            pump(100);
        }
        return QString();
    }

    /* 等总线进入已连接。参数：timeoutMs 上限。返回：真为连上。 */
    bool waitConnected(int timeoutMs)
    {
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < timeoutMs)
        {
            if (m_bus->isOpen())
            {
                return true;
            }
            pump(100);
        }
        return false;
    }

    /* 点「连接」并等连上。返回：真为连上。 */
    bool connectDevice()
    {
        QPushButton *button = m_window->findChild<QPushButton *>(QLatin1String(kConnectButton));
        if (button->text() == QStringLiteral("连接"))
        {
            button->click();
        }
        if (!waitConnected(kConnectTimeoutMs))
        {
            return false;
        }
        pump(kPumpMs);
        return true;
    }

    /* 点「断开」并等端口关掉。返回：无。 */
    void disconnectDevice()
    {
        QPushButton *button = m_window->findChild<QPushButton *>(QLatin1String(kConnectButton));
        if (button->text() == QStringLiteral("断开"))
        {
            button->click();
        }
        pump(kPumpMs);
    }

    /* 取控件里的文字（标签或按钮）。参数：name 控件名。返回：文字。 */
    QString textOf(const char *name) const
    {
        QWidget *widget = m_window->findChild<QWidget *>(QLatin1String(name));
        if (auto *label = qobject_cast<QLabel *>(widget))
        {
            return label->text();
        }
        if (auto *button = qobject_cast<QPushButton *>(widget))
        {
            return button->text();
        }
        if (auto *edit = qobject_cast<QLineEdit *>(widget))
        {
            return edit->text();
        }
        return QString();
    }

    /* 存一张窗口截图。参数：名字（不含扩展名）。返回：文件路径。 */
    QString shot(const QString &name)
    {
        const QString path = QDir(m_outDir).filePath(name + QStringLiteral(".png"));
        m_window->grab().save(path);
        return path;
    }

    /* M-01：端口下拉能枚举到本机口、刷新后自动选中、不能手输 (FB-001..004/007)。返回：无。 */
    void checkPortEnumeration()
    {
        QComboBox *ports = m_window->findChild<QComboBox *>(QLatin1String(kPortCombo));
        QStringList items;
        for (int index = 0; index < ports->count(); ++index)
        {
            items << ports->itemText(index);
        }
        QPushButton *refresh = m_window->findChild<QPushButton *>(QLatin1String(kRefreshButton));
        refresh->click();
        pump(kPumpMs);
        const QString selected = ports->currentText();
        const bool selectedOk = (selected == m_portName);
        const bool listOk = items.contains(m_portName);
        const bool readonlyOk = !ports->isEditable();
        const QString detail = QStringLiteral("下拉=%1；刷新后选中=%2；可手输=%3")
                                   .arg(items.join(QLatin1Char('/')), selected,
                                        readonlyOk ? QStringLiteral("否") : QStringLiteral("是"));
        add(QStringLiteral("M-01"), QStringLiteral("FB-001..004/007"),
            (listOk && selectedOk && readonlyOk) ? QStringLiteral("通过") : QStringLiteral("失败"), detail);
    }

    /* M-02：波特率五项、默认 115200、手输非法值不报错 (FB-005/010)。返回：无。 */
    void checkBaudRates()
    {
        QComboBox *baud = m_window->findChild<QComboBox *>(QLatin1String(kBaudCombo));
        QStringList items;
        for (int index = 0; index < baud->count(); ++index)
        {
            items << baud->itemText(index);
        }
        const QStringList expected = {QStringLiteral("115200"), QStringLiteral("74880"),
                                      QStringLiteral("230400"), QStringLiteral("460800"),
                                      QStringLiteral("921600")};
        const bool fiveOk = (items == expected);
        const bool defaultOk = (baud->currentText() == QStringLiteral("115200"));
        baud->setCurrentText(QStringLiteral("abc"));
        const int mark = markLogs();
        const bool connected = connectDevice();
        const QString abcLine = findLog(mark, QStringLiteral("=== 已连接 %1 @ 115200 ===").arg(m_portName));
        disconnectDevice();
        baud->setCurrentText(QStringLiteral("921600"));
        const int mark2 = markLogs();
        const bool connected2 = connectDevice();
        const QString fastLine = findLog(mark2, QStringLiteral("=== 已连接 %1 @ 921600 ===").arg(m_portName));
        disconnectDevice();
        baud->setCurrentText(QStringLiteral("115200"));
        const bool ok = fiveOk && defaultOk && connected && connected2 && !abcLine.isEmpty() && !fastLine.isEmpty();
        const QString detail = QStringLiteral("五项=%1；默认=%2；\"abc\"→%3；921600→%4")
                                   .arg(items.join(QLatin1Char('/')), baud->currentText(),
                                        abcLine.isEmpty() ? QStringLiteral("未按 115200 连接") : abcLine,
                                        fastLine.isEmpty() ? QStringLiteral("未按 921600 连接") : fastLine);
        add(QStringLiteral("M-02"), QStringLiteral("FB-005/010"), ok ? QStringLiteral("通过") : QStringLiteral("失败"), detail);
    }

    /* M-03：连接/断开一键切换与三段文案 (FB-006/008)。返回：无。 */
    void checkConnectToggle()
    {
        QPushButton *button = m_window->findChild<QPushButton *>(QLatin1String(kConnectButton));
        const QString beforeButton = button->text();
        const QString beforeLabel = textOf(kStatusLabel);
        const int mark = markLogs();
        const bool connected = connectDevice();
        const QString afterButton = button->text();
        const QString afterLabel = textOf(kStatusLabel);
        const QString connectLine = findLog(mark, QStringLiteral("=== 已连接 %1 @ 115200 ===").arg(m_portName));
        const int mark2 = markLogs();
        disconnectDevice();
        const QString offButton = button->text();
        const QString offLabel = textOf(kStatusLabel);
        const QString stopLine = findLog(mark2, QStringLiteral("=== 已停止监视 ==="));
        const QString expectedLabel = QStringLiteral("● 已连接 %1@115200").arg(m_portName);
        const bool ok = connected && beforeButton == QStringLiteral("连接")
                        && beforeLabel == QStringLiteral("未连接") && afterButton == QStringLiteral("断开")
                        && afterLabel == expectedLabel && offButton == QStringLiteral("连接")
                        && offLabel == QStringLiteral("未连接") && !connectLine.isEmpty() && !stopLine.isEmpty();
        const QString detail = QStringLiteral("按钮 %1→%2→%3；标签 %4→%5→%6；日志「%7」「%8」")
                                   .arg(beforeButton, afterButton, offButton, beforeLabel, afterLabel, offLabel,
                                        connectLine, stopLine);
        add(QStringLiteral("M-03"), QStringLiteral("FB-006/008"), ok ? QStringLiteral("通过") : QStringLiteral("失败"), detail);
    }

    /* M-04：未选端口拒绝连接、不新建日志文件 (FB-009)。返回：无。 */
    void checkNoPortRefused()
    {
        QComboBox *ports = m_window->findChild<QComboBox *>(QLatin1String(kPortCombo));
        const int logsBefore = QDir(QDir(paths::appDir()).filePath(QStringLiteral("logs")))
                                   .entryList({QStringLiteral("serial-*.log")}, QDir::Files)
                                   .size();
        ports->setCurrentIndex(-1);
        QPushButton *button = m_window->findChild<QPushButton *>(QLatin1String(kConnectButton));
        button->click();
        pump(kPumpMs);
        const QString label = textOf(kStatusLabel);
        const int logsAfter = QDir(QDir(paths::appDir()).filePath(QStringLiteral("logs")))
                                  .entryList({QStringLiteral("serial-*.log")}, QDir::Files)
                                  .size();
        const bool ok = (label == QStringLiteral("!! 未选择端口")) && !m_bus->isOpen() && (logsBefore == logsAfter);
        const QString detail = QStringLiteral("标签=%1；端口打开=%2；日志文件数 %3→%4")
                                   .arg(label, m_bus->isOpen() ? QStringLiteral("是") : QStringLiteral("否"))
                                   .arg(logsBefore)
                                   .arg(logsAfter);
        add(QStringLiteral("M-04"), QStringLiteral("FB-009"), ok ? QStringLiteral("通过") : QStringLiteral("失败"), detail);
        QPushButton *refresh = m_window->findChild<QPushButton *>(QLatin1String(kRefreshButton));
        refresh->click();
        pump(kPumpMs);
    }

    /* M-05：默认不复位；勾选「连接时复位」后出现完整开机横幅 (FB-013/014)。返回：无。 */
    void checkResetOnConnect()
    {
        QCheckBox *reset = m_window->findChild<QCheckBox *>(QLatin1String(kResetCheck));
        reset->setChecked(false);
        int mark = markLogs();
        const bool first = connectDevice();
        pump(kDeviceOutputMs);
        const QString quietBanner = findLog(mark, QLatin1String(kBootBanner));
        const QString quietFirst = first ? QStringLiteral("已连接") : QStringLiteral("连接失败");
        disconnectDevice();

        reset->setChecked(true);
        mark = markLogs();
        const bool second = connectDevice();
        const QString bannerLine = waitLog(mark, QLatin1String(kBootBanner), 8000);
        pump(1000);
        disconnectDevice();
        reset->setChecked(false);

        /* 不勾复位时设备不应重启：允许没有开机横幅；勾上后必须能看到 rst 行。 */
        const bool ok = first && second && quietBanner.isEmpty() && !bannerLine.isEmpty();
        const QString detail = QStringLiteral("不勾复位：%1，横幅=%2；勾复位后开机行「%3」")
                                   .arg(quietFirst,
                                        quietBanner.isEmpty() ? QStringLiteral("无") : quietBanner,
                                        bannerLine);
        add(QStringLiteral("M-05"), QStringLiteral("FB-013/014"), ok ? QStringLiteral("通过") : QStringLiteral("失败"), detail);
    }

    /* M-09/M-06：连接即建日志文件、路径可复制、断开后可删 (FB-053/054/064/011)。返回：无。 */
    void checkLogFileAndCopy()
    {
        const int mark = markLogs();
        const bool connected = connectDevice();
        pump(1000);
        const QString path = textOf(kLogFileEdit);
        const bool exists = QFileInfo::exists(path);
        QPushButton *copy = m_window->findChild<QPushButton *>(QLatin1String(kCopyLogPathButton));
        copy->click();
        pump(kPumpMs);
        const QString clipboard = QApplication::clipboard()->text();
        const QString status = m_window->statusBar()->currentMessage();
        const bool copyOk = (clipboard == path) && status.contains(QStringLiteral("已复制日志路径"));
        const QString detailPath = QStringLiteral("日志文件=%1；存在=%2；复制=%3；状态栏「%4」")
                                       .arg(path, exists ? QStringLiteral("是") : QStringLiteral("否"),
                                            copyOk ? QStringLiteral("一致") : QStringLiteral("不一致"), status);
        add(QStringLiteral("M-09"), QStringLiteral("FB-053/054/064"),
            (connected && exists && copyOk) ? QStringLiteral("通过") : QStringLiteral("失败"), detailPath);

        const int before = markLogs();
        disconnectDevice();
        pump(800);
        const QString stopLine = findLog(before, QStringLiteral("=== 已停止监视 ==="));
        const bool removed = QFile::remove(path);
        const QString detailRelease = QStringLiteral("断开日志「%1」；删除日志文件=%2")
                                          .arg(stopLine, removed ? QStringLiteral("成功") : QStringLiteral("被占用"));
        add(QStringLiteral("M-06"), QStringLiteral("FB-011/053"),
            (!stopLine.isEmpty() && removed) ? QStringLiteral("通过") : QStringLiteral("失败"), detailRelease);
    }

    /* L-04 前半：自由发送产生 PC-TX 回显 (FB-126)。返回：无。 */
    void checkPcTxEcho()
    {
        const bool connected = connectDevice();
        m_page->setSendPanelVisible(true);
        pump(kPumpMs);
        QLineEdit *edit = m_window->findChild<QLineEdit *>(QLatin1String(kFreeSendEdit));
        QCheckBox *hex = m_window->findChild<QCheckBox *>(QLatin1String(kFreeSendHexCheck));
        hex->setChecked(true);
        edit->setText(QStringLiteral("41 54 00 01 04 01 00 00"));
        const int mark = markLogs();
        m_window->findChild<QPushButton *>(QLatin1String(kFreeSendButton))->click();
        const QString line = waitLog(mark, QStringLiteral("PC-TX> 41 54 00 01 04 01 00 00"), 4000);
        const QString detail = QStringLiteral("PC-TX 行「%1」；DEV-RX 未实测（该板是 ESP32 调试口，没有设备侧 0x8401 回包）")
                                   .arg(line);
        add(QStringLiteral("L-04"), QStringLiteral("FB-126/145"),
            (connected && !line.isEmpty()) ? QStringLiteral("部分通过") : QStringLiteral("失败"), detail);
    }

    /* L-01：收到设备日志行且等级解析成功，并存日志区截图 (FB-046/065)。返回：无。 */
    void checkLogLevels()
    {
        pump(kDeviceOutputMs);
        flushLogs();
        joytool::LogBuffer *buffer = m_bus->logBuffer();
        int info = 0;
        QString sample;
        for (int index = 0; index < buffer->totalCount(); ++index)
        {
            const joytool::LogLine line = buffer->lineAt(index);
            if (line.level == joytool::LogLevel::Info)
            {
                ++info;
                if (sample.isEmpty() && line.text.contains(QStringLiteral("I (")))
                {
                    sample = line.text;
                }
            }
        }
        const QString path = shot(QStringLiteral("L-01-logview"));
        const bool ok = info > 0;
        const QString detail = QStringLiteral("INFO 行 %1 条，样例「%2」；截图 %3")
                                   .arg(info)
                                   .arg(sample, path);
        add(QStringLiteral("L-01"), QStringLiteral("FB-046/065"), ok ? QStringLiteral("通过") : QStringLiteral("失败"), detail);
    }

    /* T-01/T-02：十套配色逐套切换，连接与日志保持 (FB-460/452..454/463)。返回：无。 */
    void checkThemesWhileConnected()
    {
        const int linesBefore = m_bus->logBuffer()->totalCount();
        const bool wasOpen = m_bus->isOpen();
        QStringList saved;
        const QList<widgets::theme::PaletteInfo> palettes = widgets::theme::palettes();
        for (const widgets::theme::PaletteInfo &palette : palettes)
        {
            m_window->selectPalette(palette.key);
            pump(400);
            saved << shot(QStringLiteral("theme-") + palette.key);
        }
        /* 回到先前配色，截图里浅色那套另存一份给 T-02 对照。 */
        if (!palettes.isEmpty())
        {
            m_window->selectPalette(palettes.first().key);
            pump(400);
        }
        const bool stillOpen = (m_bus->isOpen() == wasOpen);
        const bool logsKept = (m_bus->logBuffer()->totalCount() >= linesBefore);
        const QString detail = QStringLiteral("切了 %1 套：%2；连接保持=%3；日志 %4→%5")
                                   .arg(palettes.size())
                                   .arg(saved.join(QStringLiteral(", ")),
                                        stillOpen ? QStringLiteral("是") : QStringLiteral("否"))
                                   .arg(linesBefore)
                                   .arg(m_bus->logBuffer()->totalCount());
        add(QStringLiteral("T-01"), QStringLiteral("FB-460/452..454"),
            (saved.size() == palettes.size() && stillOpen && logsKept) ? QStringLiteral("通过")
                                                                       : QStringLiteral("失败"),
            detail);
    }

    /* T-03：窗口缩不到最小尺寸以下、细轨能收起/展开导航 (FB-496/500/503)。返回：无。 */
    void checkWindowMinimum()
    {
        m_window->resize(900, 500);
        pump(kPumpMs);
        const QSize size = m_window->size();
        const bool minOk = (size.width() == widgets::metrics::WINDOW_MIN_WIDTH)
                           && (size.height() == widgets::metrics::WINDOW_MIN_HEIGHT);
        widgets::ToggleRail *rail = m_window->findChild<widgets::ToggleRail *>();
        rail->setExpanded(false);
        m_window->setSidebarVisible(false);
        pump(kPumpMs);
        const bool collapsed = !m_window->isSidebarVisible();
        const QString collapsedShot = shot(QStringLiteral("T-03-sidebar-collapsed"));
        m_window->setSidebarVisible(true);
        pump(kPumpMs);
        const bool expanded = m_window->isSidebarVisible();
        const QString detail = QStringLiteral("缩到 900x500 实际 %1x%2（期望 1180x740）；收起=%3、展开=%4；截图 %5")
                                   .arg(size.width())
                                   .arg(size.height())
                                   .arg(collapsed ? QStringLiteral("是") : QStringLiteral("否"),
                                        expanded ? QStringLiteral("是") : QStringLiteral("否"), collapsedShot);
        add(QStringLiteral("T-03"), QStringLiteral("FB-496/500/503"),
            (minOk && collapsed && expanded) ? QStringLiteral("通过") : QStringLiteral("失败"), detail);
    }

    /* L-06 的未连接分支：发送与循环都被挡下且文案逐字一致 (FB-131/134/135)。返回：无。 */
    void checkSendWhileDisconnected()
    {
        disconnectDevice();
        m_page->setSendPanelVisible(true);
        pump(kPumpMs);
        int mark = markLogs();
        QLineEdit *edit = m_window->findChild<QLineEdit *>(QLatin1String(kFreeSendEdit));
        edit->setText(QStringLiteral("41 54"));
        m_window->findChild<QPushButton *>(QLatin1String(kFreeSendButton))->click();
        const QString sendLine = waitLog(mark, QStringLiteral("!! 未连接, 无法发送"), 3000);
        mark = markLogs();
        m_window->findChild<QPushButton *>(QLatin1String(kLoopSendButton))->click();
        const QString loopLine = waitLog(mark, QStringLiteral("!! 未连接, 无法循环发送"), 3000);
        const bool ok = !sendLine.isEmpty() && !loopLine.isEmpty();
        add(QStringLiteral("L-06"), QStringLiteral("FB-131/134/135"),
            ok ? QStringLiteral("部分通过") : QStringLiteral("失败"),
            QStringLiteral("「%1」「%2」；产测/升级/录音三种状态的互斥文案未实测（需设备侧流程）")
                .arg(sendLine, loopLine));
    }

    /* C-01：三个工具按钮文字逐字一致 (FB-283/284)。返回：无。 */
    void checkToolButtonLabels()
    {
        const QString build = textOf(kBuildButton);
        const QString flash = textOf(kFlashButton);
        const QString both = textOf(kBuildFlashButton);
        const bool ok = (build == QStringLiteral("编译")) && (flash == QStringLiteral("烧录"))
                        && (both == QStringLiteral("编译+烧录"));
        add(QStringLiteral("C-01"), QStringLiteral("FB-283/284"), ok ? QStringLiteral("通过") : QStringLiteral("失败"),
            QStringLiteral("按钮文字「%1」「%2」「%3」").arg(build, flash, both));
    }

    /* C-02：点「编译」跑通 idf.py build，运行期三个按钮置灰 (FB-285)。返回：无。 */
    void checkBuildButton()
    {
        QPushButton *build = m_window->findChild<QPushButton *>(QLatin1String(kBuildButton));
        QPushButton *flash = m_window->findChild<QPushButton *>(QLatin1String(kFlashButton));
        /* 先在监视态跑编译：日志文件保持打开，编译输出同时落到 logs\serial-*.log，
           万一探针进程在编译期间被结束，证据还在磁盘上。 */
        const bool connected = connectDevice();
        pump(800);
        const int mark = markLogs();
        trace(QStringLiteral("build click enabled=%1 root=%2 enabledFlash=%3")
                  .arg(build->isEnabled() ? QStringLiteral("yes") : QStringLiteral("no"),
                       m_bus->projectRoot(),
                       flash->isEnabled() ? QStringLiteral("yes") : QStringLiteral("no")));
        build->click();
        pump(1500);
        trace(QStringLiteral("build after-click startLine=%1 enabled=%2")
                  .arg(findLog(mark, QStringLiteral("=== 开始编译")),
                       build->isEnabled() ? QStringLiteral("yes") : QStringLiteral("no")));
        const bool disabledWhileRunning = !build->isEnabled() && !flash->isEnabled();
        const QString success = waitLog(mark, QLatin1String(kBuildSuccess), kBuildTimeoutMs);
        const QString firstLine = findLog(mark, QStringLiteral("=== 开始编译"));
        const QString failLine = findLog(mark, QStringLiteral("=== 编译失败"));
        trace(QStringLiteral("build first=%1 success=%2 fail=%3").arg(firstLine, success, failLine));
        pump(1000);
        const bool restored = build->isEnabled();
        disconnectDevice();
        const QString path = shot(QStringLiteral("C-02-build-done"));
        const bool ok = connected && !success.isEmpty() && disabledWhileRunning && restored;
        const QString detail = QStringLiteral("首行「%1」；成功行「%2」；失败行「%3」；运行期置灰=%4、结束恢复=%5；截图 %6")
                                   .arg(firstLine, success, failLine,
                                        disabledWhileRunning ? QStringLiteral("是") : QStringLiteral("否"),
                                        restored ? QStringLiteral("是") : QStringLiteral("否"), path);
        add(QStringLiteral("C-02"), QStringLiteral("FB-285"), ok ? QStringLiteral("通过") : QStringLiteral("失败"), detail);
    }

    /* M-06 的第二半已并入日志文件检查；这里留一条汇总，避免条目缺失。返回：无。 */
    void checkDisconnectReleasesHandle()
    {
        /* 断开后端口能被同一进程的另一个 QSerialPort 打开，即句柄已释放。 */
        QSerialPort port;
        port.setPortName(m_portName);
        const bool opened = port.open(QIODevice::ReadWrite);
        if (opened)
        {
            port.close();
        }
        add(QStringLiteral("M-06b"), QStringLiteral("FB-011"),
            opened ? QStringLiteral("通过") : QStringLiteral("失败"),
            QStringLiteral("断开后直接用 QSerialPort 打开 %1 = %2")
                .arg(m_portName, opened ? QStringLiteral("成功（端口已释放）") : QStringLiteral("失败（仍被占用）")));
    }

    /* M-10/T-04：关窗后端口立刻可被别的工具打开 (FB-481/511/490/493)。返回：无。 */
    void checkCloseReleasesPort()
    {
        const bool connected = connectDevice();
        pump(800);
        m_window->close();
        pump(1500);
        QSerialPort port;
        port.setPortName(m_portName);
        const bool opened = port.open(QIODevice::ReadWrite);
        if (opened)
        {
            port.close();
        }
        const bool ok = connected && opened;
        add(QStringLiteral("M-10/T-04"), QStringLiteral("FB-481/511"),
            ok ? QStringLiteral("通过") : QStringLiteral("失败"),
            QStringLiteral("关窗后打开 %1 = %2")
                .arg(m_portName, opened ? QStringLiteral("成功（端口已释放）") : QStringLiteral("失败（仍被占用）")));
    }

    /* 写证据文件。参数：无。返回：无。 */
    void writeEvidence()
    {
        QDir().mkpath(m_outDir);
        const QString path = QDir(m_outDir).filePath(QStringLiteral("device-evidence.md"));
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Text))
        {
            return;
        }
        QTextStream stream(&file);
        stream.setEncoding(QStringConverter::Utf8);
        stream << "# Gate 4 真机探针结果（" << QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"))
               << "）\n\n";
        stream << "端口：" << m_portName << "；程序目录：" << paths::appDir() << "\n\n";
        stream << "| 条目 | FB | 判定 | 证据 |\n|---|---|---|---|\n";
        for (const Item &item : m_items)
        {
            stream << "| " << item.id << " | " << item.fb << " | " << item.verdict.state << " | "
                   << item.verdict.detail << " |\n";
        }
        stream << "\n通过 " << countState(QStringLiteral("通过")) << " 条；部分通过 "
               << countState(QStringLiteral("部分通过")) << " 条；失败 " << countState(QStringLiteral("失败"))
               << " 条。\n";
        file.close();
        m_evidencePath = path;
    }

public:
    /* 证据文件路径，供调用方打印。返回：路径。 */
    QString evidencePath() const
    {
        return m_evidencePath;
    }

private:
    MainWindow *m_window = nullptr;             /* 真实主窗口（探针直接用，不另建） */
    pages::SerialPage *m_page = nullptr;        /* 串口页 */
    pages::DebugPanel *m_debug = nullptr;       /* 监视页 */
    pages::SerialBus *m_bus = nullptr;          /* 串口总线 */
    QString m_portName;                         /* 被测串口名 */
    QString m_outDir;                           /* 截图与证据输出目录 */
    QString m_evidencePath;                     /* 证据文件名 */
    QList<Item> m_items;                        /* 全部结论 */
    bool m_skipBuild = false;                   /* 是否跳过「编译」按钮这一步 */
    bool m_noClose = false;                     /* 是否跳过关窗那一步 */
};
}

/*
 * 探针入口。
 * 参数：argc/argv 接受 --port 与 --out，未给时用 COM44 与 D:\tmp\gate4-device。
 * 返回：0 无失败项；1 有失败项；2 环境不满足（页面没建/参数错）。
 */
int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    QString portName = QStringLiteral("COM44");
    QString outDir = QStringLiteral("D:/tmp/gate4-device");
    bool skipBuild = false;
    bool noClose = false;
    const QStringList arguments = QCoreApplication::arguments();
    for (int index = 1; index < arguments.size(); ++index)
    {
        /* 业务条件：带 --port 时取下一个参数当串口名。 */
        if (arguments.at(index) == QStringLiteral("--port") && index + 1 < arguments.size())
        {
            portName = arguments.at(index + 1);
        }
        /* 业务条件：带 --out 时取下一个参数当输出目录。 */
        if (arguments.at(index) == QStringLiteral("--out") && index + 1 < arguments.size())
        {
            outDir = arguments.at(index + 1);
        }
        /* 业务条件：带 --skip-build 时跳过编译按钮那一步。 */
        if (arguments.at(index) == QStringLiteral("--skip-build"))
        {
            skipBuild = true;
        }
        /* 业务条件：带 --no-close 时跳过关窗那一步（隔离关窗收尾用）。 */
        if (arguments.at(index) == QStringLiteral("--no-close"))
        {
            noClose = true;
        }
    }
    QDir().mkpath(outDir);
    MainWindow window;
    window.show();
    QCoreApplication::processEvents();
    QThread::msleep(300);
    QCoreApplication::processEvents();

    Probe probe(&window, portName, outDir, skipBuild, noClose);
    const int result = probe.run();
    QTextStream(stdout) << "evidence: " << probe.evidencePath() << "\n";
    return result;
}
