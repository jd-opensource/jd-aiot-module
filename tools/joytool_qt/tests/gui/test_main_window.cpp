#include <QApplication>
#include <QLabel>
#include <QMenu>
#include <QScrollBar>
#include <QSignalSpy>
#include <QWheelEvent>
#include <QtTest>

#include "widgets/controls.h"
#include "widgets/nav_bar.h"
#include "widgets/theme.h"

/*
 * 窗口外壳与公共控件单测。
 * 说明：app/MainWindow.cpp 只编进可执行文件、不在 joytool_ui 库里（CMakeLists 只读），
 *       所以这里测的是 MainWindow 直接组装的同一批部件与同一份窗口尺寸计算——
 *       导航项、品牌区字号自适应、配色按钮与菜单、细轨、还原尺寸、公共控件。
 * 功能依据：Python 版 main.py 全文、widgets/controls.py、widgets/scroll_frame.py
 *           与 theme.py（基线 FB-451..572）。
 */
class TestMainWindow : public QObject
{
    Q_OBJECT

private slots:
    /* 启动时先设还原尺寸：1920×1080 屏幕得到 1382×756 且水平居中、垂直偏上。 */
    void normalWindowMetrics();
    /* 导航项：两项、顺序、键与文字固定。 */
    void navBarItems();
    /* 选中态：只有当前页高亮，左侧 3 像素竖条用 emph 色。 */
    void navSelectionHighlight();
    /* 悬停反馈：移入有悬停标志，移出恢复，悬停不画竖条。 */
    void navHoverFeedback();
    /* 点击导航项发页键；键盘空格同样切页。 */
    void navClickAndKeyboard();
    /* 品牌标题字号随导航宽度自适应：400 宽用 15 磅，最窄也在 10~15 之间。 */
    void brandTitleFit();
    /* 配色按钮：显示当前配色名，菜单 10 项且带深浅后缀，选中回调发配色键。 */
    void paletteButtonAndMenu();
    /* 细轨固定 34 像素，按钮文字随展开态在 ◀ 与 ☰ 间切换。 */
    void toggleRail();
    /* 圆角按钮四种风格与三态取色，禁用态灰化且不触发回调。 */
    void roundedButtonStyles();
    /* 按钮最小高度 27、文字更新后宽度变大、键盘可激活。 */
    void roundedButtonMeasureAndKeyboard();
    /* Chip：点击转发、激活态取色、最小高度、键盘激活。 */
    void chipBasics();
    /* ChipGroup：多选取消、单选互斥、初始选中不回调、底板可换。 */
    void chipGroupBehaviour();
    /* 状态标签五种状态色与文字更新。 */
    void statusPillStates();
    /* 分隔线横 1 高、竖 1 宽；分组标题文字与尺寸。 */
    void separatorAndSectionTitle();
    /* 滚动容器：滚动条步长 20 像素，滚轮在容器内滚动一格 20 像素。 */
    void scrollFrameWheelStep();
};

/* 还原尺寸计算。 */
void TestMainWindow::normalWindowMetrics()
{
    const QSize normal = widgets::metrics::normalWindowSize(QSize(1920, 1080));
    QCOMPARE(normal, QSize(1382, 756));
    const QPoint position = widgets::metrics::normalWindowPosition(QSize(1920, 1080), normal);
    QCOMPARE(position.x(), 269);
    QCOMPARE(position.y(), 108);

    /* 小屏幕先被最小尺寸顶住，再被上限截断。 */
    QCOMPARE(widgets::metrics::normalWindowSize(QSize(1024, 768)), QSize(1180, 740));
    QCOMPARE(widgets::metrics::normalWindowSize(QSize(3840, 2160)), QSize(1500, 960));
    QCOMPARE(widgets::metrics::WINDOW_MIN_WIDTH, 1180);
    QCOMPARE(widgets::metrics::WINDOW_MIN_HEIGHT, 740);
    QCOMPARE(widgets::metrics::NAV_MIN_WIDTH, 208);
    QCOMPARE(widgets::metrics::PAGE_MIN_WIDTH, 620);
    QCOMPARE(widgets::metrics::RAIL_WIDTH, 34);
}

/* 导航项清单。 */
void TestMainWindow::navBarItems()
{
    widgets::NavBar bar;
    const QVector<widgets::NavItem *> items = bar.items();
    QCOMPARE(items.size(), 2);
    QCOMPARE(items.at(0)->key(), QStringLiteral("serial"));
    QCOMPARE(items.at(0)->label(), QStringLiteral("串口助手"));
    QCOMPARE(items.at(1)->key(), QStringLiteral("cloud"));
    QCOMPARE(items.at(1)->label(), QStringLiteral("JOYINSIDE"));
    QCOMPARE(bar.itemAt(2), nullptr);
}

