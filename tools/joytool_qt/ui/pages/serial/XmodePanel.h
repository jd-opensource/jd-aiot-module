#pragma once

#include <QWidget>

namespace pages
{
/*
 * MCU 升级页（XMODE）：第二路串口的打开/关闭、六个接收故障注入按钮、XMODEM 接收进度与日志框。
 * 职责：自己开第二路串口（不走监视页那条会话），用 core/transport/XmodemReceiver 跑接收状态机。
 * 功能依据：serial_page.py:4046-4747（_build_mcu_page 到 _crc16_xmodem）。
 * 基线：FB-171..FB-203。
 */
class XmodePanel : public QWidget
{
    Q_OBJECT

public:
    /* 构造 MCU 升级页。参数说明：parent 是父控件。 */
    explicit XmodePanel(QWidget *parent = nullptr);
};
}
