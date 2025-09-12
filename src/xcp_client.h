#ifndef __XCP_CLIENT_H__
#define __XCP_CLIENT_H__

#include "xiot_protocol.h"

#define	XCP_KEY_PAIR_MODE			(0)
#define	XCP_TLS_PSK_MODE			(1)
#define	XCP_TLS_CRT_MODE			(2)
#define	XCP_CONNECT_MODE			XCP_TLS_CRT_MODE

#define DEV_DID							"AC1367"

#define DEV_PRODUCT_ID      			4895308

#define DEV_TYPE    					"urn:jd-spec:device:air-conditioner:00000005:jd:mhbkwy0521013515cw:1"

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

#define XCP_DEV_CRT_PEM                                                 \
    "-----BEGIN CERTIFICATE-----\n"                                      \
    "MIIBvjCCAWSgAwIBAgIUKX+b2zI81dcc0jdAyPO7NOM76/UwCgYIKoZIzj0EAwIw\n" \
    "ODELMAkGA1UEBhMCQ04xFjAUBgNVBAoMDUpEIFhJT1QgQ2xvdWQxETAPBgNVBAMM\n" \
    "CCouamQuY29tMCAXDTI1MDkwOTExNDcxOVoYDzIwNzUwODI4MTE0NzE5WjAyMQsw\n" \
    "CQYDVQQGEwJDTjESMBAGA1UECgwJSkQgRGV2aWNlMQ8wDQYDVQQLDAZBQzEzNjcw\n" \
    "WTATBgcqhkjOPQIBBggqhkjOPQMBBwNCAAR+tuCwuMxHlzlXyjGHtSdNmpNygdN/\n" \
    "XXn/Um2kkdrCDyEXt0BnDFrhr+r0oG4ANKFP0WVW+ZygzuYKxYfvB2Fwo1AwTjAM\n" \
    "BgNVHRMBAf8EAjAAMB0GA1UdDgQWBBSQSGkPUU5TJw9Kt7a9p/uaCwGekzAfBgNV\n" \
    "HSMEGDAWgBQeWz53tuviFUE6kIifVbJ/jzF5kjAKBggqhkjOPQQDAgNIADBFAiB7\n" \
    "8URuujob6p1ukUkhKX112jnBD7Xd2DijmD63sXvmygIhANgNN6zuD4VEBL7i7cE7\n" \
    "Z/o2bOZNl65MeKG3+b4p31HQ\n" \
    "-----END CERTIFICATE-----\n"

#define XCP_PRIV_KEY_PEM                                                 \
    "-----BEGIN EC PRIVATE KEY-----\n"                                      \
    "MHcCAQEEIIJeq3v9em06NbkE0kVBlWmYTU8L29s6dcG6HQLBCLKDoAoGCCqGSM49\n" \
    "AwEHoUQDQgAEfrbgsLjMR5c5V8oxh7UnTZqTcoHTf115/1JtpJHawg8hF7dAZwxa\n" \
    "4a/q9KBuADShT9FlVvmcoM7mCsWH7wdhcA==\n" \
    "-----END EC PRIVATE KEY-----\n"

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
