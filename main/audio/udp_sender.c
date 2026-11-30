/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#include "udp_sender.h"

#include "lwip/sockets.h"

#include "joyinside_log.h"

#include <string.h>
#include <errno.h>

static bool _udp_send_enalbe = false;

/* 默认镜像目标地址（占位，可按需修改）。
 * 注意：这里只使用本机回环地址作为示例，请按实际调试主机地址替换，
 * 不要提交任何内网地址或个人开发机地址。 */
#define UDP_SENDER_DEFAULT_IP    "127.0.0.1"
#define UDP_SENDER_DEFAULT_PORT  5004

/* 目标地址与 fd 绑定保存。当前实现假定同一时刻只有一个发送 fd 在用，
 * 若需多路可将其扩展为按 fd 索引的表。 */
static struct sockaddr_in s_dest;
static int s_dest_fd = -1;

int udp_sender_open_to(const char *ip, uint16_t port)
{
    if (!ip) {
        return -1;
    }

    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) {
        joyinside_log_err("udp_sender: socket create error: %d", errno);
        return -1;
    }

    memset(&s_dest, 0x00, sizeof(s_dest));
    s_dest.sin_family = AF_INET;
    s_dest.sin_port = htons(port);
    s_dest.sin_addr.s_addr = inet_addr(ip);
    s_dest_fd = fd;

    joyinside_log_info("udp_sender: open success, fd=%d, dest=%s:%u", fd, ip, port);
    return fd;
}

int udp_sender_open(void)
{
    return udp_sender_open_to(UDP_SENDER_DEFAULT_IP, UDP_SENDER_DEFAULT_PORT);
}

int udp_sender_send(const void *data, int len)
{
    if (!_udp_send_enalbe) {
        return -1;
    }

    if (s_dest_fd < 0 || !data || len <= 0) {
        return -1;
    }

    int sent = sendto(s_dest_fd, data, len, 0,
                      (struct sockaddr *)&s_dest, sizeof(s_dest));
    if (sent < 0) {
        //joyinside_log_err("udp_sender: sendto error: %d", errno);
        return -1;
    }
    return sent;
}

void udp_sender_close()
{
    if (s_dest_fd >= 0) {
        close(s_dest_fd);
        s_dest_fd = -1;
    }
}
