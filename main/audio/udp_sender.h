/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef _UDP_SENDER_H
#define _UDP_SENDER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 简易 UDP 发送模块：用于把上行音频数据镜像发送到指定 IP:Port。
 *
 * 使用方式：
 *   1. 初始化时调用 udp_sender_open() 创建一个 UDP fd 并保存（如存入 g_audio）。
 *   2. 需要发送数据时调用 udp_sender_send(fd, data, len)。
 *   3. 退出时调用 udp_sender_close(fd)。
 */

/* 创建并初始化一个 UDP 发送 fd，目标地址使用默认 IP:Port。
 * 返回 >= 0 的有效 fd；失败返回 -1。 */
int udp_sender_open(void);

/* 创建并初始化一个 UDP 发送 fd，目标地址由参数指定。
 * ip   点分十进制字符串，例如 "127.0.0.1"
 * port 目标端口
 * 返回 >= 0 的有效 fd；失败返回 -1。 */
int udp_sender_open_to(const char *ip, uint16_t port);

/* 使用 fd 将 data 发送到已配置的目标地址。
 * 返回实际发送字节数；失败返回 -1。 */
int udp_sender_send(const void *data, int len);

/* 关闭并释放 fd。 */
void udp_sender_close();

#ifdef __cplusplus
}
#endif

#endif /* _UDP_SENDER_H */