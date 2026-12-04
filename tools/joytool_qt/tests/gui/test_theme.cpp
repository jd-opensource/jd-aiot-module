#include <QApplication>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

#include "widgets/theme.h"

/*
 * 主题设计系统单测：10 套配色 token、派生色与对比度、配色名收敛、
 * 等级色与高亮色、刻度常量、QSS 模板替换、settings.json 记忆。
 * 功能依据：Python 版 theme.py 全文与 main.py:61-95（基线 FB-451..473）。
 */
class TestTheme : public QObject
{
    Q_OBJECT

private slots:
    /* 十套配色：顺序、数量、深浅分组都要固定。 */
    void paletteListAndOrder();
    /* 配色名收敛：空值/非法名回落 graphite，dark/light 走别名。 */
    void resolveAliases();
    /* 石墨配色的关键 token 取值必须与 theme.py 一致。 */
    void graphiteTokens();
    /* 每套配色的派生色与状态色都由身份色推出。 */
    void derivedTokens();
    /* 强调色当文字时必须达到 3.6:1 对比度。 */
    void accentTextContrast();
    /* 浅色配色的 faint 覆盖值。 */
    void faintOverrides();
    /* 状态色只在深浅两套里定义，10 套配色共用。 */
    void statusColorsShared();
    /* 等级色：RAW 与未知等级都按 R；高亮色 1~9 九色互不相同。 */
    void levelAndHighlightColors();
    /* 取色接口：直接颜色值原样返回，未知语义名给洋红。 */
    void getColorFallbacks();
    /* 字阶、间距、圆角刻度。 */
    void scales();
    /* theme.qss 模板按每套配色替换后不残留占位符，且带该配色的色值。 */
    void styleSheetTemplate();
    /* theme.qss 补齐的选择器与 token：控件三态/表格选中/日志区底色都由 token 提供 (t27)。 */
    void styleSheetCoversWidgetStates();
    /* settings.json 写入格式（缩进 2）与读回。 */
    void settingsRoundTrip();
    /* 五种坏 settings.json 都回落默认配色，light 映射 ivory。 */
    void settingsBadFiles();
    /* 单例切换配色：变化才发信号、深浅跟随、可写回文件。 */
    void themeSwitchAndPersist();
};

/* 10 套配色顺序与深浅分组。 */
void TestTheme::paletteListAndOrder()
{
    const QList<widgets::theme::PaletteInfo> list = widgets::theme::palettes();
    QCOMPARE(list.size(), 10);
    const QStringList expected = {"graphite", "midnight", "forest", "espresso", "plum",
                                  "basalt", "ivory", "paper", "mist", "sand"};
    QStringList actual;
    for (const widgets::theme::PaletteInfo &info : list)
    {
        actual << info.key;
    }
    QCOMPARE(actual, expected);
    QCOMPARE(list.first().label, QStringLiteral("VS Code"));
    QCOMPARE(list.last().label, QStringLiteral("沙丘"));
    for (int index = 0; index < 6; ++index)
    {
        QCOMPARE(list.at(index).mode, QStringLiteral("dark"));
    }
    for (int index = 6; index < 10; ++index)
    {
        QCOMPARE(list.at(index).mode, QStringLiteral("light"));
    }
}

/* 配色名收敛。 */
void TestTheme::resolveAliases()
{
    QCOMPARE(widgets::theme::resolve(QString()), QStringLiteral("graphite"));
    QCOMPARE(widgets::theme::resolve(QStringLiteral("dark")), QStringLiteral("graphite"));
    QCOMPARE(widgets::theme::resolve(QStringLiteral("light")), QStringLiteral("ivory"));
    QCOMPARE(widgets::theme::resolve(QStringLiteral("rainbow")), QStringLiteral("graphite"));
    QCOMPARE(widgets::theme::resolve(QStringLiteral("forest")), QStringLiteral("forest"));
}

