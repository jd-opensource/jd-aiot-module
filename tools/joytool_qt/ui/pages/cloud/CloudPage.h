#pragma once

#include <QWidget>

namespace pages
{
/*
 * 云端 JOYINSIDE 页（Gate 3 骨架）。
 * 职责：凭据、取 token、建 WSS、上行命令与收发帧；逻辑全部在 core/transport/ws_client。
 * 功能依据：cloud_page.py 全文、基线「云端 JOYINSIDE」类 FB-380..438。
 */
class CloudPage : public QWidget
{
    Q_OBJECT

public:
    /* 构造云端页。参数说明：parent 是父控件，交给 Qt 管理生命周期。 */
    explicit CloudPage(QWidget *parent = nullptr);
};
}
