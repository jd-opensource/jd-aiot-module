#include <QLabel>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>
#include <QTabBar>

#include "pages/cloud/CloudPage.h"
#include "widgets/theme.h"

/*
 * 云端页主题适配用例（FB-439）：切配色后页面 QSS 与状态圆点跟着换 token，不重建控件。
 * 另附两张取证截图（ivory 下展开凭据区、ivory 下原始帧分页），供 t31 验收用。
 */
class TestCloudPageTheme : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void followsPaletteSwitch();
    void capturesIvoryEvidence();

private:
    /* 造一个能截图的页面：先切到指定配色再建页，保证构造期就是目标配色。 */
    void preparePage(pages::CloudPage *page, const QString &palette);
};

/*
 * 换配色前先把 settings.json 指到临时目录，避免测试写进程序目录。
 * 参数：无。返回：无。
 */
void TestCloudPageTheme::initTestCase()
{
    QTemporaryDir *dir = new QTemporaryDir();
    QVERIFY(dir->isValid());
    widgets::theme::Theme::instance()->setSettingsPath(dir->filePath(QStringLiteral("settings.json")));
}

/*
 * 按配色造页并给足尺寸，让截图里四张卡都能看到。
 * 参数：page 页面对象；palette 配色键。返回：无。
 */
void TestCloudPageTheme::preparePage(pages::CloudPage *page, const QString &palette)
{
    widgets::theme::Theme::instance()->setPalette(palette);
    page->resize(1180, 900);
    page->show();
    QTest::qWait(30);
}

/*
 * 1 切到 ivory 后页面样式里必须出现 ivory 的卡片底色，且不再出现 graphite 的页面底色。
 * 2 切回 graphite 后两值反过来——证明是订阅 changed 重算，而不是构造期一次性取色。
 * 3 状态圆点跟着配色换成对应的 faint 色。
 * 参数：无。返回：无。
 */
void TestCloudPageTheme::followsPaletteSwitch()
{
    pages::CloudPage page;
    preparePage(&page, QStringLiteral("graphite"));

    const QString graphiteCard = widgets::theme::getColor(QStringLiteral("card"));
    const QString graphiteBg = widgets::theme::getColor(QStringLiteral("bg"));
    QVERIFY2(page.styleSheet().contains(graphiteCard), "graphite 构造期应带上本配色的卡片底色");
    QVERIFY(page.styleSheet().contains(graphiteBg));

    widgets::theme::Theme::instance()->setPalette(QStringLiteral("ivory"));
    const QString ivoryText = widgets::theme::getColor(QStringLiteral("text"));
    QVERIFY2(page.styleSheet().contains(ivoryText), "切到 ivory 后应重算成本配色的文字色");
    QVERIFY2(page.styleSheet().contains(widgets::theme::getColor(QStringLiteral("card"))),
             "切到 ivory 后应重算成本配色的卡片底色");
    QVERIFY2(!page.styleSheet().contains(QStringLiteral("#1e1e1e")),
             "切到 ivory 后不该再残留 graphite 的页面底色");

    QLabel *dot = page.findChild<QLabel *>(QStringLiteral("cloudStatusDot"));
    QVERIFY(dot != nullptr);
    QVERIFY2(dot->styleSheet().contains(widgets::theme::getColor(QStringLiteral("faint"))),
             "状态圆点要按当前配色的 faint 重刷");

    widgets::theme::Theme::instance()->setPalette(QStringLiteral("graphite"));
    QVERIFY(page.styleSheet().contains(graphiteBg));
    QVERIFY(!page.styleSheet().contains(QStringLiteral("#f4f2ee")));
}

/*
 * ivory 下出两张取证截图：展开凭据区、切到原始帧分页。
 * 参数：无。返回：无；截图落 D:\tmp，路径写进测试日志。
 */
void TestCloudPageTheme::capturesIvoryEvidence()
{
    pages::CloudPage page;
    preparePage(&page, QStringLiteral("ivory"));

    page.findChild<QPushButton *>(QStringLiteral("cloudCredentialChip"))->click();
    QTest::qWait(30);
    const QString credPath = QStringLiteral("D:/tmp/cloud-ivory-cred.png");
    QVERIFY2(page.grab().save(credPath), qPrintable(credPath));
    qInfo("evidence: %s", qPrintable(credPath));

    QTabBar *tabs = page.findChild<QTabBar *>(QStringLiteral("cloudLogTabs"));
    QVERIFY(tabs != nullptr);
    tabs->setCurrentIndex(1);
    QTest::qWait(30);
    const QString framePath = QStringLiteral("D:/tmp/cloud-ivory-frames.png");
    QVERIFY2(page.grab().save(framePath), qPrintable(framePath));
    qInfo("evidence: %s", qPrintable(framePath));
}

QTEST_MAIN(TestCloudPageTheme)
#include "test_cloud_page_theme.moc"
