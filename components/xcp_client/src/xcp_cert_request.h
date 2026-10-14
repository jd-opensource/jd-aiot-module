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
 * @brief  Persist a device certificate to non-volatile storage
 *
 *         A device provisions its certificate exactly once; the implementation
 *         decides where it is stored and which medium survives a factory reset
 *         versus a re-flash. It must persist the whole info atomically so that
 *         a later xcp_cert_load_fn_t call can recover it.
 *
 * @param[in]  info  Certificate to persist, valid only during the call
 *
 * @return
 *       - 0   On success
 *       - -1  On failure
 */
typedef int (*xcp_cert_save_fn_t)(const xcp_cert_info_t *info);

/**
 * @brief  Load a previously persisted device certificate
 *
 * @param[out] info  Output structure filled with the stored certificate
 *
 * @return
 *       - 0   On success, info has been filled
 *       - -1  If no certificate is stored or a read error occurred
 */
typedef int (*xcp_cert_load_fn_t)(xcp_cert_info_t *info);

/**
 * @brief  Bind the caller's certificate load function to the SDK
 *
 *         Registering a load function lets the caller recover an existing
 *         certificate through xcp_cert_load() and skip the request entirely.
 *
 * @param[in]  load_fn  Load implementation
 *
 * @return
 *       - 0   On success
 *       - -1  If load_fn is NULL
 */
int xcp_cert_store_register(xcp_cert_load_fn_t load_fn);

/**
 * @brief  Load a previously stored device certificate
 *
 *         Calls the registered load function. The caller uses the result to
 *         skip xcp_cert_request_dev_cert() when a certificate was already
 *         provisioned.
 *
 * @param[out] info  Output structure filled with the stored certificate
 *
 * @return
 *       - 0   On success
 *       - -1  If no load function is registered or it reports no certificate
 */
int xcp_cert_load(xcp_cert_info_t *info);

/**
 * @brief  Request the device certificate with a cert token
 *
 *         When save_fn is not NULL, a successfully fetched certificate is
 *         persisted through it before this function returns, so the caller
 *         does not need to re-request the certificate on a later restart.
 *         Persisting is best effort: a save failure is only logged, info
 *         still holds the fetched certificate and the function returns
 *         success, letting the caller store it itself.
 *
 * @param[in]  cert_token  Device certificate token
 * @param[in]  url         Certificate request address (full https URL)
 * @param[in]  save_fn     Persist implementation, NULL to skip persisting
 * @param[out] info        Certificate information output structure
 *
 * @return
 *       - XCP_CERT_OK  On success
 *       - XCP_CERT_ERR On failure
 */
int xcp_cert_request_dev_cert(const char *cert_token, const char *url,
                              xcp_cert_save_fn_t save_fn, xcp_cert_info_t *info);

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