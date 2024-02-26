#ifndef __XCP_CLIENT_H__
#define __XCP_CLIENT_H__

#include "xiot_protocol.h"

#define	XCP_KEY_PAIR_MODE			(0)
#define	XCP_TLS_PSK_MODE			(1)
#define	XCP_TLS_CRT_MODE			(2)
#define	XCP_CONNECT_MODE			XCP_TLS_CRT_MODE

#define DEV_DID							"QCACzPZR"

#define DEV_PRODUCT_ID      			14776028

#define DEV_TYPE    					"urn:aciga-spec:device:lock:00000321:aciga:ldnmmfbwd03:1"

//device public key
#define DEVICELTPK  					"fcJyEayYX489d15jCjPwi3394iiP3YivjCyrJQ5e9MA="

//device private key
#define DEVICELTSK  					"gGxnk89EcpPVS3/ebclVlnUhisCySL9vznkjxll05VU="

//server public key
#define SERVERLTPK  					"/8meBcfecxNl7pMIO0Zxbhx70A4DSGio7C2H7VzZLB8="

#if(XCP_CONNECT_MODE == XCP_KEY_PAIR_MODE)
#define TEST_SERVER_URL             	"test-xiot-device.aciga.com.cn:30112/endpoint"
#elif(XCP_CONNECT_MODE == XCP_TLS_PSK_MODE)
#define TEST_SERVER_URL             	"124.71.33.163:32520/endpoint"
#elif(XCP_CONNECT_MODE == XCP_TLS_CRT_MODE)
#define TEST_SERVER_URL_HOST            "test-xiot-device-cert.lingdong.cn:30868"
#define TEST_SERVER_URL					TEST_SERVER_URL_HOST "/" DEV_DID "/" DEV_TYPE
#endif

#define SERVER_URL              		"xiot-device.aciga.com.cn:80/endpoint"
#define FORMAL_ENV              		"aiot.aciga.com.cn"

#if(XCP_CONNECT_MODE == XCP_TLS_CRT_MODE)
#define XCP_CA_CRT_PEM                                                 \
    "-----BEGIN CERTIFICATE-----\r\n"                                      \
    "MIIBkTCCATegAwIBAgIBADAKBggqhkjOPQQDAjAoMQswCQYDVQQGEwJDTjEZMBcG\r\n" \
    "A1UECgwQTElOS0RPUkEgUm9vdCBDQTAgFw0yNDAxMDYwNjA3NDVaGA8yMDczMTIy\r\n" \
    "NDA2MDc0NVowKDELMAkGA1UEBhMCQ04xGTAXBgNVBAoMEExJTktET1JBIFJvb3Qg\r\n" \
    "Q0EwWTATBgcqhkjOPQIBBggqhkjOPQMBBwNCAASsYxu/F6byA8HyFQa/opoV3xAd\r\n" \
    "+aIDahcctY4GCltQM/d1JdBhn4z1sB+NWbtvOuniL8oidFg9EkJSrVmvOI09o1Aw\r\n" \
    "TjAdBgNVHQ4EFgQU78p4RDRW0VucAg4D2zAuaHjRMrswHwYDVR0jBBgwFoAU78p4\r\n" \
    "RDRW0VucAg4D2zAuaHjRMrswDAYDVR0TBAUwAwEB/zAKBggqhkjOPQQDAgNIADBF\r\n" \
    "AiBRS5Rg02WzC6Wl+rekkrPbKboM1/dHw8H54jrYxqFJmQIhAMvUdJDN/4D2kzCA\r\n" \
    "KJP6mGIp9ezeAVLkrzHdx8VjmUOs\r\n" \
    "-----END CERTIFICATE-----\r\n"

#define XCP_DEV_CRT_PEM                                                 \
    "-----BEGIN CERTIFICATE-----\r\n"                                      \
    "MIIBbDCCARICAgVUMAoGCCqGSM49BAMCMEkxCzAJBgNVBAYTAkNOMRkwFwYDVQQK\r\n" \
    "DBBMSU5LRE9SQSBEZWJ1Z18xMQswCQYDVQQLDAJBQjESMBAGA1UEAwwJbG9jYWxo\r\n" \
    "b3N0MCAXDTI0MDExMjAzMjAwNFoYDzIwNzMxMjMwMDMyMDA0WjA4MQswCQYDVQQG\r\n" \
    "EwJDTjEYMBYGA1UECgwPTElOS0RPUkEgRGV2aWNlMQ8wDQYDVQQLDAZBQjEzNjQw\r\n" \
    "WTATBgcqhkjOPQIBBggqhkjOPQMBBwNCAARcDa29mOEE56pMvq1KHYZ0ZO85NpXl\r\n" \
    "+BTytDQxleCeG3lLiOwlJ9zLK3/AVF39vQilvFHXTANI2LvYLMnaBcZ9MAoGCCqG\r\n" \
    "SM49BAMCA0gAMEUCICaoXei6Yc362tBWDOC3aC8a7bMk8YwxkTZYpoBkB41SAiEA\r\n" \
    "wHZNIKtg/vpC5EssiNO8v3Rx25aE1J34Dr+1ql82uzg=\r\n" \
    "-----END CERTIFICATE-----\r\n"

#define XCP_PRIV_KEY_PEM                                                 \
    "-----BEGIN EC PRIVATE KEY-----\r\n"                                      \
    "MHcCAQEEIOMw1H4ynevCvi6OksWHFvDrYuyHcjo3vViIzQKoRVUToAoGCCqGSM49\r\n" \
    "AwEHoUQDQgAEXA2tvZjhBOeqTL6tSh2GdGTvOTaV5fgU8rQ0MZXgnht5S4jsJSfc\r\n" \
    "yyt/wFRd/b0IpbxR10wDSNi72CzJ2gXGfQ==\r\n" \
    "-----END EC PRIVATE KEY-----\r\n"
#endif

void *xcp_client_new(const char *did, const char *dev_type);
void xcp_client_delete(void *ctx);

void xcp_client_set_url(void *ctx, const char *url, int opt_port);

int xcp_client_start(void *ctx);
void xcp_client_stop(void *ctx);

int xcp_client_get_packet_id(void *ctx, char id[21]);
int xcp_client_send_raw(void *ctx, const unsigned char *data, int len);
int xcp_client_send(void *ctx, cJSON *data);

typedef void (*xcp_msg_cb_t)(void *param, xiot_cloud_msg_t *msg);
typedef void (*xcp_connect_evt_cb_t)(void *param, int is_connect);
void xcp_client_register_notify(void *ctx, xcp_msg_cb_t msg_cb, xcp_connect_evt_cb_t connect_cb, void *param);

int xcp_client_is_connected(void *ctx);

void xcp_client_generate_accesskey(char *original, char *accesskey);

#endif
