/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef __JOYINSIDE_PARAMS_H
#define __JOYINSIDE_PARAMS_H

/*
 * 该文件原先内置了示例产品的 APPID、AccessKey 与 VENDORID，已在开源版本中移除。
 *
 * 产品凭据统一通过以下方式下发，禁止硬编码：
 *   1. 产线：UART 命令 0x0201；
 *   2. 调试：控制台命令 `setpid <pid> <appid> <accesskey_id> <accesskey_secret> <vendorid>`；
 *   3. 运行期：写入 NVS 的 KV（见 main/dev_info/dev_info.h）。
 *
 * The sample APPID / AccessKey / VENDORID that used to live here were removed
 * for the open-source release. Provision credentials through the UART factory
 * command 0x0201, the `setpid` console command, or the NVS KV entries declared
 * in main/dev_info/dev_info.h. Never hardcode real credentials.
 */

#endif
