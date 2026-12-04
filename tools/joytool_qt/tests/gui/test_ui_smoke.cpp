#include <QTabBar>
#include <QtTest>

#include "pages/serial/SerialPage.h"

/*
 * 界面层冒烟测试：确认 joytool_ui 静态库能链、SerialPage 能构造、五个子标签齐全。
 * 这是 Gate 3 各面板 owner 写界面单测的样板（tests/gui/ 下的用例自动用 offscreen 平台跑）。
 */
class TestUiSmoke : public QObject
{
    Q_OBJECT

private slots:
    /* 串口页构造后应有五个子标签，行号与子页一一对应。 */
    void serialPageHasFiveViews();
};

/*
 * 断言子标签栏有五个标签且文案顺序固定。
 * 参数：无。返回：无；失败时由 QCOMPARE 报错。
 */
void TestUiSmoke::serialPageHasFiveViews()
{
    pages::SerialPage page;
    QTabBar *tabs = page.findChild<QTabBar *>(QStringLiteral("viewTabs"));
    QVERIFY(tabs != nullptr);
    QCOMPARE(tabs->count(), 5);
    QCOMPARE(tabs->tabText(0), QStringLiteral("监视"));
    QCOMPARE(tabs->tabText(4), QStringLiteral("升级"));
}

QTEST_MAIN(TestUiSmoke)
#include "test_ui_smoke.moc"
