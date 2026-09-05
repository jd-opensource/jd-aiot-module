#ifndef __XCP_DEMO_H__
#define __XCP_DEMO_H__

/* Demo configuration: device identity, device credentials (fixed certificate
 * or certificate request flow) and access point addresses.
 *
 * XCP_CONNECT_MODE comes from xcp_client.h and selects the mode-dependent
 * macros below; include order is handled here on purpose. */
#include "xcp_client.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ----------------------------- Device identity ---------------------------- */

#define DEV_DID                             "00@115mu"

#define DEV_PRODUCT_ID                      14776108

#define DEV_TYPE                            "urn:jd-spec:device:speaker:0000a015:jd:modeltest:1"

/* Device thing-model feature version, matches the trailing version of the cloud URN */
#define DEV_FEATURE_VERSION                 1

/* --------------------- Certificate request (CRT mode) -------------------- */

/* Device certificate request token (issued by factory test / provisioning flow; demo value here) */
#define DEV_CERT_TOKEN                      "00000000000000000000000000000000"

/* Certificate request address (full https URL), test environment */
#define TEST_CERT_REQUEST_URL               "https://beta-api.m.jd.com/api?functionId=V1_xiot_getCert&appid=jdsmart-device-iot"

/* Certificate request address (full https URL), production */
#define CERT_REQUEST_URL                    "https://api.m.jd.com/api?functionId=V1_xiot_getCert&appid=jdsmart-device-iot"

/* -------------------------- Fixed device certificate ----------------------- */

/* Use the provisioned device certificate embedded below instead of requesting
 * one from the certificate gateway; the HTTP request stage is skipped entirely
 * and the client connects with DEV_DID plus the embedded cert/key.
 * Certificate mode only. */
#ifndef XCP_DEMO_USE_FIXED_CERT
#define XCP_DEMO_USE_FIXED_CERT          1
#endif

#if (XCP_CONNECT_MODE == XCP_TLS_CRT_MODE) && XCP_DEMO_USE_FIXED_CERT

/* Device certificate in PEM format, bound to DEV_DID */
#define DEMO_FIXED_DEV_CERT_PEM                                              \
    "-----BEGIN CERTIFICATE-----\n"                                          \
    "MIIBWzCCAQECBADlcfQwCgYIKoZIzj0EAwIwODELMAkGA1UEBhMCQ04xFjAUBgNV\n"     \
    "BAoMDUpEIFhJT1QgQ2xvdWQxETAPBgNVBAMMCCouamQuY29tMCAXDTI2MDkwNTA2\n"     \
    "MjE1MFoYDzIwNzYwODIzMDYyMTUwWjA2MQswCQYDVQQGEwJDTjEUMBIGA1UECgwL\n"     \
    "SkQgREVWSUNFXzExETAPBgNVBAMMCDAwQDExNW11MFkwEwYHKoZIzj0CAQYIKoZI\n"     \
    "zj0DAQcDQgAEEUcJ/9RVVpD10bgYckaO9lJf+wtaGvn5e8sWgQ204dMSzw/YzLyT\n"     \
    "anHETQXzHkNA9Mmqqf9mBPP1t4IfMr+gbDAKBggqhkjOPQQDAgNIADBFAiBuVxsm\n"     \
    "cq+boQE7QPcMTbho60wJoGE8fTHwaURYIi+ZHAIhAIqEA+DZQe5DciyXoQQQBZmc\n"     \
    "H4j6rVHE9wJEH8PAaTVD\n"                                                 \
    "-----END CERTIFICATE-----\n"

/* Matching EC private key in PEM format */
#define DEMO_FIXED_DEV_KEY_PEM                                               \
    "-----BEGIN EC PRIVATE KEY-----\n"                                       \
    "MHcCAQEEIAkASGqFrkV415I2GF0VzvjzIGthr8OSRWjv+1wBZL6BoAoGCCqGSM49\n"     \
    "AwEHoUQDQgAEEUcJ/9RVVpD10bgYckaO9lJf+wtaGvn5e8sWgQ204dMSzw/YzLyT\n"     \
    "anHETQXzHkNA9Mmqqf9mBPP1t4IfMr+gbA==\n"                                 \
    "-----END EC PRIVATE KEY-----\n"

#endif /* CRT mode && fixed certificate */

/* ------------------------------ Access point ------------------------------ */

#if (XCP_CONNECT_MODE == XCP_KEY_PAIR_MODE)
#define TEST_SERVER_URL                     "test-keypair-xiot-device-accesspoint.jd.com:2000"
#elif (XCP_CONNECT_MODE == XCP_TLS_PSK_MODE)
#define TEST_SERVER_URL                     "124.71.33.163:32520/endpoint"
#elif (XCP_CONNECT_MODE == XCP_TLS_CRT_MODE)
/* Certificate mode: the did arrives with the certificate, so the access point
 * URL is built at runtime with the following format */
#define TEST_SERVER_URL_HOST                "test-cert-xiot-device-accesspoint.jd.com:2000"
#define TEST_SERVER_URL                     TEST_SERVER_URL_HOST "/" DEV_DID "/" DEV_TYPE
#define TEST_CERT_SERVER_URL_FMT            TEST_SERVER_URL_HOST "/%s/%d/%d"
#endif

/* Production access point (certificate mode), URL built at runtime with
 * did / product id / feature version */
#define SERVER_URL                          "cert-xiot-device-accesspoint.jd.com:2000"
#define CERT_SERVER_URL_FMT                 SERVER_URL "/%s/%d/%d"

/* URL concatenation buffer length */
#define DEMO_URL_MAX_LEN                    512

#ifdef __cplusplus
}
#endif

#endif