/* 选中态高亮。 */
void TestMainWindow::navSelectionHighlight()
{
    widgets::NavBar bar;
    bar.setActivePage(QStringLiteral("cloud"));
    QCOMPARE(bar.activeKey(), QStringLiteral("cloud"));
    QVERIFY(!bar.items().at(0)->isActive());
    QVERIFY(bar.items().at(1)->isActive());
    QCOMPARE(bar.items().at(1)->indicatorWidth(), 3);
    QCOMPARE(bar.items().at(1)->indicatorColor(), QStringLiteral("accent"));
    QVERIFY(bar.items().at(0)->indicatorColor().isEmpty());
}

/* 悬停反馈。 */
void TestMainWindow::navHoverFeedback()
{
    widgets::NavBar bar;
    widgets::NavItem *item = bar.items().at(0);
    QEnterEvent enter(QPointF(4, 4), QPointF(4, 4), QPointF(4, 4));
    QApplication::sendEvent(item, &enter);
    QVERIFY(item->isHovered());
    QEvent leave(QEvent::Leave);
    QApplication::sendEvent(item, &leave);
    QVERIFY(!item->isHovered());
    /* 悬停不是选中：不能画竖条。 */
    QVERIFY(item->indicatorColor().isEmpty());
}

/* 点击与键盘切页。 */
void TestMainWindow::navClickAndKeyboard()
{
    widgets::NavBar bar;
    QSignalSpy spy(&bar, &widgets::NavBar::pageRequested);
    QTest::mouseClick(bar.items().at(1), Qt::LeftButton);
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.first().first().toString(), QStringLiteral("cloud"));
    QTest::keyClick(bar.items().at(0), Qt::Key_Space);
    QCOMPARE(spy.count(), 2);
    QCOMPARE(spy.last().first().toString(), QStringLiteral("serial"));
}

/* 品牌标题字号自适应。 */
void TestMainWindow::brandTitleFit()
{
    widgets::BrandMark brand;
    QCOMPARE(brand.fittedTitlePointSize(400), 15);
    const int narrow = brand.fittedTitlePointSize(208);
    QVERIFY(narrow >= 10 && narrow <= 15);
    QVERIFY(brand.sizeHint().height() >= widgets::metrics::BRAND_MARK_SIZE);
}

/* 配色按钮与菜单。 */
void TestMainWindow::paletteButtonAndMenu()
{
    widgets::theme::Theme::instance()->setPalette(QStringLiteral("graphite"));
    widgets::PaletteButton button;
    QCOMPARE(button.labelText(), QStringLiteral("VS Code"));
    const QStringList labels = button.menuLabels();
    QCOMPARE(labels.size(), 10);
    QCOMPARE(labels.first(), QStringLiteral("VS Code · 深"));
    QCOMPARE(labels.last(), QStringLiteral("沙丘 · 浅"));

    QMenu *menu = button.createMenu(&button);
    QVERIFY(menu != nullptr);
    QCOMPARE(menu->actions().size(), 10);
    QAction *forestAction = menu->actions().at(2);
    QCOMPARE(forestAction->data().toString(), QStringLiteral("forest"));
    QSignalSpy spy(&button, &widgets::PaletteButton::palettePicked);
    emit forestAction->triggered();
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.first().first().toString(), QStringLiteral("forest"));
    menu->deleteLater();
}

/* 细轨。 */
void TestMainWindow::toggleRail()
{
    widgets::ToggleRail rail;
    QCOMPARE(rail.minimumWidth(), 34);
    QCOMPARE(rail.maximumWidth(), 34);
    QCOMPARE(rail.glyph(), QStringLiteral("◀"));
    rail.setExpanded(false);
    QCOMPARE(rail.glyph(), QStringLiteral("☰"));
    QSignalSpy spy(&rail, &widgets::ToggleRail::toggleRequested);
    QTest::mouseClick(&rail, Qt::LeftButton);
    QCOMPARE(spy.count(), 1);
}

