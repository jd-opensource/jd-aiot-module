/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef __JOYINSIDE_COMMON_H__
#define __JOYINSIDE_COMMON_H__


#define READ_U16_BE(p) \
        ((uint16_t)((p)[0] << 8 | (p)[1]))
#define READ_U32_BE(p) \
        ((uint32_t)((p)[0] << 24 | \
                    (p)[1] << 16 | \
                    (p)[2] << 8 | \
                    (p)[3]))
#define READ_I16_BE(p) ((int16_t)READ_U16_BE(p))
#define READ_I32_BE(p) ((int32_t)READ_U32_BE(p)) 



#define PAYLOAD_SET_UINT16(payload, offset, value) \
    do { \
        payload[offset++] = (uint8_t)((value >> 8) & 0xFF); \
        payload[offset++] = (uint8_t)(value & 0xFF); \
    } while(0);
#define PAYLOAD_SET_UINT32(payload, offset, value) \
    do { \
        payload[offset++] = (uint8_t)((value >> 24) & 0xFF); \
        payload[offset++] = (uint8_t)((value >> 16) & 0xFF); \
        payload[offset++] = (uint8_t)((value >> 8) & 0xFF); \
        payload[offset++] = (uint8_t)(value & 0xFF); \
    } while(0);

#define PAYLOAD_SET_I16(payload, offset, value) \
    do { \
        payload[offset++] = (int8_t)((value >> 8) & 0xFF); \
        payload[offset++] = (int8_t)(value & 0xFF); \
    } while(0);
#define PAYLOAD_SET_I32(payload, offset, value) \
    do { \
        payload[offset++] = (int8_t)((value >> 24) & 0xFF); \
        payload[offset++] = (int8_t)((value >> 16) & 0xFF); \
        payload[offset++] = (int8_t)((value >> 8) & 0xFF); \
        payload[offset++] = (int8_t)(value & 0xFF); \
    } while (0);

#define PAYLOAD_SET_FLOAT(payload, offset, value) \
    do { \
        union {         \
            float f;    \
            uint32_t u; \
        }_v;            \
        _v.f = value; \
        PAYLOAD_SET_UINT32(payload, offset, _v.u); \
    } while(0);

#define PAYLOAD_SET_DOUBLE(payload, offset, value) \
    do { \
        union {         \
            double d;   \
            uint64_t u; \
            uint8_t b[8]; \
        } _v;           \
        _v.d = value;   \
        joyinside_log_debug("..._v.d = %f, __v.u = %ld", _v.d, _v.u); \
        payload[offset++] = (_v.u >> (32+24)) &0xFF; \
        payload[offset++] = (_v.u >> (32+16)) &0xFF; \
        payload[offset++] = (_v.u >> (32+8)) &0xFF; \
        payload[offset++] = (_v.u >> (32+0)) &0xFF; \
        payload[offset++] = (_v.u >> (32-8)) &0xFF; \
        payload[offset++] = (_v.u >> (32-16)) &0xFF; \
        payload[offset++] = (_v.u >> (32-24)) &0xFF; \
        payload[offset++] = (_v.u >> (32-32)) &0xFF; \
    } while(0);

#endif