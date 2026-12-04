#pragma once

#include <QWidget>

namespace pages
{
/*
 * 串口助手页（Gate 3 骨架）。
 * 职责：顶部子标签栏（监视 / 产测 / 音频 / MCU 升级 / 升级）+ 五个子页；
 * 五个子页各自独立成文件，由各自的 owner 实现，本文件只负责切换。
 * 功能依据：serial_page.py:616-719（_build_ui / _build_view_switcher / _show_view）、
 *          基线 FB-474..577 中与页面结构有关的行。
 */
class SerialPage : public QWidget
{
    Q_OBJECT

public:
    /* 构造串口页。参数说明：parent 是父控件，交给 Qt 管理生命周期。 */
    explicit SerialPage(QWidget *parent = nullptr);
};
}
