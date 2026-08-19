#ifndef __XCP_CERT_REQUEST_H__
#define __XCP_CERT_REQUEST_H__

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XCP_CERT_DID_MAX_LEN            64
#define XCP_CERT_PEM_MAX_LEN            2048

#define XCP_CERT_OK                     0
#define XCP_CERT_ERR                    -1

/**
 * @brief  Device certificate information
 */
typedef struct {
    char did[XCP_CERT_DID_MAX_LEN];           /*!< Device identifier */
    char cert[XCP_CERT_PEM_MAX_LEN];          /*!< Device certificate in PEM format */
    char private_key[XCP_CERT_PEM_MAX_LEN];   /*!< Device private key in PEM format */
} xcp_cert_info_t;

/**
 * @brief  Request the device certificate with a cert token
 *
 * @param[in]  cert_token  Device certificate token
 * @param[in]  url         Certificate request address (full https URL)
 * @param[out] info        Certificate information output structure
 *
 * @return
 *       - XCP_CERT_OK  On success
 *       - XCP_CERT_ERR On failure
 */
int xcp_cert_request_dev_cert(const char *cert_token, const char *url, xcp_cert_info_t *info);

/**
 * @brief  Dump certificate information (via hal_log_debug)
 *
 * @param[in]  info  Certificate information structure
 */
void xcp_cert_request_info_dump(const xcp_cert_info_t *info);

#ifdef __cplusplus
}
#endif

#endif