#pragma once

/*
 * 公共控件（对应 Python 版 widgets/controls.py、scroll_frame.py）。
 * 职责：圆角按钮、可点小标签、状态标签、卡片、分组标题、分隔线、圆角输入框、滚动容器。
 * 入口：构造函数与 setActive/setEnabled/setText 等语义方法；样式全部取自 widgets::theme。
 * 数据方向：theme 的 token ──► 控件自绘（QPainter）──► 屏幕；配色变化时接 Theme::changed() 重画。
 * 为什么自绘而不用 QSS：按钮有四种风格 × 三种状态，QSS 要写十几条重复规则；QPainter 一处算完，
 * 且 Qt 的样式表对圆角与父容器透底的支持不如直接画稳。
 */

#include <QFrame>
#include <QLineEdit>
#include <QMap>
#include <QPair>
#include <QPushButton>
#include <QScrollArea>
#include <QSet>
#include <QString>
#include <QVector>
#include <QWidget>

#include <functional>

namespace widgets
{
/* 圆角扁平按钮：四种风格，每种各三态（常规/悬停/按下），禁用态统一灰化。 */
class RoundedButton : public QPushButton
{
    Q_OBJECT

public:
    /* 按钮风格，取值与 controls.py:29-54 的 BUTTON_KINDS 一致。 */
    enum Kind
    {
        Primary,  // 主操作：强调色实心
        Ghost,    // 次操作：浅底加描边
        Subtle,   // 弱操作：只有悬停时才有浅底
        Danger,   // 危险操作：淡红底，悬停变实心红
    };

    /* 造按钮：text 是文字，kind 是风格，parent 交给 Qt 管生命周期。 */
    explicit RoundedButton(const QString &text, Kind kind = Ghost, QWidget *parent = nullptr);

    /* 当前风格。 */
    Kind kind() const;
    /* 切换风格并按新风格重绘。 */
    void setKind(Kind kind);

    /* 当前状态下的填充色；空串表示不填、透出父容器底色。 */
    QString fillColor() const;
    /* 当前状态下的文字色。 */
    QString textColor() const;
    /* 当前状态下的描边色；空串表示不描边。 */
    QString borderColor() const;
    /* 当前状态下的鼠标指针名：可点 hand、禁用 arrow。 */
    QString cursorName() const;

    /* 文字左对齐（默认居中），用于"…"这类靠左的按钮。 */
    void setTextAnchorLeft(bool left);

    /* 按钮尺寸：文字测量宽加两侧内边距，高度不小于 27 像素。 */
    QSize sizeHint() const override;
    /* 最小尺寸与 sizeHint 相同：按钮不随布局压缩文字。 */
    QSize minimumSizeHint() const override;

protected:
    /* 自绘圆角底、描边与文字。 */
    void paintEvent(QPaintEvent *event) override;
    /* 移入重绘：悬停色由 underMouse() 决定。 */
    void enterEvent(QEnterEvent *event) override;
    /* 移出重绘：恢复常规色。 */
    void leaveEvent(QEvent *event) override;

private:
    /* 当前视觉状态：常规/悬停/按下/禁用，取值见 controls.py:189-204。 */
    int visualState() const;

    Kind m_kind;             // 外观风格
    int m_padX;              // 文字左右内边距（像素）
    int m_padY;              // 文字上下内边距（像素）
    bool m_anchorLeft;       // 文字是否左对齐
};

/* 可点击小标签 Chip：自己不切换状态，由所属 ChipGroup 决定。 */
class Chip : public QWidget
{
    Q_OBJECT

public:
    /* 造标签：text 是文字，level 是日志等级码（给了就用等级色），parent 交给 Qt。 */
    explicit Chip(const QString &text, const QString &level = QString(),
                  QWidget *parent = nullptr);