/* 石墨配色的关键 token。 */
void TestTheme::graphiteTokens()
{
    const QMap<QString, QString> colors = widgets::theme::paletteColors(QStringLiteral("graphite"));
    QCOMPARE(colors.value(QStringLiteral("bg")), QStringLiteral("#1e1e1e"));
    QCOMPARE(colors.value(QStringLiteral("panel")), QStringLiteral("#252526"));
    QCOMPARE(colors.value(QStringLiteral("card")), QStringLiteral("#252526"));
    QCOMPARE(colors.value(QStringLiteral("elevated")), QStringLiteral("#2d2d30"));
    QCOMPARE(colors.value(QStringLiteral("accent")), QStringLiteral("#0e639c"));
    QCOMPARE(colors.value(QStringLiteral("accent_hover")), QStringLiteral("#1177bb"));
    QCOMPARE(colors.value(QStringLiteral("accent_press")), QStringLiteral("#0a4d7a"));
    QCOMPARE(colors.value(QStringLiteral("accent_soft")), QStringLiteral("#04395e"));
    QCOMPARE(colors.value(QStringLiteral("text")), QStringLiteral("#d4d4d4"));
    QCOMPARE(colors.value(QStringLiteral("nav_active")), QStringLiteral("#37373d"));
}

/* 派生色与状态色。 */
void TestTheme::derivedTokens()
{
    for (const widgets::theme::PaletteInfo &info : widgets::theme::palettes())
    {
        const QMap<QString, QString> colors = widgets::theme::paletteColors(info.key);
        QCOMPARE(colors.value(QStringLiteral("status_bg")), colors.value(QStringLiteral("panel")));
        QCOMPARE(colors.value(QStringLiteral("nav_active_bg")),
                 colors.value(QStringLiteral("nav_active")));
        QCOMPARE(colors.value(QStringLiteral("nav_active_bar")),
                 colors.value(QStringLiteral("accent")));
        QCOMPARE(colors.value(QStringLiteral("on_accent")), colors.value(QStringLiteral("accent_fg")));
        const double ratio = (info.mode == QStringLiteral("dark")) ? 0.62 : 0.88;
        QCOMPARE(colors.value(QStringLiteral("shadow")),
                 widgets::theme::shade(colors.value(QStringLiteral("card")), ratio));
        QVERIFY(colors.contains(QStringLiteral("ok")));
        QVERIFY(colors.contains(QStringLiteral("on_danger")));
    }
}

/* 强调色当文字的对比度。 */
void TestTheme::accentTextContrast()
{
    for (const widgets::theme::PaletteInfo &info : widgets::theme::palettes())
    {
        const QMap<QString, QString> colors = widgets::theme::paletteColors(info.key);
        const double ratio = widgets::theme::contrast(colors.value(QStringLiteral("accent_text")),
                                                      colors.value(QStringLiteral("accent_soft")));
        QVERIFY2(ratio >= 3.6 - 1e-9,
                 qPrintable(QStringLiteral("%1 的 accent_text 对比度只有 %2")
                                .arg(info.key)
                                .arg(ratio)));
    }
}

/* 浅色配色的 faint 覆盖。 */
void TestTheme::faintOverrides()
{
    const QMap<QString, QString> expected = {
        {QStringLiteral("ivory"), QStringLiteral("#6f6a61")},
        {QStringLiteral("paper"), QStringLiteral("#6e757d")},
        {QStringLiteral("mist"), QStringLiteral("#6d7885")},
        {QStringLiteral("sand"), QStringLiteral("#7a7059")},
    };
    for (auto it = expected.constBegin(); it != expected.constEnd(); ++it)
    {
        QCOMPARE(widgets::theme::paletteColors(it.key()).value(QStringLiteral("faint")), it.value());
    }
}

