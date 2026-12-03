#include "model/paths.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtTest>

namespace
{
/* 造一个像 ESP-IDF 工程根的目录：CMakeLists.txt 文件加 main 目录。 */
bool makeProjectRoot(const QString &dirPath)
{
    const QDir dir(dirPath);
    if (!QDir().mkpath(dir.filePath(QStringLiteral("main"))))
    {
        return false;
    }
    QFile marker(dir.filePath(QStringLiteral("CMakeLists.txt")));
    return marker.open(QIODevice::WriteOnly);
}

/* 判断目录本身是不是工程根，与实现同一判据，用来给回退用例做前置检查。 */
bool isProjectRoot(const QString &dirPath)
{
    const QDir dir(dirPath);
    return QFileInfo::exists(dir.filePath(QStringLiteral("CMakeLists.txt")))
        && QFileInfo(dir.filePath(QStringLiteral("main"))).isDir();
}
}

class TestPathsRules : public QObject
{
    Q_OBJECT

private slots:
    void appDirMatchesApplicationDirPath();
    void resourcePathJoinsAppDir();
    void candidatesWalkUpOneLevelAtATime();
    void defaultProjectRootFindsNearestAncestor();
    void defaultProjectRootFallsBackTwoLevels();
    void projectRootFromInputEmptyUsesFallback();
    void projectRootFromInputCleansPath();
    void projectRootFromInputExpandsHome();
};

void TestPathsRules::appDirMatchesApplicationDirPath()
{
    QCOMPARE(paths::appDir(), QCoreApplication::applicationDirPath());
    QVERIFY(!paths::appDir().isEmpty());
}

void TestPathsRules::resourcePathJoinsAppDir()
{
    QCOMPARE(paths::resourcePath(QStringLiteral("commands.json")),
             QDir(paths::appDir()).filePath(QStringLiteral("commands.json")));
}

void TestPathsRules::candidatesWalkUpOneLevelAtATime()
{
    QTemporaryDir dir;
    const QString deep = QDir(dir.path()).filePath(QStringLiteral("a/b/c"));
    QVERIFY(QDir().mkpath(deep));

    const QStringList candidates = paths::projectRootCandidates(deep);
    QVERIFY(candidates.size() >= 3);
    QCOMPARE(candidates.at(0), QDir(deep).absolutePath());
    QCOMPARE(candidates.at(1), QDir(dir.path()).absolutePath() + QStringLiteral("/a/b"));
    QCOMPARE(candidates.at(2), QDir(dir.path()).absolutePath() + QStringLiteral("/a"));
    // 每一级都是上一级的上级，最后停在盘根
    for (int index = 1; index < candidates.size(); ++index)
    {
        QCOMPARE(QFileInfo(candidates.at(index)).absoluteFilePath(),
                 QFileInfo(QFileInfo(candidates.at(index - 1)).absolutePath()).absoluteFilePath());
    }
    QVERIFY(QFileInfo(candidates.last()).isRoot());
}

void TestPathsRules::defaultProjectRootFindsNearestAncestor()
{
    QTemporaryDir dir;
    const QString root = QDir(dir.path()).filePath(QStringLiteral("esp-proj"));
    QVERIFY(makeProjectRoot(root));
    const QString start = QDir(root).filePath(QStringLiteral("tools/joytool"));
    QVERIFY(QDir().mkpath(start));

    QCOMPARE(paths::defaultProjectRoot(start), QDir(root).absolutePath());
}

void TestPathsRules::defaultProjectRootFallsBackTwoLevels()
{
    QTemporaryDir dir;
    const QString start = QDir(dir.path()).filePath(QStringLiteral("x/y"));
    QVERIFY(QDir().mkpath(start));

    // 前置条件：上级目录里不能碰巧有工程根，否则本来就不会走回退分支
    for (const QString &candidate : paths::projectRootCandidates(start))
    {
        if (isProjectRoot(candidate))
        {
            QSKIP("上级目录里已有工程根，无法验证回退分支");
        }
    }
    QCOMPARE(paths::defaultProjectRoot(start), QDir(start).absoluteFilePath(QStringLiteral("../..")));
}

void TestPathsRules::projectRootFromInputEmptyUsesFallback()
{
    const QString fallback = QStringLiteral("D:/tmp/fallback");
    QCOMPARE(paths::projectRootFromInput(QString(), fallback), fallback);
    QCOMPARE(paths::projectRootFromInput(QStringLiteral("   "), fallback), fallback);
}

void TestPathsRules::projectRootFromInputCleansPath()
{
    QTemporaryDir dir;
    const QString messy = QStringLiteral("  ") + dir.path() + QStringLiteral("/proj/  ");
    const QString expected = QDir::cleanPath(QDir(dir.path()).filePath(QStringLiteral("proj")));
    QCOMPARE(paths::projectRootFromInput(messy, QStringLiteral("D:/tmp/fallback")), expected);
}

void TestPathsRules::projectRootFromInputExpandsHome()
{
    const QString expected = QDir::cleanPath(QDir::homePath() + QStringLiteral("/proj"));
    QCOMPARE(paths::projectRootFromInput(QStringLiteral("~/proj"), QStringLiteral("D:/tmp/fallback")),
             expected);
}

QTEST_GUILESS_MAIN(TestPathsRules)

#include "test_paths_rules.moc"