    /* 当前是否激活（选中）态。 */
    bool isActive() const;
    /* 设置激活态：底色 accent_soft，文字用等级色或 accent_text。 */
    void setActive(bool active);
    /* 设置点击回调；ChipGroup 用它统一管理选中集合。 */
    void setCommand(const std::function<void()> &command);

    /* 标签文字。 */
    QString text() const;
    /* 当前激活态文字色：有等级码用等级色，否则用 accent_text；未激活按悬停态取 text/faint。 */
    QString foregroundColor() const;
    /* 标签尺寸：文字测量宽加两侧 9 像素，高度不小于 24 像素。 */
    QSize sizeHint() const override;

signals:
    /* 被点击或键盘激活。 */
    void clicked();

protected:
    /* 自绘圆角底与文字。 */
    void paintEvent(QPaintEvent *event) override;
    /* 移入提亮（未激活时）。 */
    void enterEvent(QEnterEvent *event) override;
    /* 移出恢复。 */
    void leaveEvent(QEvent *event) override;
    /* 空格或回车等同点击一次（有无按钮回调都发 clicked）。 */
    void keyPressEvent(QKeyEvent *event) override;
    /* 鼠标点击：调用回调并发 clicked（分组据此决定切换后的选中）。 */
    void mousePressEvent(QMouseEvent *event) override;

private:
    QString m_text;              // 标签文字
    QString m_level;             // 日志等级码，空串表示普通标签
    bool m_active;               // 是否选中
    bool m_hover;                // 鼠标是否停在标签上
    std::function<void()> m_command;  // 点击回调，可为空
};

/* 一组小标签：多选（再点取消）或单选，选中变化回调一次。 */
class ChipGroup : public QWidget
{
    Q_OBJECT

public:
    /* 造分组：options 是 (键, 显示文字) 列表，multiple 为真可多选，parent 交给 Qt。 */
    explicit ChipGroup(const QVector<QPair<QString, QString>> &options, bool multiple = true,
                       QWidget *parent = nullptr);

    /* 设置选中集合；notify 为假时只改显示、不回调（构造初始选中用）。 */
    void setSelected(const QSet<QString> &keys, bool notify = true);
    /* 当前选中集合（副本）。 */
    QSet<QString> selected() const;
    /* 设置底板颜色 token，例如放进卡片里时用 card。 */
    void setBackground(const QString &token);
    /* 键到 Chip 的映射副本：调用方可逐个挂提示，改副本不影响分组。 */
    QMap<QString, Chip *> chips() const;
    /* 选中集合变化回调。 */
    void setOnChanged(const std::function<void(const QSet<QString> &)> &handler);

private:
    /* 某个标签被点：按单选/多选规则改集合，然后回调。 */
    void toggleChip(const QString &key);
    /* 把 QSS 底色换成当前 token。 */
    void applyBackground();

    QMap<QString, Chip *> m_chips;   // 键到标签
    bool m_multiple;                 // 是否多选
    QString m_background;            // 底板颜色 token
    std::function<void(const QSet<QString> &)> m_onChanged;  // 选中变化回调
};

/* 圆点加文字的状态标签，例如串口连接状态。 */
class StatusPill : public QWidget
{
    Q_OBJECT

public:
    /* 造状态标签：text 是文字，state 取 idle/ok/warn/danger/info，parent 交给 Qt。 */
    explicit StatusPill(const QString &text = QString(), const QString &state = QStringLiteral("idle"),
                        QWidget *parent = nullptr);

    /* 同时更新文字与状态，并按新文字重算尺寸。 */
    void set(const QString &text, const QString &state);
    /* 当前文字。 */
    QString text() const;
    /* 当前状态的圆点颜色。 */
    QString dotColor() const;

