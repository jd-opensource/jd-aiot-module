/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef __JOYINSIDE_ERR_H
#define __JOYINSIDE_ERR_H

typedef enum {
 	JOYINSIDE_ERR_FAIL =       -1,      /*!< Generic esp_err_t code indicating failure */
	JOYINSIDE_OK = 0,
	JOYINSIDE_ERR_OK = JOYINSIDE_OK,

	JOYINSIDE_ERR_NO_MEM = 				0x101,   /*!< Out of memory */
 	JOYINSIDE_ERR_INVALID_ARG  =       	0x102,   /*!< Invalid argument */
 	JOYINSIDE_ERR_INVALID_STATE =      	0x103,   /*!< Invalid state */
 	JOYINSIDE_ERR_INVALID_SIZE =       	0x104,   /*!< Invalid size */
 	JOYINSIDE_ERR_NOT_FOUND =          	0x105,   /*!< Requested resource not found */
 	JOYINSIDE_ERR_NOT_SUPPORTED =      	0x106,  /*!< Operation or feature not supported */
 	JOYINSIDE_ERR_TIMEOUT  =           	0x107,   /*!< Operation timed out */
 	JOYINSIDE_ERR_INVALID_RESPONSE = 	0x108,   /*!< Received response was invalid */
 	JOYINSIDE_ERR_INVALID_CRC  =       	0x109,   /*!< CRC or checksum was invalid */
 	JOYINSIDE_ERR_INVALID_VERSION =    	0x10A,  /*!< Version was invalid */
 	JOYINSIDE_ERR_INVALID_MAC =        	0x10B,  /*!< MAC address was invalid */
 	JOYINSIDE_ERR_NOT_FINISHED =       	0x10C,   /*!< Operation has not fully completed */
 	JOYINSIDE_ERR_NOT_ALLOWED  =       	0x10D,   /*!< Operation is not allowed */
	JOYINSIDE_ERR_BUSY	=				0x10E,
	JOYINSIDE_ERR_NOT_INIT = 			0x10F,
	JOYINSIDE_ERR_BUFFER_TOO_SMALL = 	0x110,
	JOYINSIDE_ERR_STORAGE  = 			0x111,

	
 	JOYINSIDE_ERR_WIFI_BASE  =         0x3000,  /*!< Starting number of WiFi error codes */
 	JOYINSIDE_ERR_MESH_BASE  =         0x4000,  /*!< Starting number of MESH error codes */
 	JOYINSIDE_ERR_FLASH_BASE  =        0x6000,  /*!< Starting number of flash error codes */
 	JOYINSIDE_ERR_HW_CRYPTO_BASE  =    0xc000,  /*!< Starting number of HW cryptography module error codes */
 	JOYINSIDE_ERR_MEMPROT_BASE  =      0xd000,  /*!< Starting number of Memory Protection API error codes */
}joyinside_err_t;

#endif