/* 圆角按钮风格与三态。 */
void TestMainWindow::roundedButtonStyles()
{
    widgets::theme::Theme::instance()->setPalette(QStringLiteral("graphite"));
    widgets::RoundedButton primary(QStringLiteral("发送"), widgets::RoundedButton::Primary);
    widgets::RoundedButton ghost(QStringLiteral("清空"), widgets::RoundedButton::Ghost);
    widgets::RoundedButton subtle(QStringLiteral("更多"), widgets::RoundedButton::Subtle);
    widgets::RoundedButton danger(QStringLiteral("断开"), widgets::RoundedButton::Danger);

    QCOMPARE(primary.fillColor(), QStringLiteral("accent"));
    QCOMPARE(ghost.fillColor(), QStringLiteral("elevated"));
    QVERIFY(subtle.fillColor().isEmpty());
    QCOMPARE(danger.fillColor(), QStringLiteral("danger_soft"));
    QCOMPARE(primary.textColor(), QStringLiteral("accent_fg"));
    QCOMPARE(danger.textColor(), QStringLiteral("danger"));
    QCOMPARE(danger.borderColor(), QStringLiteral("danger_soft"));
    QCOMPARE(ghost.borderColor(), QStringLiteral("border"));
    QVERIFY(primary.borderColor().isEmpty());
    QCOMPARE(primary.cursorName(), QStringLiteral("hand"));

    danger.setEnabled(false);
    QVERIFY(danger.fillColor().isEmpty());
    QCOMPARE(danger.textColor(), QStringLiteral("faint"));
    QVERIFY(danger.borderColor().isEmpty());
    QCOMPARE(danger.cursorName(), QStringLiteral("arrow"));
}

/* 按钮尺寸与键盘。 */
void TestMainWindow::roundedButtonMeasureAndKeyboard()
{
    widgets::RoundedButton button(QStringLiteral("开始"), widgets::RoundedButton::Primary);
    QCOMPARE(button.sizeHint().height(), qMax(27, button.fontMetrics().height() + 10));
    const int narrow = button.sizeHint().width();
    button.setText(QStringLiteral("停止循环发送"));
    QVERIFY(button.sizeHint().width() > narrow);

    QSignalSpy spy(&button, &QAbstractButton::clicked);
    button.setFocus();
    QTest::keyClick(&button, Qt::Key_Space);
    QCOMPARE(spy.count(), 1);
    button.setEnabled(false);
    QTest::keyClick(&button, Qt::Key_Space);
    QCOMPARE(spy.count(), 1);
}

/* Chip 基础行为。 */
void TestMainWindow::chipBasics()
{
    widgets::theme::Theme::instance()->setPalette(QStringLiteral("graphite"));
    widgets::Chip chip(QStringLiteral("I"));
    QCOMPARE(chip.sizeHint().height(), qMax(24, chip.fontMetrics().height() + 6));
    QCOMPARE(chip.foregroundColor(), QStringLiteral("faint"));
    int clicks = 0;
    chip.setCommand([&clicks]() { ++clicks; });
    QTest::mouseClick(&chip, Qt::LeftButton);
    QCOMPARE(clicks, 1);
    QVERIFY(!chip.isActive());
    chip.setActive(true);
    QCOMPARE(chip.foregroundColor(), QStringLiteral("accent_text"));

    widgets::Chip levelChip(QStringLiteral("W"), QStringLiteral("W"));
    levelChip.setActive(true);
    QCOMPARE(levelChip.foregroundColor(), widgets::theme::levelColor(QStringLiteral("W")));

    QSignalSpy spy(&chip, &widgets::Chip::clicked);
    QTest::keyClick(&chip, Qt::Key_Return);
    QCOMPARE(spy.count(), 1);
    QCOMPARE(clicks, 2);
}

