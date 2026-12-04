#pragma once

/*
 * 主题设计系统（对应 Python 版 theme.py 全文）。
 * 职责：10 套配色的语义色 token 表与派生色、取色接口、字阶/间距/圆角刻度、
 *       配色名收敛、settings.json 里的配色名读写、按 token 生成 QSS。
 * 入口：paletteColors()/palettes()/resolve()/getColor()/levelColor()/highlightColor()
 *       + Theme 单例（当前配色、切换信号、apply() 把 QSS 与字体装到 QApplication）。
 * 数据方向：theme.qss 里的 {{token}} 占位符 ◄── 本模块按当前配色替换 ◄── 调用方 apply()。
 * 约定：界面代码不写死颜色，一律用语义 token；自绘控件接 Theme::instance()->changed() 重画。
 */

#include <QFont>
#include <QList>
#include <QMap>
#include <QObject>
#include <QString>

namespace widgets
{
namespace theme
{
/* 字号刻度，单位磅；取值与 theme.py:34-38 一致。 */
constexpr int FS_XS = 8;     // 提示、单位、次要说明
constexpr int FS_SM = 9;     // 字段名、按钮文字
constexpr int FS_BASE = 10;  // 正文、输入框
constexpr int FS_MD = 12;    // 卡片标题
constexpr int FS_LG = 15;    // 应用名、空状态主标题

/* 间距刻度，单位像素；取值与 theme.py:42-47 一致。 */
constexpr int SP_XS = 4;    // 紧邻元素之间
constexpr int SP_SM = 8;    // 同组控件之间
constexpr int SP_MD = 12;   // 卡片内边距
constexpr int SP_LG = 16;   // 卡片之间
constexpr int SP_XL = 24;   // 页面外边距
constexpr int SP_XXL = 32;  // 空状态等大留白

/* 圆角刻度，单位像素；取值与 theme.py:50-52 一致。 */
constexpr int RADIUS_SM = 5;   // 小标签、状态点
constexpr int RADIUS_MD = 8;   // 按钮、输入框
constexpr int RADIUS_LG = 12;  // 卡片

/* 用错语义色名时返回洋红，界面上能一眼看出取错色名（theme.py:599）。 */
const char *const WRONG_COLOR = "#ff00ff";

/* 一套配色的清单项：键、中文显示名、深浅模式。 */
struct PaletteInfo
{
    QString key;    // 配色键，同时是 settings.json 里保存的值
    QString label;  // 中文显示名，配色菜单与按钮上显示
    QString mode;   // "dark" 或 "light"
};

/* 按固定顺序列出 10 套配色（深色 6 套在前、浅色 4 套在后）。 */
QList<PaletteInfo> palettes();

/* 把外部配色名收敛成合法键：空/非法→graphite，dark→graphite，light→ivory。 */
QString resolve(const QString &name);

/* 默认配色键，对齐 theme.py:426 的 DEFAULT_PALETTE。 */
QString defaultPalette();

/* 取指定配色（默认当前配色）的完整 token 表；键与 theme.py 的 PALETTES 一致。 */
QMap<QString, QString> paletteColors(const QString &key = QString());

/* 取当前配色下单个语义 color；传 "#rrggbb" 原样返回，传未知 token 返回洋红。 */
QString getColor(const QString &token);

/* 日志等级色（V/D/I/W/E），"RAW" 与未知等级都映射到 R（theme.py:612-624）。 */
QString levelColor(const QString &level);

/* 一整套日志等级色，键为 V/D/I/W/E/RAW（theme.py:823-831）。 */
QMap<QString, QString> levelColors();

/* 数字键高亮底色，slot 取 1~9，越界时夹到 1/9（Python 版越界行为不复制）。 */
QString highlightColor(int slot);

/* 工具自身提示文字色（连接/断开/等待），取当前深浅模式的 shell 色。 */
QString monColor();

/* 界面字体族：按 theme.py:26-27 的候选顺序取第一个系统可用。 */
QString uiFamily();

/* 等宽字体族：按 theme.py:29-30 的候选顺序取第一个系统可用。 */
QString monoFamily();

/* 按字号刻度造界面字体；bold 为真时加粗。 */
QFont uiFont(int pointSize = FS_BASE, bool bold = false);

/* 按字号刻度造等宽字体；bold 为真时加粗。 */
QFont monoFont(int pointSize = FS_BASE, bool bold = false);

/* 按比例调亮/调暗一个 #rrggbb 颜色，ratio>1 调亮、<1 调暗（theme.py:316-330）。 */
QString shade(const QString &value, double ratio);

/* 相对亮度（WCAG 公式，theme.py:333-347）。 */
double luminance(const QString &value);

/* 两个颜色的对比度倍数（WCAG 1:1~21:1，theme.py:350-361）。 */
double contrast(const QString &first, const QString &second);

/* 把前景色朝看得清的方向逐级推进到对比度达标（theme.py:364-381）。 */
QString readable(const QString &foreground, const QString &background, bool darkMode,
                 double target = 3.6);

/* 用一套配色替换模板里的 {{token}} 占位符；未知 token 落成洋红。 */
QString renderStyleSheet(const QString &templateText, const QString &paletteKey);

/* 读 settings.json 里的配色名；文件缺失/坏 JSON/顶层非对象/theme 非法都回落默认。 */
QString loadSavedPalette(const QString &path);

/* 把配色名写进 settings.json，UTF-8、缩进 2、键名 theme；写失败返回 false。 */
bool savePalette(const QString &path, const QString &name);

/* settings.json 的默认位置：可执行文件同目录，语义与 Python 版 main.py:54 一致。 */
QString defaultSettingsPath();

/*
 * 当前配色与切换通知。
 * 为什么要有单例：自绘控件没有 Qt 样式表可依赖，切换配色后必须被叫一次去重画；
 * 页面不重建（FB-454），所以只能发信号而不能重建控件树。
 */
class Theme : public QObject
{
    Q_OBJECT

public:
    /* 取全局唯一实例，首次调用时建对象。 */
    static Theme *instance();

    /* 当前配色键。 */
    QString palette() const;
    /* 当前配色深浅："dark" 或 "light"。 */
    QString mode() const;
    /* 指定配色（默认当前）的中文显示名。 */
    QString label(const QString &name = QString()) const;

    /* 切换配色：非法名按 resolve 收敛；实际配色变了才发 changed()，返回是否变化。 */
    bool setPalette(const QString &name);

    /* 配色名与 JSON 文件的读写路径都走这里，读写失败只影响记忆不影响界面。 */
    QString settingsPath() const;
    /* 改 settings.json 路径，测试用临时目录；传空串恢复默认。 */
    void setSettingsPath(const QString &path);
    /* 读 settings.json 里的配色名并收敛成合法键。 */
    QString savedPalette() const;
    /* 把当前配色写进 settings.json。 */
    bool saveCurrentPalette() const;

    /* 按当前配色渲染 :/theme.qss 模板。 */
    QString styleSheet() const;
    /* 把 QSS、界面字体装到 QApplication，并通知自绘控件重画。 */
    void apply();

signals:
    /* 配色变化：自绘控件接这条信号重画，页面对象不重建。 */
    void changed();

private:
    /* 单例只允许 instance() 构造。 */
    Theme();

    QString m_palette;     // 当前配色键
    QString m_settingsPath;  // settings.json 路径，空串表示用默认位置
};
}
}
