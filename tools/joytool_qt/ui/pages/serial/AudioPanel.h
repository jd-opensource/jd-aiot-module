#pragma once

#include <QWidget>

namespace pages
{
class SerialBus;

/*
 * 音频页：音量/增益/灵敏度/音量曲线控制、设备回包显示、录音与播放（含设备 WS 采集的 PCM 与 WAV）。
 * 功能依据：serial_page.py:777-2120（音频页与控制区、曲线、录音）、audio_record_controller.py 全文。
 * 基线：FB-290..FB-379。
 */
class AudioPanel : public QWidget
{
    Q_OBJECT

public:
    /* 构造音频页。参数说明：bus 是串口总线（不接管所有权），parent 是父控件。 */
    explicit AudioPanel(SerialBus *bus, QWidget *parent = nullptr);
};
}