/* 状态色只随深浅变化。 */
void TestTheme::statusColorsShared()
{
    QMap<QString, int> okValues;
    for (const widgets::theme::PaletteInfo &info : widgets::theme::palettes())
    {
        const QMap<QString, QString> colors = widgets::theme::paletteColors(info.key);
        okValues[colors.value(QStringLiteral("ok"))] += 1;
        /* 业务条件：同深度的 6 套（或 4 套）配色，ok 必须完全相同。 */
        QCOMPARE(colors.value(QStringLiteral("shell")).size(), 7);
    }
    QCOMPARE(okValues.size(), 2);
    QCOMPARE(okValues.value(QStringLiteral("#6cc48c")), 6);
    QCOMPARE(okValues.value(QStringLiteral("#2f7d51")), 4);
}

/* 等级色与高亮色。 */
void TestTheme::levelAndHighlightColors()
{
    widgets::theme::Theme::instance()->setPalette(QStringLiteral("graphite"));
    QCOMPARE(widgets::theme::levelColor(QStringLiteral("RAW")),
             widgets::theme::levelColor(QStringLiteral("R")));
    QCOMPARE(widgets::theme::levelColor(QStringLiteral("?")),
             widgets::theme::levelColor(QStringLiteral("R")));
    const QMap<QString, QString> levels = widgets::theme::levelColors();
    QCOMPARE(levels.size(), 6);
    QVERIFY(levels.contains(QStringLiteral("RAW")));
    QCOMPARE(levels.value(QStringLiteral("I")), QStringLiteral("#6cc48c"));

    QCOMPARE(widgets::theme::highlightColor(1), QStringLiteral("#2a6640"));
    QSet<QString> distinct;
    for (int slot = 1; slot <= 9; ++slot)
    {
        distinct.insert(widgets::theme::highlightColor(slot));
    }
    QCOMPARE(distinct.size(), 9);
    QCOMPARE(widgets::theme::highlightColor(0), widgets::theme::highlightColor(1));

    widgets::theme::Theme::instance()->setPalette(QStringLiteral("ivory"));
    QCOMPARE(widgets::theme::highlightColor(9), QStringLiteral("#c0c8de"));
    widgets::theme::Theme::instance()->setPalette(QStringLiteral("graphite"));
}

/* 取色接口。 */
void TestTheme::getColorFallbacks()
{
    widgets::theme::Theme::instance()->setPalette(QStringLiteral("graphite"));
    QCOMPARE(widgets::theme::getColor(QStringLiteral("#123456")), QStringLiteral("#123456"));
    QCOMPARE(widgets::theme::getColor(QStringLiteral("no_such_role")),
             QStringLiteral("#ff00ff"));
    QCOMPARE(widgets::theme::getColor(QStringLiteral("bg")), QStringLiteral("#1e1e1e"));
    QCOMPARE(widgets::theme::monColor(), widgets::theme::paletteColors().value(
                                            QStringLiteral("shell")));
}

/* 刻度常量。 */
void TestTheme::scales()
{
    QCOMPARE(widgets::theme::FS_XS, 8);
    QCOMPARE(widgets::theme::FS_SM, 9);
    QCOMPARE(widgets::theme::FS_BASE, 10);
    QCOMPARE(widgets::theme::FS_MD, 12);
    QCOMPARE(widgets::theme::FS_LG, 15);
    QCOMPARE(widgets::theme::SP_XS, 4);
    QCOMPARE(widgets::theme::SP_SM, 8);
    QCOMPARE(widgets::theme::SP_MD, 12);
    QCOMPARE(widgets::theme::SP_LG, 16);
    QCOMPARE(widgets::theme::SP_XL, 24);
    QCOMPARE(widgets::theme::SP_XXL, 32);
    QCOMPARE(widgets::theme::RADIUS_SM, 5);
    QCOMPARE(widgets::theme::RADIUS_MD, 8);
    QCOMPARE(widgets::theme::RADIUS_LG, 12);
    QVERIFY(widgets::theme::uiFont(12, true).bold());
    QCOMPARE(widgets::theme::uiFont(12).pointSize(), 12);
}

