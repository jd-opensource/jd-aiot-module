#ifndef __XCP_DEMO_H__
#define __XCP_DEMO_H__

#ifdef __cplusplus
extern "C" {
#endif

#define DEV_DID                             "00@10wBV"

#define DEV_PRODUCT_ID                      14776067

#define DEV_TYPE                            "urn:jd-spec:device:speaker:0000a015:jd:jdzhj01jg:1"

/* Device thing-model feature version, matches the trailing version of the cloud URN */
#define DEV_FEATURE_VERSION                 1

/* Device certificate request token (issued by factory test / provisioning flow; demo value here) */
#define DEV_CERT_TOKEN                      "00000000000000000000000000000000"

/* Device certificate request address (full https URL, default address) */
#define TEST_CERT_REQUEST_URL               "https://beta-api.m.jd.com/api?functionId=V1_xiot_getCert&appid=jdsmart-device-iot"
#define CERT_REQUEST_URL                    "https://api.m.jd.com/api?functionId=V1_xiot_getCert&appid=jdsmart-device-iot"

#if (XCP_CONNECT_MODE == XCP_KEY_PAIR_MODE)
#define TEST_SERVER_URL                     "test-keypair-xiot-device-accesspoint.jd.com:2000"
#elif (XCP_CONNECT_MODE == XCP_TLS_PSK_MODE)
#define TEST_SERVER_URL                     "124.71.33.163:32520/endpoint"
#elif (XCP_CONNECT_MODE == XCP_TLS_CRT_MODE)
#define TEST_SERVER_URL_HOST                "test-cert-xiot-device-accesspoint.jd.com:2000"
#define TEST_SERVER_URL                     TEST_SERVER_URL_HOST "/" DEV_DID "/" DEV_TYPE
/* Certificate mode: did is returned in the certificate response; the access point URL is built at
 * runtime with the following format */
#define TEST_CERT_SERVER_URL_FMT            TEST_SERVER_URL_HOST "/%s/%d/%d"
#endif

#define SERVER_URL                          "cert-xiot-device-accesspoint.jd.com:2000"

/* URL concatenation buffer length */
#define DEMO_URL_MAX_LEN                    512

#ifdef __cplusplus
}
#endif


#endif