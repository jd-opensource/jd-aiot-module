/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef __TC_HKDF_SHA256_H__
#define __TC_HKDF_SHA256_H__

int custom_hkdf_sha256(const unsigned char *salt, unsigned int salt_len, 
				   const unsigned char *ikm, unsigned int ikm_len,
                   const unsigned char *info, unsigned int info_len,
                   unsigned char *okm, unsigned int okm_len);						  

#endif	/*__TC_HKDF_SHA256_H__*/
