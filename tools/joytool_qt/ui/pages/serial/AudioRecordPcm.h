#pragma once

#include <QHash>
#include <QString>
#include <QtGlobal>

namespace pages
{
/* 录音采集管线：设备服务开关、PCM 入队与落盘、录音启停与退出收尾、指标与完整性；
   类的声明仍在 AudioRecordController.h，实现都搬在 AudioRecordPcm.cpp。 */
inline constexpr quint16 kRecordEnableCmd = 0x0FEE;   /* 开关设备录音测试服务 */
inline constexpr int kRecordEnableTimeoutMs = 10000;  /* 等 0x0FEE=1 应答的超时 */
inline constexpr int kRecordEnableRetryGapMs = 1500;  /* 开启超时后重试前的等待 */
inline constexpr int kDeviceRebootGuardMs = 3000;     /* 0x0FEE=0 触发重启后的保护期 */
inline constexpr int kPcmQueueMax = 512;              /* PC 侧 PCM 待处理帧上限，约 8 秒 */
inline constexpr int kMetricsThrottleMs = 250;        /* 录音指标最多每 250ms 刷新一次 */
/* 录音模式对应的文件名后缀 (audio_record_controller.py:63-66) */
inline const QHash<int, QString> kModeNames = {
    {1, QStringLiteral("mic_raw_aec_ref")},
    {2, QStringLiteral("mic_raw_aec_out")},
};
}
