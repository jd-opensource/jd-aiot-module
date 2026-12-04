#include "model/paths.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>

namespace
{
const char kProjectMarkerFile[] = "CMakeLists.txt";
const char kProjectMainDir[] = "main";
const char kParentStep[] = "../..";

/* 判断一个目录是不是 ESP-IDF 工程根：同时有 CMakeLists.txt 文件与 main 目录。 */
bool isIdfProjectRoot(const QString &dir)
{
    const QDir root(dir);
    return QFileInfo::exists(root.filePath(QLatin1String(kProjectMarkerFile)))
        && QFileInfo(root.filePath(QLatin1String(kProjectMainDir))).isDir();
}

/* 展开路径开头的 ~：对应 Python os.path.expanduser 的常见用法，~user 不处理。 */
QString expandHome(const QString &path)
{
    const bool isHomeOnly = path == QStringLiteral("~");
    const bool isHomeChild = path.startsWith(QStringLiteral("~/")) || path.startsWith(QStringLiteral("~\\"));
    if (!isHomeOnly && !isHomeChild)
    {
        return path;
    }
    return QDir::homePath() + path.mid(1);
}
}

QString paths::appDir()
{
    return QCoreApplication::applicationDirPath();
}

QString paths::resourcePath(const QString &fileName)
{
    /* 先看编进程序的 Qt 资源（CMakeLists 用 qt_add_resources 把 resources/ 挂到 :/ 下），
       资源里没有才退回程序目录——老部署与源码运行都没有资源，行为与原来一致。 */
    const QString packed = QStringLiteral(":/") + fileName;
    if (QFile::exists(packed))
    {
        return packed;
    }
    return QDir(appDir()).filePath(fileName);
}

QStringList paths::projectRootCandidates(const QString &startDir)
{
    QStringList candidates;
    QString current = QDir(startDir).absolutePath();
    while (true)
    {
        candidates.append(current);
        const QString parent = QFileInfo(current).absolutePath();
        // 业务条件：已经到盘根，再往上还是自己，逐级向上到此结束。
        if (parent == current)
        {
            break;
        }
        current = parent;
    }
    return candidates;
}

QString paths::defaultProjectRoot(const QString &startDir)
{
    const QStringList candidates = projectRootCandidates(startDir);
    for (const QString &candidate : candidates)
    {
        // 业务条件：候选目录同时具备 CMakeLists.txt 与 main 目录，判定为工程根。
        if (isIdfProjectRoot(candidate))
        {
            return candidate;
        }
    }
    return QDir(startDir).absoluteFilePath(QLatin1String(kParentStep));
}

QString paths::projectRootFromInput(const QString &input, const QString &fallbackRoot)
{
    const QString trimmed = input.trimmed();
    // 业务条件：输入框留空，按内置默认工程根处理。
    if (trimmed.isEmpty())
    {
        return fallbackRoot;
    }
    return QDir::cleanPath(QDir(expandHome(trimmed)).absolutePath());
}
