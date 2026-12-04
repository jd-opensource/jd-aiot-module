#include "theme.h"

#include <QApplication>
#include <QFile>
#include <QFontDatabase>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QRegularExpression>
#include <QTextStream>
#include <cmath>

namespace widgets
{
namespace theme
{
namespace
{
/* 一套配色里手写的身份色个数：10 套配色只写这些，其余语义色由它们派生。 */
constexpr int IDENTITY_TOKEN_COUNT = 18;
/* 浅色配色的 faint 在原稿里偏浅，统一往深推一档（theme.py:409-416）。 */
constexpr double SHADOW_DARK_RATIO = 0.62;   // 深色配色卡片落影线：卡片色乘这个系数
constexpr double SHADOW_LIGHT_RATIO = 0.88;  // 浅色配色卡片落影线
constexpr double TEXT_CONTRAST_TARGET = 3.6; // 强调色当文字时要求的最低对比度
constexpr int READABLE_MAX_STEPS = 24;       // 对比度推进的最大级数

/* 一个语义色 token 的键值对，只在下面的手写表里用。 */
struct TokenPair
{
    const char *key;    // 语义色名
    const char *value;  // #rrggbb
};

/* 一套配色的手写身份色。 */
struct IdentitySpec
{
    const char *key;    // 配色键
    const char *label;  // 中文显示名
    const char *mode;   // dark/light
    TokenPair tokens[IDENTITY_TOKEN_COUNT];  // 18 个身份色
};

/* 10 套配色，顺序与 theme.py:89-313 一致。 */
const IdentitySpec IDENTITIES[] = {
    {"graphite", "VS Code", "dark",
     {{"bg", "#1e1e1e"}, {"panel", "#252526"}, {"card", "#252526"}, {"elevated", "#2d2d30"},
      {"border", "#3c3c3c"}, {"border_soft", "#2b2b2b"}, {"text", "#d4d4d4"}, {"muted", "#a0a0a0"},
      {"faint", "#6e6e6e"}, {"accent", "#0e639c"}, {"accent_hover", "#1177bb"},
      {"accent_press", "#0a4d7a"}, {"accent_soft", "#04395e"}, {"accent_fg", "#ffffff"},
      {"select", "#264f78"}, {"terminal_bg", "#1e1e1e"}, {"nav_bg", "#252526"},
      {"nav_active", "#37373d"}}},
    {"midnight", "极夜", "dark",
     {{"bg", "#0e1420"}, {"panel", "#121a29"}, {"card", "#16202f"}, {"elevated", "#1e2a3a"},
      {"border", "#2b3a4d"}, {"border_soft", "#1b2634"}, {"text", "#dce6f2"}, {"muted", "#93a4b8"},
      {"faint", "#61748a"}, {"accent", "#4fc3d9"}, {"accent_hover", "#6fd3e6"},
      {"accent_press", "#3aa8bd"}, {"accent_soft", "#12363f"}, {"accent_fg", "#06171b"},
      {"select", "#1d3a4d"}, {"terminal_bg", "#0a1018"}, {"nav_bg", "#121a29"},
      {"nav_active", "#1b3244"}}},
    {"forest", "松林", "dark",
     {{"bg", "#131a16"}, {"panel", "#17201b"}, {"card", "#1b261f"}, {"elevated", "#223027"},
      {"border", "#2e3f34"}, {"border_soft", "#1d2821"}, {"text", "#dfe8e1"}, {"muted", "#9aada0"},
      {"faint", "#6b7d72"}, {"accent", "#6fbf8b"}, {"accent_hover", "#88cfa1"},
      {"accent_press", "#57a473"}, {"accent_soft", "#1c3a28"}, {"accent_fg", "#08170e"},
      {"select", "#27452f"}, {"terminal_bg", "#0f1712"}, {"nav_bg", "#17201b"},
      {"nav_active", "#22392a"}}},
    {"espresso", "咖啡", "dark",
     {{"bg", "#1a1512"}, {"panel", "#201a16"}, {"card", "#261f19"}, {"elevated", "#302720"},
      {"border", "#41352b"}, {"border_soft", "#2a221b"}, {"text", "#ece2d8"}, {"muted", "#b3a294"},
      {"faint", "#857567"}, {"accent", "#d9a05b"}, {"accent_hover", "#e5b478"},
      {"accent_press", "#c08843"}, {"accent_soft", "#3a2b18"}, {"accent_fg", "#1d1206"},
      {"select", "#4a3722"}, {"terminal_bg", "#15100d"}, {"nav_bg", "#201a16"},
      {"nav_active", "#3a2c1e"}}},
    {"plum", "紫夜", "dark",
     {{"bg", "#16131c"}, {"panel", "#1b1724"}, {"card", "#201b2a"}, {"elevated", "#292233"},
      {"border", "#382f46"}, {"border_soft", "#241d2e"}, {"text", "#e8e2ee"}, {"muted", "#a99fb8"},
      {"faint", "#7a7089"}, {"accent", "#b294f0"}, {"accent_hover", "#c3a9f5"},
      {"accent_press", "#9a78dd"}, {"accent_soft", "#2f2650"}, {"accent_fg", "#140c22"},
      {"select", "#3a2f5e"}, {"terminal_bg", "#120f18"}, {"nav_bg", "#1b1724"},
      {"nav_active", "#2f2748"}}},
    {"basalt", "玄武", "dark",
     {{"bg", "#141414"}, {"panel", "#191919"}, {"card", "#1e1e1e"}, {"elevated", "#272727"},
      {"border", "#363636"}, {"border_soft", "#232323"}, {"text", "#ececec"}, {"muted", "#a8a8a8"},
      {"faint", "#757575"}, {"accent", "#dedede"}, {"accent_hover", "#f2f2f2"},
      {"accent_press", "#c2c2c2"}, {"accent_soft", "#333333"}, {"accent_fg", "#141414"},
      {"select", "#3d3d3d"}, {"terminal_bg", "#0f0f0f"}, {"nav_bg", "#191919"},
      {"nav_active", "#303030"}}},
    {"ivory", "象牙", "light",
     {{"bg", "#f4f2ee"}, {"panel", "#fbfaf7"}, {"card", "#ffffff"}, {"elevated", "#f6f4f0"},
      {"border", "#e3ded6"}, {"border_soft", "#efece6"}, {"text", "#1b1a18"}, {"muted", "#5f5b54"},
      {"faint", "#8d877d"}, {"accent", "#111111"}, {"accent_hover", "#333333"},
      {"accent_press", "#000000"}, {"accent_soft", "#eceae4"}, {"accent_fg", "#ffffff"},
      {"select", "#dcd8cf"}, {"terminal_bg", "#ffffff"}, {"nav_bg", "#f0ede7"},
      {"nav_active", "#ffffff"}}},
    {"paper", "纸白", "light",
     {{"bg", "#f7f7f6"}, {"panel", "#ffffff"}, {"card", "#ffffff"}, {"elevated", "#f4f5f6"},
      {"border", "#dfdfdf"}, {"border_soft", "#ededed"}, {"text", "#121417"}, {"muted", "#5d646d"},
      {"faint", "#8b929b"}, {"accent", "#1f6c9f"}, {"accent_hover", "#2b83bb"},
      {"accent_press", "#17567f"}, {"accent_soft", "#e1f0f8"}, {"accent_fg", "#ffffff"},
      {"select", "#d8e6f0"}, {"terminal_bg", "#ffffff"}, {"nav_bg", "#f0f1f2"},
      {"nav_active", "#ffffff"}}},
    {"mist", "雾灰", "light",
     {{"bg", "#eef1f5"}, {"panel", "#f8fafc"}, {"card", "#ffffff"}, {"elevated", "#f3f5f9"},
      {"border", "#dbe1e9"}, {"border_soft", "#e9edf2"}, {"text", "#161a20"}, {"muted", "#59626f"},
      {"faint", "#8792a0"}, {"accent", "#3b5bdb"}, {"accent_hover", "#5471e3"},
      {"accent_press", "#2f49b8"}, {"accent_soft", "#e3e9fd"}, {"accent_fg", "#ffffff"},
      {"select", "#d3ddf7"}, {"terminal_bg", "#ffffff"}, {"nav_bg", "#e9edf3"},
      {"nav_active", "#ffffff"}}},
    {"sand", "沙丘", "light",
     {{"bg", "#f5f0e6"}, {"panel", "#fdfaf3"}, {"card", "#fffdf8"}, {"elevated", "#f7f2e8"},
      {"border", "#e6ddc9"}, {"border_soft", "#f0ead9"}, {"text", "#211d16"}, {"muted", "#665d4c"},
      {"faint", "#948971"}, {"accent", "#956400"}, {"accent_hover", "#ad7807"},
      {"accent_press", "#7d5300"}, {"accent_soft", "#fbf3db"}, {"accent_fg", "#ffffff"},
      {"select", "#ece0c2"}, {"terminal_bg", "#fffdf8"}, {"nav_bg", "#f0e9da"},
      {"nav_active", "#fffdf8"}}},
};

/* 状态色只在深浅两套里各定一份，10 套配色共用（theme.py:54-84）。 */
const TokenPair STATUS_DARK[] = {
    {"ok", "#6cc48c"},        {"ok_soft", "#1b2f22"},     {"warn", "#e0b256"},
    {"warn_soft", "#33290f"}, {"danger", "#e8737f"},      {"danger_soft", "#36181d"},
    {"info", "#5fb8c9"},      {"info_soft", "#132a2f"},   {"shell", "#5fc4a8"},
    {"on_danger", "#2a1216"},
};
const TokenPair STATUS_LIGHT[] = {
    {"ok", "#2f7d51"},        {"ok_soft", "#e3f1e8"},     {"warn", "#8a6100"},
    {"warn_soft", "#fbf1d8"}, {"danger", "#b3374a"},      {"danger_soft", "#fbe7ea"},
    {"info", "#1f6c9f"},      {"info_soft", "#e1f0f8"},   {"shell", "#1d7a6b"},
    {"on_danger", "#ffffff"},
};

/* 日志等级色，深浅各一套（theme.py:430-447）。 */
const TokenPair LEVEL_DARK[] = {
    {"V", "#6f6f7b"}, {"D", "#7d9ff0"}, {"I", "#6cc48c"},
    {"W", "#e0b256"}, {"E", "#e8737f"}, {"R", "#bac2de"},
};
const TokenPair LEVEL_LIGHT[] = {
    {"V", "#8792a0"}, {"D", "#1f6c9f"}, {"I", "#2f7d51"},
    {"W", "#8a6100"}, {"E", "#b3374a"}, {"R", "#3a4353"},
};

/* 数字键 1~9 的高亮底色，深浅各一套（theme.py:451-474）。 */
const char *const HIGHLIGHT_DARK[9] = {
    "#2a6640", "#6a5913", "#874318", "#8a2d3a", "#8f2270",
    "#5c34a0", "#26529b", "#16606b", "#474f78",
};
const char *const HIGHLIGHT_LIGHT[9] = {
    "#9be6ac", "#f2dc7e", "#f7c78f", "#f7adbb", "#f2a3e6",
    "#c2b3f8", "#a9caff", "#99dfe9", "#c0c8de",
};

/* 界面字体候选，按优先级取系统里第一个可用的（theme.py:26-27）。 */
const char *const UI_FONT_CANDIDATES[] = {
    "Microsoft YaHei UI", "Microsoft YaHei", "Segoe UI Variable",
    "Segoe UI", "Helvetica Neue", "Arial",
};
/* 等宽字体候选，日志列对齐要靠等宽（theme.py:29-30）。 */
const char *const MONO_FONT_CANDIDATES[] = {
    "Cascadia Mono", "JetBrains Mono", "Cascadia Code", "Consolas", "Courier New",
};

/* 浅色配色 faint 的覆盖值：原值在浅底上不足 3:1（theme.py:409-416）。 */
struct FaintFix
{
    const char *key;    // 配色键
    const char *value;  // 覆盖后的 faint
};
const FaintFix FAINT_FIXES[] = {
    {"ivory", "#6f6a61"},
    {"paper", "#6e757d"},
    {"mist", "#6d7885"},
    {"sand", "#7a7059"},
};

/* 取手写身份色表里的一套；找不到返回 nullptr。 */
const IdentitySpec *findIdentity(const QString &key)
{
    for (const IdentitySpec &spec : IDENTITIES)
    {
        if (QString::fromLatin1(spec.key) == key)
        {
            return &spec;
        }
    }
    return nullptr;
}

/* 往 token 表里塞一组状态色。 */
void addStatusTokens(QMap<QString, QString> *table, const QString &mode)
{
    const TokenPair *pairs = (mode == QStringLiteral("light")) ? STATUS_LIGHT : STATUS_DARK;
    const int count = (mode == QStringLiteral("light"))
                          ? int(sizeof(STATUS_LIGHT) / sizeof(STATUS_LIGHT[0]))
                          : int(sizeof(STATUS_DARK) / sizeof(STATUS_DARK[0]));
    for (int index = 0; index < count; ++index)
    {
        table->insert(QString::fromLatin1(pairs[index].key), QString::fromLatin1(pairs[index].value));
    }
}

/* 从系统字体族里挑第一个候选，全不可用用兜底名（theme.py:572-585）。 */
QString pickFamily(const char *const *candidates, int count, const QString &fallback)
{
    if (QApplication::instance() == nullptr)
    {
        return fallback;
    }
    const QStringList families = QFontDatabase::families();
    for (int index = 0; index < count; ++index)
    {
        const QString candidate = QString::fromLatin1(candidates[index]);
        if (families.contains(candidate))
        {
            return candidate;
        }
    }
    return fallback;
}

/* 取当前配色键；Theme 未构造时用默认配色，纯函数接口在无界面测试里也能用。 */
QString currentKey()
{
    return Theme::instance()->palette();
}
}

/* 按固定顺序列出 10 套配色。 */
QList<PaletteInfo> palettes()
{
    QList<PaletteInfo> list;
    for (const IdentitySpec &spec : IDENTITIES)
    {
        PaletteInfo info;
        info.key = QString::fromLatin1(spec.key);
        info.label = QString::fromUtf8(spec.label);
        info.mode = QString::fromLatin1(spec.mode);
        list.append(info);
    }
    return list;
}

/* 配色名收敛：合法键原样、dark/light 走别名、其余回落默认。 */
QString resolve(const QString &name)
{
    if (name.isEmpty())
    {
        return defaultPalette();
    }
    for (const IdentitySpec &spec : IDENTITIES)
    {
        if (QString::fromLatin1(spec.key) == name)
        {
            return name;
        }
    }
    if (name == QStringLiteral("dark"))
    {
        return QStringLiteral("graphite");
    }
    if (name == QStringLiteral("light"))
    {
        return QStringLiteral("ivory");
    }
    return defaultPalette();
}

/* 默认配色 graphite。 */
QString defaultPalette()
{
    return QStringLiteral("graphite");
}

/* 一套配色的完整 token 表：身份色 + 状态色 + 派生色 + faint 覆盖。 */
QMap<QString, QString> paletteColors(const QString &key)
{
    const QString wanted = key.isEmpty() ? currentKey() : resolve(key);
    const IdentitySpec *spec = findIdentity(wanted);
    QMap<QString, QString> table;
    if (spec == nullptr)
    {
        return table;
    }
    for (int index = 0; index < IDENTITY_TOKEN_COUNT; ++index)
    {
        table.insert(QString::fromLatin1(spec->tokens[index].key),
                     QString::fromLatin1(spec->tokens[index].value));
    }
    const QString mode = QString::fromLatin1(spec->mode);
    addStatusTokens(&table, mode);

    /* 落影线由卡片色派生：10 套各写一遍既啰嗦又容易漏配（theme.py:384-405）。 */
    const bool darkMode = (mode == QStringLiteral("dark"));
    table.insert(QStringLiteral("shadow"),
                 shade(table.value(QStringLiteral("card")),
                       darkMode ? SHADOW_DARK_RATIO : SHADOW_LIGHT_RATIO));
    /* 旧语义名由身份色派生，保证一套配色里导航/状态栏/竖条颜色自洽。 */
    table.insert(QStringLiteral("nav_active_bg"), table.value(QStringLiteral("nav_active")));
    table.insert(QStringLiteral("nav_active_bar"), table.value(QStringLiteral("accent")));
    table.insert(QStringLiteral("status_bg"), table.value(QStringLiteral("panel")));
    table.insert(QStringLiteral("on_accent"), table.value(QStringLiteral("accent_fg")));
    /* accent 直接当字压在 accent_soft 上对比度不够，按实际对比度推一版可读色。 */
    table.insert(QStringLiteral("accent_text"),
                 readable(table.value(QStringLiteral("accent")),
                          table.value(QStringLiteral("accent_soft")), darkMode,
                          TEXT_CONTRAST_TARGET));

    for (const FaintFix &fix : FAINT_FIXES)
    {
        if (QString::fromLatin1(fix.key) == wanted)
        {
            table.insert(QStringLiteral("faint"), QString::fromLatin1(fix.value));
        }
    }
    return table;
}

/* 取色：直接颜色值原样返回，未知 token 返回洋红便于一眼看出用错。 */
QString getColor(const QString &token)
{
    if (token.startsWith(QLatin1Char('#')))
    {
        return token;
    }
    return paletteColors().value(token, QString::fromLatin1(WRONG_COLOR));
}

/* 等级色：RAW 与未知等级都按 R 上色。 */
QString levelColor(const QString &level)
{
    const bool lightMode = (Theme::instance()->mode() == QStringLiteral("light"));
    const TokenPair *table = lightMode ? LEVEL_LIGHT : LEVEL_DARK;
    const int count = lightMode ? int(sizeof(LEVEL_LIGHT) / sizeof(LEVEL_LIGHT[0]))
                                : int(sizeof(LEVEL_DARK) / sizeof(LEVEL_DARK[0]));
    const QString wanted = (level == QStringLiteral("RAW")) ? QStringLiteral("R") : level;
    for (int index = 0; index < count; ++index)
    {
        if (QString::fromLatin1(table[index].key) == wanted)
        {
            return QString::fromLatin1(table[index].value);
        }
    }
    return QString::fromLatin1(table[count - 1].value);
}

/* 一整套等级色。 */
QMap<QString, QString> levelColors()
{
    const bool lightMode = (Theme::instance()->mode() == QStringLiteral("light"));
    const TokenPair *table = lightMode ? LEVEL_LIGHT : LEVEL_DARK;
    const int count = lightMode ? int(sizeof(LEVEL_LIGHT) / sizeof(LEVEL_LIGHT[0]))
                                : int(sizeof(LEVEL_DARK) / sizeof(LEVEL_DARK[0]));
    QMap<QString, QString> colors;
    for (int index = 0; index < count; ++index)
    {
        QString key = QString::fromLatin1(table[index].key);
        if (key == QStringLiteral("R"))
        {
            key = QStringLiteral("RAW");
        }
        colors.insert(key, QString::fromLatin1(table[index].value));
    }
    return colors;
}

/* 数字键高亮底色，1~9 之外夹到边界（Python 版越界行为刻意不复制）。 */
QString highlightColor(int slot)
{
    const int clamped = qBound(1, slot, 9);
    const bool light = (Theme::instance()->mode() == QStringLiteral("light"));
    return QString::fromLatin1(light ? HIGHLIGHT_LIGHT[clamped - 1] : HIGHLIGHT_DARK[clamped - 1]);
}

/* 工具自身提示文字色。 */
QString monColor()
{
    return paletteColors().value(QStringLiteral("shell"));
}

/* 界面字体族，全不可用回落 TkDefaultFont 对应的 Qt 兜底（不指定即系统默认）。 */
QString uiFamily()
{
    static const QString picked = pickFamily(
        UI_FONT_CANDIDATES, int(sizeof(UI_FONT_CANDIDATES) / sizeof(UI_FONT_CANDIDATES[0])),
        QStringLiteral("Microsoft YaHei"));
    return picked;
}

/* 等宽字体族。 */
QString monoFamily()
{
    static const QString picked = pickFamily(
        MONO_FONT_CANDIDATES, int(sizeof(MONO_FONT_CANDIDATES) / sizeof(MONO_FONT_CANDIDATES[0])),
        QStringLiteral("Courier New"));
    return picked;
}

/* 界面字体。 */
QFont uiFont(int pointSize, bool bold)
{
    QFont font(uiFamily(), pointSize);
    font.setBold(bold);
    return font;
}

/* 等宽字体。 */
QFont monoFont(int pointSize, bool bold)
{
    QFont font(monoFamily(), pointSize);
    font.setBold(bold);
    return font;
}

/* 按比例调亮/调暗，通道值夹在 0~255。 */
QString shade(const QString &value, double ratio)
{
    QString text = value;
    if (text.startsWith(QLatin1Char('#')))
    {
        text.remove(0, 1);
    }
    if (text.size() < 6)
    {
        return value;
    }
    QString result = QStringLiteral("#");
    for (int index = 0; index < 6; index += 2)
    {
        const int channel = text.mid(index, 2).toInt(nullptr, 16);
        const int scaled = qBound(0, int(std::lround(channel * ratio)), 255);
        result += QStringLiteral("%1").arg(scaled, 2, 16, QLatin1Char('0'));
    }
    return result;
}

/* WCAG 相对亮度。 */
double luminance(const QString &value)
{
    QString text = value;
    if (text.startsWith(QLatin1Char('#')))
    {
        text.remove(0, 1);
    }
    double channels[3] = {0.0, 0.0, 0.0};
    for (int index = 0; index < 3; ++index)
    {
        const double raw = text.mid(index * 2, 2).toInt(nullptr, 16) / 255.0;
        channels[index] = (raw <= 0.03928) ? raw / 12.92 : std::pow((raw + 0.055) / 1.055, 2.4);
    }
    return 0.2126 * channels[0] + 0.7152 * channels[1] + 0.0722 * channels[2];
}

/* 对比度倍数。 */
double contrast(const QString &first, const QString &second)
{
    const double high = std::max(luminance(first), luminance(second));
    const double low = std::min(luminance(first), luminance(second));
    return (high + 0.05) / (low + 0.05);
}

/* 逐级推进前景色直到对比度达标，极端情况返回纯白/纯黑。 */
QString readable(const QString &foreground, const QString &background, bool darkMode,
                 double target)
{
    if (contrast(foreground, background) >= target)
    {
        return foreground;
    }
    for (int step = 1; step <= READABLE_MAX_STEPS; ++step)
    {
        const double ratio = darkMode ? (1 + step * 0.08) : (1 - step * 0.04);
        const QString candidate = shade(foreground, ratio);
        if (contrast(candidate, background) >= target)
        {
            return candidate;
        }
    }
    return darkMode ? QStringLiteral("#ffffff") : QStringLiteral("#000000");
}

/* 把模板里的 {{token}} 按指定配色替换掉。 */
QString renderStyleSheet(const QString &templateText, const QString &paletteKey)
{
    const QMap<QString, QString> colors = paletteColors(paletteKey);
    QString result = templateText;
    for (auto it = colors.constBegin(); it != colors.constEnd(); ++it)
    {
        result.replace(QStringLiteral("{{") + it.key() + QStringLiteral("}}"), it.value());
    }
    return result;
}

/* 读配色名；坏文件一律回落默认配色。 */
QString loadSavedPalette(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
    {
        return defaultPalette();
    }
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &error);
    /* 业务条件：解析失败或顶层不是对象都当作坏文件，丢弃后回落默认配色。 */
    if (error.error != QJsonParseError::NoError || !document.isObject())
    {
        return defaultPalette();
    }
    const QJsonValue value = document.object().value(QStringLiteral("theme"));
    /* 业务条件：theme 必须是有效字符串；缺键、空串或类型不对都回落默认配色。 */
    if (!value.isString() || value.toString().isEmpty())
    {
        return defaultPalette();
    }
    return resolve(value.toString());
}

/* 写配色名，缩进 2 与 Python 版 indent=2 对齐，方便两边共用同一文件。 */
bool savePalette(const QString &path, const QString &name)
{
    QFile file(path);
    /* 不用 Text 标志：它会按平台翻译换行，写出的文件在测试里会和基线字节不一致。 */
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        return false;
    }
    QTextStream out(&file);
    out.setEncoding(QStringConverter::Utf8);
    out << "{\n  \"theme\": \"" << resolve(name) << "\"\n}\n";
    out.flush();
    return file.error() == QFileDevice::NoError;
}

