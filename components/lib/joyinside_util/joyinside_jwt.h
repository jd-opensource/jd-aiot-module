/*
 * joyinside_jwt.h — HS256 JWT signed with the device_token.
 */

#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A generated JWT never exceeds this; callers size their buffer with it. */
#define JOYINSIDE_JWT_BUFFER_SIZE   256

/**
 * @brief  Compute an HS256 JWT for (did, device_token).
 *
 * @param[in]   did            Device id (JWT payload "did")
 * @param[in]   device_token   HMAC-SHA256 key (hex md5(accessKey) from xiot)
 * @param[out]  jwt_out        Destination buffer
 * @param[in]   jwt_out_cap    Capacity of jwt_out (>= JOYINSIDE_JWT_BUFFER_SIZE)
 *
 * @return 0 on success; negative on bad-arg / OOM / signing / truncation
 */
int joyinside_jwt_hs256(const char *did, const char *device_token,
                        char *jwt_out, size_t jwt_out_cap);

#ifdef __cplusplus
}
#endif
