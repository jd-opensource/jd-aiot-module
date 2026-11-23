/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef __XCP_CLIENT_H__
#define __XCP_CLIENT_H__

#include "xiot_protocol.h"

#define	XCP_KEY_PAIR_MODE			(0)
#define	XCP_TLS_PSK_MODE			(1)
#define	XCP_TLS_CRT_MODE			(2)
#define	XCP_CONNECT_MODE			XCP_TLS_CRT_MODE

#if(XCP_CONNECT_MODE == XCP_TLS_CRT_MODE)

#define XCP_CA_CRT_PEM                                                 \
    "-----BEGIN CERTIFICATE-----\n"                                      \
    "MIIBiDCCAS+gAwIBAgIBATAKBggqhkjOPQQDAjAkMQswCQYDVQQGEwJDTjEVMBMG\n" \
    "A1UECgwMSkQgWElPVCBST09UMCAXDTI1MDkwOTA3MDE0M1oYDzMwMjUwMTEwMDcw\n" \
    "MTQzWjAkMQswCQYDVQQGEwJDTjEVMBMGA1UECgwMSkQgWElPVCBST09UMFkwEwYH\n" \
    "KoZIzj0CAQYIKoZIzj0DAQcDQgAEr0NsWK2KMG9Qy1VacR0nkmZrDslVxCdaWSbo\n" \
    "e/fZAJH4T3kjlxEnthMZxb7zkS8eVIPboWggxOyY8aoJ8Wh+2qNQME4wHQYDVR0O\n" \
    "BBYEFDZSeSlhAyvS6y9GHB+UYLUYs/y7MB8GA1UdIwQYMBaAFDZSeSlhAyvS6y9G\n" \
    "HB+UYLUYs/y7MAwGA1UdEwQFMAMBAf8wCgYIKoZIzj0EAwIDRwAwRAIgNlPIWQSm\n" \
    "ZNSlrx1NOivE0M7bsuk5Xi9h/lI4lZDYUI8CIAOzIiNc6t6zkcpHay1RrHnE4/Q3\n" \
    "bRVmAkynOYBRnsjH\n" \
    "-----END CERTIFICATE-----\n"

#endif

void *xcp_client_new(const char *did, const char *dev_type, const char *dev_crt, const char *dev_key);
void xcp_client_delete(void *ctx);

void xcp_client_set_url(void *ctx, const char *url, int opt_port);

int xcp_client_start(void *ctx);
void xcp_client_stop(void *ctx);

int xcp_client_get_packet_id(void *ctx, char id[21]);
int xcp_client_send_raw(void *ctx, const unsigned char *data, int len);
int xcp_client_send(void *ctx, cJSON *data);

typedef void (*xcp_msg_cb_t)(void *ctx, xiot_cloud_msg_t *msg, void *param);
typedef void (*xcp_connect_evt_cb_t)(void *param, int is_connect);
void xcp_client_register_notify(void *ctx, xcp_msg_cb_t msg_cb, xcp_connect_evt_cb_t connect_cb, void *param);

int xcp_client_is_connected(void *ctx);

void xcp_client_generate_accesskey(char *original, char *accesskey);

#endif