/* ChipGroup 行为。 */
void TestMainWindow::chipGroupBehaviour()
{
    const QVector<QPair<QString, QString>> options = {
        {QStringLiteral("V"), QStringLiteral("V")},
        {QStringLiteral("D"), QStringLiteral("D")},
        {QStringLiteral("I"), QStringLiteral("I")},
        {QStringLiteral("W"), QStringLiteral("W")},
    };
    widgets::ChipGroup multi(options, true);
    int changes = 0;
    QSet<QString> lastSet;
    multi.setOnChanged([&changes, &lastSet](const QSet<QString> &keys)
    {
        ++changes;
        lastSet = keys;
    });
    /* 初始选中只改显示，不回调。 */
    multi.setSelected({QStringLiteral("I")}, false);
    QCOMPARE(changes, 0);
    QVERIFY(multi.chips().value(QStringLiteral("I"))->isActive());
    QTest::mouseClick(multi.chips().value(QStringLiteral("I")), Qt::LeftButton);
    QCOMPARE(changes, 1);
    QVERIFY(multi.selected().isEmpty());
    QTest::mouseClick(multi.chips().value(QStringLiteral("W")), Qt::LeftButton);
    QCOMPARE(lastSet.size(), 1);
    QVERIFY(lastSet.contains(QStringLiteral("W")));

    widgets::ChipGroup single(options, false);
    single.setSelected({QStringLiteral("V")}, false);
    QTest::mouseClick(single.chips().value(QStringLiteral("D")), Qt::LeftButton);
    QCOMPARE(single.selected().size(), 1);
    QVERIFY(single.selected().contains(QStringLiteral("D")));
    QTest::mouseClick(single.chips().value(QStringLiteral("D")), Qt::LeftButton);
    QCOMPARE(single.selected().size(), 1);
    QVERIFY(single.selected().contains(QStringLiteral("D")));

    single.setBackground(QStringLiteral("card"));
    QVERIFY(single.styleSheet().contains(widgets::theme::getColor(QStringLiteral("card"))));
    QMap<QString, widgets::Chip *> copy = single.chips();
    copy.remove(QStringLiteral("V"));
    QCOMPARE(single.chips().size(), 4);
}

/* 状态标签。 */
void TestMainWindow::statusPillStates()
{
    widgets::StatusPill pill;
    QCOMPARE(pill.dotColor(), QStringLiteral("faint"));
    pill.set(QStringLiteral("已连接"), QStringLiteral("ok"));
    QCOMPARE(pill.dotColor(), QStringLiteral("ok"));
    QCOMPARE(pill.text(), QStringLiteral("已连接"));
    pill.set(QStringLiteral("超时"), QStringLiteral("warn"));
    QCOMPARE(pill.dotColor(), QStringLiteral("warn"));
    pill.set(QStringLiteral("失败"), QStringLiteral("danger"));
    QCOMPARE(pill.dotColor(), QStringLiteral("danger"));
    pill.set(QStringLiteral("提示"), QStringLiteral("info"));
    QCOMPARE(pill.dotColor(), QStringLiteral("info"));
    const int narrow = pill.sizeHint().width();
    pill.set(QStringLiteral("等待设备返回结果"), QStringLiteral("info"));
    QVERIFY(pill.sizeHint().width() > narrow);
}

/* 分隔线与分组标题。 */
void TestMainWindow::separatorAndSectionTitle()
{
    widgets::Separator *horizontal = widgets::separator(Qt::Horizontal);
    QCOMPARE(horizontal->height(), 1);
    widgets::Separator vertical(Qt::Vertical);
    QCOMPARE(vertical.width(), 1);
    delete horizontal;

    widgets::SectionTitle title(QStringLiteral("设备连接"));
    QCOMPARE(title.text(), QStringLiteral("设备连接"));
    QVERIFY(title.sizeHint().width() > 12);
    QVERIFY(title.sizeHint().height() > 0);
}

/* 滚动容器滚轮步长。 */
void TestMainWindow::scrollFrameWheelStep()
{
    widgets::ScrollFrame frame;
    frame.resize(200, 100);
    frame.body()->setMinimumHeight(400);
    frame.show();
    QApplication::processEvents();
    QScrollBar *bar = frame.verticalScrollBar();
    QCOMPARE(bar->singleStep(), 20);
    QVERIFY(bar->maximum() > 0);
    const int before = bar->value();
    QPointF local(10, 10);
    QWheelEvent wheel(local, frame.viewport()->mapToGlobal(local.toPoint()), QPoint(0, 0),
                      QPoint(0, -120), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(frame.viewport(), &wheel);
    /* 每格 3 行 × 每行 20 像素（与 scroll_frame.py:45-140 的 3 单位一致）。 */
    QCOMPARE(bar->value(), before + QApplication::wheelScrollLines() * 20);

    /* 内容放得下时不滚：视口偏移保持 0。 */
    widgets::ScrollFrame shortFrame;
    shortFrame.resize(200, 200);
    shortFrame.show();
    QApplication::processEvents();
    QWheelEvent idleWheel(local, shortFrame.viewport()->mapToGlobal(local.toPoint()),
                          QPoint(0, 0), QPoint(0, -120), Qt::NoButton, Qt::NoModifier,
                          Qt::NoScrollPhase, false);
    QApplication::sendEvent(shortFrame.viewport(), &idleWheel);
    QCOMPARE(shortFrame.verticalScrollBar()->value(), 0);
    frame.hide();
    shortFrame.hide();
}

QTEST_MAIN(TestMainWindow)
#include "test_main_window.moc"
