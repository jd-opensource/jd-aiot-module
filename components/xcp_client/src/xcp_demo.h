/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef __XCP_DEMO_H__
#define __XCP_DEMO_H__

/*
 * XCP 示例参数
 *
 * 说明：本文件是开源仓库中的示例模板。为避免泄露凭据，设备 PID、设备公私钥
 * 与测试接入点均已替换为占位符，原示例中的设备长期私钥（LTSK）已删除。
 * 使用前请到 JoyInside 控制台为自有产品申请 PID 与设备密钥对，并填入下方宏。
 *
 * 安全要求：
 *   1. 严禁把量产设备的私钥、AccessKey Secret 提交到代码仓库；
 *   2. 调试用的临时地址不要写死内网 IP，改用配置项或环境变量注入；
 *   3. 若不使用本示例，可直接删除 xcp_demo.h / xcp_demo.c。
 */

#define DEV_PRODUCT_ID      0

#define DEV_TYPE            "urn:jd-spec:device:<category>:<vendor-id>:<model>"

/* 设备公钥（Base64，来自 JoyInside 控制台） */
#define DEVICELTPK          "REPLACE_WITH_DEVICE_PUBLIC_KEY"

/* 设备私钥（Base64，仅本地调试使用，禁止提交到仓库） */
#define DEVICELTSK          "REPLACE_WITH_DEVICE_PRIVATE_KEY"

/* 服务端公钥（Base64，由 JoyInside 控制台提供） */
#define SERVERLTPK          "REPLACE_WITH_SERVER_PUBLIC_KEY"

#if (XCP_CONNECT_MODE == XCP_KEY_PAIR_MODE)
#define TEST_SERVER_URL     "test-xiot-device-accesspoint.example.com:2000"
#elif (XCP_CONNECT_MODE == XCP_TLS_PSK_MODE)
#define TEST_SERVER_URL     "test-xiot-device-accesspoint.example.com:2000/endpoint"
#elif (XCP_CONNECT_MODE == XCP_TLS_CRT_MODE)
#define TEST_SERVER_URL_HOST "test-cert-xiot-device-accesspoint.example.com:2000"
#define TEST_SERVER_URL     TEST_SERVER_URL_HOST "/" DEV_DID "/" DEV_TYPE
#endif

#define SERVER_URL          "cert-xiot-device-accesspoint.example.com:2000"

#endif
