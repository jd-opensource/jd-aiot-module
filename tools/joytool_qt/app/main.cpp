#include <QApplication>
#include <QFile>
#include <QSerialPortInfo>
#include <QStringList>
#include <QTextStream>
#include <QTimer>

#include "MainWindow.h"

namespace
{
const char *const SCREENSHOT_FLAG = "--screenshot";
const char *const SELF_CHECK_FLAG = "--self-check";
const char *const PAGE_FLAG = "--page";
const char *const VIEW_FLAG = "--view";

/* 读入编译进资源的主题样式，读不到返回空串（界面回落到 Qt 默认配色） */
QString loadStyleSheet()
{
    QFile file(QStringLiteral(":/theme.qss"));
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
    {
        return QString();
    }
    return QString::fromUtf8(file.readAll());
}

/* 取 --screenshot 后面紧跟的图片路径，没给这个参数返回空串 */
QString screenshotPath(const QStringList &arguments)
{
    const int index = arguments.indexOf(QString::fromLatin1(SCREENSHOT_FLAG));
    if (index < 0 || index + 1 >= arguments.size())
    {
        return QString();
    }
    return arguments.at(index + 1);
}

/* 取 --self-check 后面紧跟的报告文件路径，没给这个参数返回空串 */
QString selfCheckPath(const QStringList &arguments)
{
    const int index = arguments.indexOf(QString::fromLatin1(SELF_CHECK_FLAG));
    if (index < 0 || index + 1 >= arguments.size())
    {
        return QString();
    }
    return arguments.at(index + 1);
}

/* 取 --page / --view 后面紧跟的整数，没给或不是整数时返回 fallback（截图取证用） */
int intOption(const QStringList &arguments, const char *flag, int fallback)
{
    const int index = arguments.indexOf(QString::fromLatin1(flag));
    if (index < 0 || index + 1 >= arguments.size())
    {
        return fallback;
    }
    bool ok = false;
    const int value = arguments.at(index + 1).toInt(&ok);
    return ok ? value : fallback;
}

/*
 * 写自检报告：Qt 版本、窗口实际尺寸、系统枚举到的串口。
 * 参数：
 *     window: 已经 show() 出来的主窗口，用来取真实窗口尺寸。
 *     path: 报告写到哪里，UTF-8 文本。
 * 返回：
 *     写入成功返回 true。
 */
bool writeSelfCheck(const QWidget &window, const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text))
    {
        return false;
    }

    QTextStream out(&file);
    out << "qt=" << qVersion() << "\n";
    out << "window=" << window.width() << "x" << window.height() << "\n";

    const QList<QSerialPortInfo> ports = QSerialPortInfo::availablePorts();
    out << "ports=" << ports.size() << "\n";
    for (const QSerialPortInfo &port : ports)
    {
        out << "port=" << port.portName() << " desc=" << port.description() << "\n";
    }
    return true;
}
}

/*
 * 程序入口。
 * 参数：
 *     argc/argv: Qt 标准命令行参数，额外认两个用于自动验收：
 *                --screenshot <路径> 截主窗口图，--self-check <路径> 写自检报告。
 * 返回：
 *     进程退出码，0 表示正常；截图失败 2，自检报告写失败 3。
 */
int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("JOYTOOL"));
    app.setApplicationVersion(QStringLiteral("0.1.0"));
    app.setStyleSheet(loadStyleSheet());

    MainWindow window;
    window.show();

    const QString shotFile = screenshotPath(app.arguments());
    const QString checkFile = selfCheckPath(app.arguments());
    if (!shotFile.isEmpty() || !checkFile.isEmpty())
    {
        int exitCode = 0;
        /* 截图取证先切到指定页与子页，再等一轮事件循环让控件完成布局 */
        window.selectPage(intOption(app.arguments(), PAGE_FLAG, 0));
        window.selectSerialView(intOption(app.arguments(), VIEW_FLAG, 0));
        QTimer::singleShot(800, &app, [&window, shotFile, checkFile, &exitCode]()
        {
            if (!checkFile.isEmpty() && !writeSelfCheck(window, checkFile))
            {
                exitCode = 3;
            }
            if (!shotFile.isEmpty() && !window.grab().save(shotFile))
            {
                exitCode = 2;
            }
            QApplication::quit();
        });
        app.exec();
        return exitCode;
    }

    return app.exec();
}