/* settings.json 默认放可执行文件同目录，与 Python 版同语义。 */
QString defaultSettingsPath()
{
    return QCoreApplication::applicationDirPath() + QStringLiteral("/settings.json");
}

/* 单例构造：默认配色来自合并前的初始状态，读文件由调用方决定。 */
Theme::Theme()
    : m_palette(defaultPalette())
{
}

/* 单例访问。 */
Theme *Theme::instance()
{
    static Theme theme;
    return &theme;
}

/* 当前配色键。 */
QString Theme::palette() const
{
    return m_palette;
}

/* 当前配色深浅。 */
QString Theme::mode() const
{
    const IdentitySpec *spec = findIdentity(m_palette);
    return spec == nullptr ? QStringLiteral("dark") : QString::fromLatin1(spec->mode);
}

/* 配色中文名。 */
QString Theme::label(const QString &name) const
{
    const IdentitySpec *spec = findIdentity(name.isEmpty() ? m_palette : resolve(name));
    return spec == nullptr ? QString() : QString::fromUtf8(spec->label);
}

/* 切换配色，实际变化才发信号。 */
bool Theme::setPalette(const QString &name)
{
    const QString wanted = resolve(name);
    if (wanted == m_palette)
    {
        return false;
    }
    m_palette = wanted;
    emit changed();
    return true;
}

/* settings.json 路径。 */
QString Theme::settingsPath() const
{
    return m_settingsPath.isEmpty() ? defaultSettingsPath() : m_settingsPath;
}

/* 测试用：改 settings.json 路径。 */
void Theme::setSettingsPath(const QString &path)
{
    m_settingsPath = path;
}

/* 读上次保存的配色名。 */
QString Theme::savedPalette() const
{
    return loadSavedPalette(settingsPath());
}

/* 把当前配色写进 settings.json。 */
bool Theme::saveCurrentPalette() const
{
    return savePalette(settingsPath(), m_palette);
}

/* 按当前配色渲染 QSS 模板；模板资源缺失时退回空串。 */
QString Theme::styleSheet() const
{
    QFile file(QStringLiteral(":/theme.qss"));
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
    {
        return QString();
    }
    return renderStyleSheet(QString::fromUtf8(file.readAll()), m_palette);
}

/* 应用 QSS 与界面字体；字体只设一次正文刻度，各级字号由 QSS 与控件自己取。 */
void Theme::apply()
{
    if (QApplication::instance() != nullptr)
    {
        QApplication::setFont(uiFont(FS_BASE));
        qApp->setStyleSheet(styleSheet());
    }
    emit changed();
}
}
}