    /* 尺寸：8 像素圆点 + 4 像素间距 + 文字宽。 */
    QSize sizeHint() const override;

protected:
    /* 自绘圆点与文字。 */
    void paintEvent(QPaintEvent *event) override;

private:
    QString m_text;   // 状态文字
    QString m_state;  // idle/ok/warn/danger/info
};

/* 圆角卡片容器：圆角底 + 描边 + 顶部内高光 + 底部落影线。 */
class Card : public QFrame
{
    Q_OBJECT

public:
    /* 造卡片：bg/border 都是语义 token，border 传空串表示不描边。 */
    explicit Card(const QString &bg = QStringLiteral("card"),
                  const QString &border = QStringLiteral("border_soft"),
                  QWidget *parent = nullptr);

protected:
    /* 自绘三件套：圆角底、顶部亮线、底部深线。 */
    void paintEvent(QPaintEvent *event) override;

private:
    QString m_bg;      // 卡片底色 token
    QString m_border;  // 描边 token，空串表示不描边
};

/* 分组标题：左侧 3 像素主色竖条加加粗标题文字。 */
class SectionTitle : public QWidget
{
    Q_OBJECT

public:
    /* 造标题：text 是标题文字，bg 是底板 token，parent 交给 Qt。 */
    explicit SectionTitle(const QString &text, const QString &bg = QStringLiteral("card"),
                          QWidget *parent = nullptr);

    /* 标题文字。 */
    QString text() const;
    /* 标题尺寸：竖条加间距加文字宽。 */
    QSize sizeHint() const override;

protected:
    /* 自绘竖条与文字。 */
    void paintEvent(QPaintEvent *event) override;

private:
    QString m_text;  // 标题文字
    QString m_bg;    // 底板 token
};

/* 1 像素分隔线：横线高 1、竖线宽 1，颜色取 border_soft。 */
class Separator : public QWidget
{
    Q_OBJECT

public:
    /* 造分隔线：orientation 决定横竖，parent 交给 Qt。 */
    explicit Separator(Qt::Orientation orientation, QWidget *parent = nullptr);

protected:
    /* 画一条 1 像素线。 */
    void paintEvent(QPaintEvent *event) override;
};

/* 圆角单行输入框：外观走 QSS（对象名 roundedEntry），内部就是 QLineEdit 的全部接口。 */
class RoundedLineEdit : public QLineEdit
{
    Q_OBJECT

public:
    /* 造输入框：parent 交给 Qt；宽度由布局或调用方 setFixedWidth 决定。 */
    explicit RoundedLineEdit(QWidget *parent = nullptr);
};

/* 纵向滚动容器：内容高超过容器时出现右侧滚动条，滚轮按 Qt 的每格 3 行、每行 20 像素滚动
   （对应 scroll_frame.py 的 3 单位 × 20px）。 */
class ScrollFrame : public QScrollArea
{
    Q_OBJECT

public:
    /* 造滚动容器：parent 交给 Qt；内容放进 body() 返回的控件里。 */
    explicit ScrollFrame(QWidget *parent = nullptr);

    /* 内容容器：调用方把自己的控件放进去。 */
    QWidget *body() const;

protected:
    /* 轮子在内容区上时按每格 3 行、每行 20 像素滚动；内容放得下时不吃事件。 */
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    QWidget *m_body;  // 内容容器
};

/* 工厂：造一条已上色的分隔线，调用方自行加进布局。 */
Separator *separator(Qt::Orientation orientation, QWidget *parent = nullptr);

/* 工厂：造分组标题，调用方自行加进布局。 */
SectionTitle *sectionTitle(const QString &text, const QString &bg = QStringLiteral("card"),
                           QWidget *parent = nullptr);

/* 工厂：造圆角输入框，用法与 QLineEdit 完全一致（对应 controls.py:850 的 entry()）。 */
RoundedLineEdit *entry(QWidget *parent = nullptr);

/* 工厂：造开关式小标签，点击在开与关之间翻转并把新状态交给回调。 */
Chip *toggleChip(const QString &text, bool active, const std::function<void(bool)> &onChange,
                 QWidget *parent = nullptr);
}
