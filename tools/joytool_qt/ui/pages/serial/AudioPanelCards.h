#pragma once

#include <QString>
#include <QtGlobal>

class QWidget;

namespace pages
{
/* 音频页内联样式按语义角色生成：构造时和换配色后走同一份代码，避免两处颜色走样。 */
QString audioRoleStyleSheet(const QString &role);
/* 给控件打上角色属性并立即应用一次样式；换配色后由 AudioPanel::refreshThemeStyles 重刷。 */
void applyAudioRole(QWidget *widget, const QString &role);
/* 控件上记录语义角色的属性名，refreshThemeStyles 按它找需要重刷内联样式的控件。 */
inline constexpr const char kAudioThemeRole[] = "audioThemeRole";

/* 音频页控制区五卡与显示区的构建函数：声明仍在 AudioPanel.h，实现都搬在 AudioPanelCards.cpp。 */
/* 对数曲线默认参数：最大 dB×100、最小 dB×100、系数 K×100 (serial_page.py:768) */
inline constexpr int kCurveLogDefault[3] = {-100, -3000, 300};
/* 自定义曲线默认采样点，对应音量 1、10...100，单位 dB×100 (serial_page.py:763-766) */
inline constexpr int kCurvePointsDefault[11] = {-3000, -1694, -1301, -1061, -908, -781,
                                               -678, -590, -514, -448, -388};
/* 自定义曲线采样点对应的音量档位 (serial_page.py:766) */
inline constexpr int kCurvePointVols[11] = {1, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100};
}
