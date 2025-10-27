#ifndef __XCP_CLIENT_H__
#define __XCP_CLIENT_H__

#include "xiot_protocol.h"

#define	XCP_KEY_PAIR_MODE			(0)
#define	XCP_TLS_PSK_MODE			(1)
#define	XCP_TLS_CRT_MODE			(2)
#define	XCP_CONNECT_MODE			XCP_TLS_CRT_MODE

#define DEV_PRODUCT_ID      			4895308

#define DEV_TYPE    					"urn:jd-spec:device:air-conditioner:00000005:jd:mhbkwy0521013515cw:1"

//device public key
#define DEVICELTPK  					"fcJyEayYX489d15jCjPwi3394iiP3YivjCyrJQ5e9MA="

//device private key
#define DEVICELTSK  					"gGxnk89EcpPVS3/ebclVlnUhisCySL9vznkjxll05VU="

//server public key
#define SERVERLTPK  					"/8meBcfecxNl7pMIO0Zxbhx70A4DSGio7C2H7VzZLB8="

#if(XCP_CONNECT_MODE == XCP_KEY_PAIR_MODE)
#define TEST_SERVER_URL             	"test-keypair-xiot-device-accesspoint.jd.com:2000"
#elif(XCP_CONNECT_MODE == XCP_TLS_PSK_MODE)
#define TEST_SERVER_URL             	"124.71.33.163:32520/endpoint"
#elif(XCP_CONNECT_MODE == XCP_TLS_CRT_MODE)
#define TEST_SERVER_URL_HOST            "test-cert-xiot-device-accesspoint.jd.com:2000"
#define TEST_SERVER_URL					TEST_SERVER_URL_HOST "/" DEV_DID "/" DEV_TYPE
#endif

#define SERVER_URL              		"cert-xiot-device-accesspoint.jd.com:2000"

#if(XCP_CONNECT_MODE == XCP_TLS_CRT_MODE)

#define XCP_CA_CRT_PEM                                                 \
    "-----BEGIN CERTIFICATE-----\n"                                      \
    "MIIBiDCCAS+gAwIBAgIBATAKBggqhkjOPQQDAjAkMQswCQYDVQQGEwJDTjEVMBMG\n" \
    "A1UECgwMSkQgWElPVCBST09UMCAXDTI1MDkwOTA3MDE0M1oYDzMwMjUwMTEwMDcw\n" \
    "MTQzWjAkMQswCQYDVQQGEwJDTjEVMBMGA1UECgwMSkQgWElPVCBST09UMFkwEwYH\n" \
    "KoZIzj0CAQYIKoZIzj0DAQcDQgAEr0NsWK2KMG9Qy1VacR0nkmZrDslVxCdaWSbo\n" \
    "e/fZAJH4T3kjlxEnthMZxb7zkS8eVIPboWggxOyY8aoJ8Wh+2qNQME4wHQYDVR0O\n" \
    "BBYEFDZSeSlhAyvS6y9GHB+UYLUYs/y7MB8GA1UdIwQYMBaAFDZSeSlhAyvS6y9G\n" \
    "HB+UYLUYs/y7MAwGA1UdEwQFMAMBAf8wCgYIKoZIzj0EAwIDRwAwRAIgNlPIWQSm\n" \
    "ZNSlrx1NOivE0M7bsuk5Xi9h/lI4lZDYUI8CIAOzIiNc6t6zkcpHay1RrHnE4/Q3\n" \
    "bRVmAkynOYBRnsjH\n" \
    "-----END CERTIFICATE-----\n"

#endif

void *xcp_client_new(const char *did, const char *dev_type, const char *dev_crt, const char *dev_key);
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