/* theme.qss 模板替换。 */
void TestTheme::styleSheetTemplate()
{
    QString path = QFINDTESTDATA("../../ui/theme.qss");
    if (path.isEmpty())
    {
        path = QFINDTESTDATA("ui/theme.qss");
    }
    QVERIFY2(!path.isEmpty(), "找不到 ui/theme.qss");
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly | QIODevice::Text));
    const QString templateText = QString::fromUtf8(file.readAll());
    QVERIFY(templateText.contains(QStringLiteral("{{bg}}")));
    for (const widgets::theme::PaletteInfo &info : widgets::theme::palettes())
    {
        const QString rendered = widgets::theme::renderStyleSheet(templateText, info.key);
        QVERIFY2(!rendered.contains(QStringLiteral("{{")), qPrintable(info.key + " 有未替换占位符"));
        const QString bg = widgets::theme::paletteColors(info.key).value(QStringLiteral("bg"));
        QVERIFY2(rendered.contains(bg), qPrintable(info.key + " 的 QSS 没带 bg 色"));
    }
}

/* theme.qss 补齐后的选择器与 token：三态、表格选中、日志区底色都走 token (t27)。 */
void TestTheme::styleSheetCoversWidgetStates()
{
    QString path = QFINDTESTDATA("../../ui/theme.qss");
    if (path.isEmpty())
    {
        path = QFINDTESTDATA("ui/theme.qss");
    }
    QVERIFY2(!path.isEmpty(), "找不到 ui/theme.qss");
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly | QIODevice::Text));
    const QString templateText = QString::fromUtf8(file.readAll());

    const QStringList requiredSelectors = {
        QStringLiteral("QPushButton#stopLoopButton {"),
        QStringLiteral("QPushButton#stopLoopButton:hover"),
        QStringLiteral("QPushButton#stopLoopButton:disabled"),
        QStringLiteral("QPlainTextEdit#logText"),
        QStringLiteral("QFrame#deviceCard, QFrame#logCard"),
        QStringLiteral("#logCardTitle"),
        QStringLiteral("QLineEdit:disabled"),
        QStringLiteral("QComboBox:hover"),
        QStringLiteral("QComboBox:disabled"),
        QStringLiteral("QSpinBox:disabled"),
        QStringLiteral("QCheckBox::indicator:checked"),
        QStringLiteral("QCheckBox:disabled"),
        QStringLiteral("QProgressBar:disabled"),
        QStringLiteral("QProgressBar::chunk:disabled"),
        QStringLiteral("QTableWidget::item:selected"),
        QStringLiteral("QHeaderView::section"),
        QStringLiteral("QHeaderView::section:hover"),
        QStringLiteral("QTabBar::tab:disabled"),
        QStringLiteral("QScrollBar::handle:vertical:hover"),
        QStringLiteral("QScrollBar:horizontal:disabled"),
    };
    for (const QString &selector : requiredSelectors)
    {
        QVERIFY2(templateText.contains(selector), qPrintable(selector + " 选择器缺失"));
    }

    /* 业务条件：日志区与「停止循环」按钮必须用 token，不能写死颜色。
       规则块用「换行 + 右括号」定位：token 自身以 }} 结尾，不能按第一个 } 截断。 */
    const int logStart = templateText.indexOf(QStringLiteral("QPlainTextEdit#logText"));
    const int logEnd = templateText.indexOf(QStringLiteral("\n}"), logStart);
    QVERIFY(logStart >= 0 && logEnd > logStart);
    QVERIFY2(templateText.mid(logStart, logEnd - logStart).contains(QStringLiteral("{{terminal_bg}}")),
             "日志区底色没用 terminal_bg token");
    const int stopStart = templateText.indexOf(QStringLiteral("QPushButton#stopLoopButton {"));
    const int stopEnd = templateText.indexOf(QStringLiteral("\n}"), stopStart);
    QVERIFY(stopStart >= 0 && stopEnd > stopStart);
    const QString stopRule = templateText.mid(stopStart, stopEnd - stopStart);
    QVERIFY(stopRule.contains(QStringLiteral("{{danger}}")));
    QVERIFY(stopRule.contains(QStringLiteral("{{on_danger}}")));

    /* 渲染后不许出现未定义 token 的洋红兜底色。 */
    const QString rendered =
        widgets::theme::renderStyleSheet(templateText, QStringLiteral("graphite"));
    QVERIFY(!rendered.contains(QStringLiteral("#ff00ff")));
    const QMap<QString, QString> colors = widgets::theme::paletteColors(QStringLiteral("graphite"));
    QVERIFY(rendered.contains(colors.value(QStringLiteral("danger"))));
    QVERIFY(rendered.contains(colors.value(QStringLiteral("terminal_bg"))));
}

