#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 启动 WiFi STA（SSID/PASS 宏在 udp_record.c 内）。 */
void udp_record_wifi_start(void);

/* 初始化录音资源（socket + 任务），开机即录。
 * 前置：board_init/board_start 和 WiFi 已就绪。 */
void udp_record_init(void);

/* 录音模块独立 main：board_init/start + WiFi + 自动 enable，函数本身不返回。 */
void udp_record_app_main(void);

#ifdef __cplusplus
}
#endif