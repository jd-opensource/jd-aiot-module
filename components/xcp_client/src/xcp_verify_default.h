/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef __XCP_VERIFY_DEFAULT_H__
#define __XCP_VERIFY_DEFAULT_H__

#include <stdint.h>

int init_message_create(char *buf, int len, unsigned int timestamp);
int verify_start_message_create(char *buf, int len, unsigned int timestamp, const char *publick_key);
int verify_finish_message_create(char *buf, int len, unsigned int timestamp, const char *did, const char *dev_type, unsigned char signature[64]);
int xcp_tls_psk_handshake_message_create(char *buf, int len, unsigned int timestamp, const char *did, const char *dev_type, int product_id);

int server_init_message_check(const char *buf, int len);
int server_verify_start_message_check(const char *buf, int len, char **server_pub_key, char **server_signature);
int server_verify_finsh_check(const char *buf, int len);

void curve25519_create_key(unsigned char public_key[32], unsigned char secret_key[32]);
void curve25519_generate_shared_key(unsigned char secret_key[32], const unsigned char server_pub_key[32], unsigned char share_key[32]);
void hdkf_sha1_generate_verfiky(const unsigned char share_key[32], unsigned char verify_key[32]);

int chacha20Poly1305_decode_signature(unsigned char verify_key[32], const unsigned char signature[80], unsigned char out_sig[64]);
int ed25519_verify_signature(const unsigned char our_pk[32], const unsigned char srv_pk[32], const unsigned char srvLTPK[32], const unsigned char signature[64]);
void ed25519_generate_signature(const unsigned char our_pk[32], const unsigned char srv_pk[32], const unsigned char devLTPK[32], const unsigned char devLTSK[32], unsigned char signature[64]);

int chacha20Poly1305_encode_signature(unsigned char verify_key[32], const unsigned char signature[64], unsigned char out_sig[80]);
int chacha20Poly1305_encode_did(unsigned char verify_key[32], const unsigned char *did, int len, unsigned char *out_did);
int chacha20Poly1305_encode_devtype(unsigned char verify_key[32], const unsigned char *devtype, int len, unsigned char *out_devtype);

void hdkf_sha1_generate_encrypt_key(const unsigned char share_key[32], unsigned char srv_to_dev[32], unsigned char dev_to_srv[32]);

#endif