/* settings.json 写入与读回。 */
void TestTheme::settingsRoundTrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("settings.json"));
    QVERIFY(widgets::theme::savePalette(path, QStringLiteral("forest")));
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly | QIODevice::Text));
    const QString content = QString::fromUtf8(file.readAll()).replace(QStringLiteral("\r\n"),
                                                                     QStringLiteral("\n"));
    QCOMPARE(content, QStringLiteral("{\n  \"theme\": \"forest\"\n}\n"));
    QCOMPARE(widgets::theme::loadSavedPalette(path), QStringLiteral("forest"));
    /* 别名在写入时就收敛，文件里只留合法配色键。 */
    QVERIFY(widgets::theme::savePalette(path, QStringLiteral("light")));
    QCOMPARE(widgets::theme::loadSavedPalette(path), QStringLiteral("ivory"));
}

/* 坏 settings.json 一律回落默认配色。 */
void TestTheme::settingsBadFiles()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("settings.json"));
    /* 业务条件：文件不存在时用默认配色。 */
    QCOMPARE(widgets::theme::loadSavedPalette(path), QStringLiteral("graphite"));

    const QVector<QString> badContents = {
        QStringLiteral("{ this is not json"),
        QStringLiteral("[1, 2]"),
        QStringLiteral("{\"theme\": \"\"}"),
        QStringLiteral("{\"theme\": \"rainbow\"}"),
        QStringLiteral("{\"theme\": 42}"),
    };
    for (const QString &content : badContents)
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text));
        file.write(content.toUtf8());
        file.close();
        QCOMPARE(widgets::theme::loadSavedPalette(path), QStringLiteral("graphite"));
    }

    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text));
    file.write("{\"theme\": \"light\"}");
    file.close();
    QCOMPARE(widgets::theme::loadSavedPalette(path), QStringLiteral("ivory"));
}

/* 单例切换与写回。 */
void TestTheme::themeSwitchAndPersist()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    widgets::theme::Theme *theme = widgets::theme::Theme::instance();
    theme->setSettingsPath(dir.filePath(QStringLiteral("settings.json")));
    QSignalSpy spy(theme, &widgets::theme::Theme::changed);

    QCOMPARE(theme->palette(), QStringLiteral("graphite"));
    QVERIFY(theme->setPalette(QStringLiteral("forest")));
    QCOMPARE(spy.count(), 1);
    QCOMPARE(theme->palette(), QStringLiteral("forest"));
    QCOMPARE(theme->mode(), QStringLiteral("dark"));
    QCOMPARE(theme->label(), QStringLiteral("松林"));
    QVERIFY(!theme->setPalette(QStringLiteral("forest")));
    QVERIFY(theme->setPalette(QStringLiteral("ivory")));
    QCOMPARE(theme->mode(), QStringLiteral("light"));
    QVERIFY(theme->saveCurrentPalette());
    QCOMPARE(theme->savedPalette(), QStringLiteral("ivory"));

    /* 界面字体与 QSS 装配：字体按正文刻度设到 QApplication 上。 */
    theme->apply();
    QCOMPARE(QApplication::font().pointSize(), widgets::theme::FS_BASE);

    theme->setPalette(QStringLiteral("graphite"));
    theme->setSettingsPath(QString());
}

QTEST_MAIN(TestTheme)
#include "test_theme.moc"
