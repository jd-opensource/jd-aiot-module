#ifndef __XCP_CLIENT_H__
#define __XCP_CLIENT_H__

#include "xiot_protocol.h"

#define	XCP_KEY_PAIR_MODE			(0)
#define	XCP_TLS_PSK_MODE			(1)
#define	XCP_TLS_CRT_MODE			(2)
#define	XCP_CONNECT_MODE			XCP_TLS_CRT_MODE

#define DEV_DID							"AB1361"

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
    "-----BEGIN CERTIFICATE-----\n"                                      \
    "MIIBhDCCASqgAwIBAgIUXpFAeQefDuY4FA47lroyc5YRuT4wCgYIKoZIzj0EAwIw\n" \
    "JzELMAkGA1UEBhMCQ04xGDAWBgNVBAoMD0pEIFhJT1QgUm9vdCBDQTAgFw0yNTA3\n" \
    "MTcxMTEyMzBaGA8yMDc1MDcwNTExMTIzMFowJzELMAkGA1UEBhMCQ04xGDAWBgNV\n" \
    "BAoMD0pEIFhJT1QgUm9vdCBDQTBZMBMGByqGSM49AgEGCCqGSM49AwEHA0IABL7r\n" \
    "0X+hDruTnHzJksW7VA49dZN/xf/9GhasJgKTnT7cCSXuqHx8b2FLMgC3C1JpLj8U\n" \
    "YKrKzbIhFyKcLEfzQU+jMjAwMA8GA1UdEwEB/wQFMAMBAf8wHQYDVR0OBBYEFPxS\n" \
    "a5Ml3DWST7Y5nWUb8ayxq2UgMAoGCCqGSM49BAMCA0gAMEUCIQDhYLUYxF0YqDqP\n" \
    "X/Iv+rMbelDUbNpgkmZQ6ugoW2cfBwIgN6ZY+kA7V2udBSL8zVd5uabUYekVNxph\n" \
    "7BXWZ/+TWAY=\n" \
    "-----END CERTIFICATE-----\n"

#define XCP_DEV_CRT_PEM                                                 \
    "-----BEGIN CERTIFICATE-----\n"                                      \
    "MIIB0TCCAXagAwIBAgIUaTG/NKB1wOqJweDyF8qvGqbrnW4wCgYIKoZIzj0EAwIw\n" \
    "RTELMAkGA1UEBhMCQ04xFTATBgNVBAoMDExJTksgRGVidWdfMTELMAkGA1UECwwC\n" \
    "QUIxEjAQBgNVBAMMCWxvY2FsaG9zdDAgFw0yNTA3MTcxMTE2NTdaGA8yMDc1MDcw\n" \
    "NTExMTY1N1owNzELMAkGA1UEBhMCQ04xFzAVBgNVBAoMDkpEIFhJT1QgRGV2aWNl\n" \
    "MQ8wDQYDVQQLDAZBQjEzNjEwWTATBgcqhkjOPQIBBggqhkjOPQMBBwNCAARRGf6Z\n" \
    "yTJqtjF/m5VsOOaq0jNKmwT1T7lbOgwv6loTvKfSDR3C87vzR57QRSLFn4Vk09A2\n" \
    "NQM84mQGQqMuVLTuo1AwTjAMBgNVHRMBAf8EAjAAMB0GA1UdDgQWBBT4YoLTXaR8\n" \
    "YcCX9R4Aut93GX6JATAfBgNVHSMEGDAWgBSUS+NFFisbGtVoCtikTY4FELq4WzAK\n" \
    "BggqhkjOPQQDAgNJADBGAiEA3b/0fNrF8LcyD7i9dYq6GJobQfA37oMUtCCNPaAz\n" \
    "xrcCIQDdmqcCLmTKWsbc0FK8sEoyVlPTz4bLyy0tkJ97xKaJ+w==\n" \
    "-----END CERTIFICATE-----\n"

#define XCP_FACTORY_CRT_PEM                                               \
    "-----BEGIN CERTIFICATE-----\n"                                      \
    "MIIBxDCCAWmgAwIBAgIUesgi2/RniMq+uzR9PheMfUAiQWgwCgYIKoZIzj0EAwIw\n" \
    "JzELMAkGA1UEBhMCQ04xGDAWBgNVBAoMD0pEIFhJT1QgUm9vdCBDQTAgFw0yNTA3\n" \
    "MTcxMTE0NDNaGA8yMDc1MDcwNTExMTQ0M1owRTELMAkGA1UEBhMCQ04xFTATBgNV\n" \
    "BAoMDExJTksgRGVidWdfMTELMAkGA1UECwwCQUIxEjAQBgNVBAMMCWxvY2FsaG9z\n" \
    "dDBZMBMGByqGSM49AgEGCCqGSM49AwEHA0IABJG2JzFU16WjgoP74NSRCuR632BS\n" \
    "B5pp5rXhnvwVRt2QXMbU2B08rsaNkTl/GjEv7Ab9j5gkZGDGdXGON8ykQsejUzBR\n" \
    "MA8GA1UdEwEB/wQFMAMBAf8wHQYDVR0OBBYEFJRL40UWKxsa1WgK2KRNjgUQurhb\n" \
    "MB8GA1UdIwQYMBaAFPxSa5Ml3DWST7Y5nWUb8ayxq2UgMAoGCCqGSM49BAMCA0kA\n" \
    "MEYCIQCZxwQmKxIjqIBaaSsWOHRquen37S+aHgtTgruqWUg1ZgIhAPFNVk0m1K1h\n" \
    "5Pa2Z6RbifiOYR+tV5Y9JgVVHkY+4RUv\n" \
    "-----END CERTIFICATE-----\n"
#define XCP_PRIV_KEY_PEM                                                 \
    "-----BEGIN EC PRIVATE KEY-----\n"                                      \
    "MHcCAQEEINlXMtx1LwTQVIXtxMaik/3lV1HfG6HaYlOvXSkKZHk5oAoGCCqGSM49\n" \
    "AwEHoUQDQgAEURn+mckyarYxf5uVbDjmqtIzSpsE9U+5WzoML+paE7yn0g0dwvO7\n" \
    "80ee0EUixZ+FZNPQNjUDPOJkBkKjLlS07g==\n" \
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
