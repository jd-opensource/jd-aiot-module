#include <QLabel>
#include <QtTest>

#include "pages/serial/SerialBus.h"
#include "pages/serial/UpgradePanel.h"
#include "widgets/theme.h"

/*
 * 升级页主题适配单测（offscreen 平台）：切配色后，页面里所有按 token 上色的小字都要重取，
 * 不停在旧配色上（升级页 t27 之前是「构造期取色一次」，改完后订阅 Theme::changed）。
 * 依据：docs/gate3-evidence/theme-audit.md 第 6 节的 8 个取色站点。
 */
class TestUpgradePanelTheme : public QObject
{
    Q_OBJECT

private slots:
    void init();
    void cleanup();
    void labelsFollowPaletteSwitch();
    void fileLabelRolesFollowPalette();

private:
    /* 某个具名标签当前的 color 样式表。参数说明：panel 升级页，name 对象名。返回：样式表原文。 */
    QString colorSheet(pages::UpgradePanel *panel, const QString &name) const;
};

void TestUpgradePanelTheme::init()
{
    widgets::theme::Theme::instance()->setPalette(QStringLiteral("graphite"));
}

void TestUpgradePanelTheme::cleanup()
{
    widgets::theme::Theme::instance()->setPalette(QStringLiteral("graphite"));
}

QString TestUpgradePanelTheme::colorSheet(pages::UpgradePanel *panel, const QString &name) const
{
    QLabel *label = panel->findChild<QLabel *>(name);
    if (label == nullptr)
    {
        return QString();
    }
    return label->styleSheet();
}

/*
 * 深色切浅色后，状态行/前置提示/说明/完成提示/进度行标签都改成 ivory 的 token 值。
 * 参数：无。返回：无。
 */
void TestUpgradePanelTheme::labelsFollowPaletteSwitch()
{
    pages::SerialBus bus;
    pages::UpgradePanel panel(&bus);
    const QMap<QString, QString> graphite =
        widgets::theme::paletteColors(QStringLiteral("graphite"));
    QVERIFY(colorSheet(&panel, QStringLiteral("upgradeStatusLabel"))
                .contains(graphite.value(QStringLiteral("muted"))));
    QVERIFY(colorSheet(&panel, QStringLiteral("upgradeNeedConnectLabel"))
                .contains(graphite.value(QStringLiteral("warn"))));

    widgets::theme::Theme::instance()->setPalette(QStringLiteral("ivory"));
    const QMap<QString, QString> ivory = widgets::theme::paletteColors(QStringLiteral("ivory"));
    const QString statusSheet = colorSheet(&panel, QStringLiteral("upgradeStatusLabel"));
    QVERIFY2(statusSheet.contains(ivory.value(QStringLiteral("muted"))), qPrintable(statusSheet));
    QVERIFY(!statusSheet.contains(graphite.value(QStringLiteral("muted"))));
    QVERIFY(colorSheet(&panel, QStringLiteral("upgradeNeedConnectLabel"))
                .contains(ivory.value(QStringLiteral("warn"))));
    QVERIFY(colorSheet(&panel, QStringLiteral("upgradeDescriptionLabel"))
                .contains(ivory.value(QStringLiteral("faint"))));
    QVERIFY(colorSheet(&panel, QStringLiteral("upgradeFinishHint"))
                .contains(ivory.value(QStringLiteral("faint"))));
    QVERIFY(colorSheet(&panel, QStringLiteral("upgradeProgressCaption"))
                .contains(ivory.value(QStringLiteral("muted"))));
}

/*
 * 固件标签的两个语义色（未选 muted / 已选 text）在切配色后也跟着换。
 * 参数：无。返回：无。
 */
void TestUpgradePanelTheme::fileLabelRolesFollowPalette()
{
    pages::SerialBus bus;
    pages::UpgradePanel panel(&bus);
    const QMap<QString, QString> graphite =
        widgets::theme::paletteColors(QStringLiteral("graphite"));
    QVERIFY(colorSheet(&panel, QStringLiteral("upgradeFileLabel"))
                .contains(graphite.value(QStringLiteral("muted"))));

    panel.setFirmwarePath(QStringLiteral("D:/fw/fw_ota.bin"));
    QVERIFY(colorSheet(&panel, QStringLiteral("upgradeFileLabel"))
                .contains(graphite.value(QStringLiteral("text"))));

    widgets::theme::Theme::instance()->setPalette(QStringLiteral("ivory"));
    const QMap<QString, QString> ivory = widgets::theme::paletteColors(QStringLiteral("ivory"));
    QVERIFY(colorSheet(&panel, QStringLiteral("upgradeFileLabel"))
                .contains(ivory.value(QStringLiteral("text"))));

    /* 清掉选择后退回未选态的弱化色，且是当前配色的值。 */
    panel.setFirmwarePath(QString());
    QVERIFY(colorSheet(&panel, QStringLiteral("upgradeFileLabel"))
                .contains(ivory.value(QStringLiteral("muted"))));
}

QTEST_MAIN(TestUpgradePanelTheme)
#include "test_upgrade_panel_theme.moc"
