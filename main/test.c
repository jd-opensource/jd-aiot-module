
#include <string.h>
#include "joyinside_kv.h"
#include "dev_info.h"


#define DEV_PID 4895308

#define TEST_DEV_DID            "00@10wEj"

#define TEST_XCP_DEV_CRT_PEM                                                  \
    "-----BEGIN CERTIFICATE-----\n"                                      \
    "MIIBWzCCAQECBADk4okwCgYIKoZIzj0EAwIwODELMAkGA1UEBhMCQ04xFjAUBgNV\n" \
    "BAoMDUpEIFhJT1QgQ2xvdWQxETAPBgNVBAMMCCouamQuY29tMCAXDTI1MTIxNjA3\n" \
    "MTgyMVoYDzIwNzUxMjA0MDcxODIxWjA2MQswCQYDVQQGEwJDTjEUMBIGA1UECgwL\n" \
    "SkQgREVWSUNFXzExETAPBgNVBAMMCDAwQDEwd0VqMFkwEwYHKoZIzj0CAQYIKoZI\n" \
    "zj0DAQcDQgAEieTADcgsXRh2GfyWbYkeWxatxy9+glfbn8aRgfe+EIE73KyGQbz3\n" \
    "ewoQGdW+fu7Hn3TR1Ajyfpr30UynT3/MvzAKBggqhkjOPQQDAgNIADBFAiEAvA3S\n" \
    "PNHsgO7e3WRtun0GumbDfu2TezOvTPD7vBZ0HvYCIA00I6pYgswwyqwqMjsSINnm\n" \
    "zrdSrDxFCP2AgS0G4zKm\n" \
    "-----END CERTIFICATE-----"


#define TEST_XCP_PRIV_KEY_PEM                                                 \
    "-----BEGIN EC PRIVATE KEY-----\n"                                    \
    "MHcCAQEEIMpUpqMAf3CBQJbskDzsM9qoT8yhGuAPMHrhuEj0YGphoAoGCCqGSM49\n"  \
    "AwEHoUQDQgAEieTADcgsXRh2GfyWbYkeWxatxy9+glfbn8aRgfe+EIE73KyGQbz3\n"  \
    "ewoQGdW+fu7Hn3TR1Ajyfpr30UynT3/Mvw==\n"      \
    "-----END EC PRIVATE KEY-----"



#define ACCESSPOINT_URL "test-cert-xiot-device-accesspoint.jd.com:2000/00@10wEj/urn:jd-spec:device:air-conditioner:00000005:jd:mhbkwy0521013515cw:1"
#define PUBLIC_CONFIG_URL "https://api.m.jd.com/api?functionId=V1_xiot_getPublicConfig&appid=jdsmart-device-iot"

#define ACCESSKEY_ID "9bd7f169bb504ceab47abcbd"
#define ACCESSKEY_SECRET "b180714bfac149c699ca8a3bc1d7324a"
#define APPID "10436"

void set_test_info()
{
    //return

    int pid = DEV_PID;
    set_info_by_key(JOYINSIDE_KV_DEV_PID, (char *)&pid, sizeof(pid));

    set_info_by_key(JOYINSIDE_KV_JOYINSIDE_APPID, APPID, strlen(APPID));
    set_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_ID, ACCESSKEY_ID, strlen(ACCESSKEY_ID));
    set_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_SECERT, ACCESSKEY_SECRET, strlen(ACCESSKEY_SECRET));

    //if test config retur here
    //return;
    
    set_info_by_key(JOYINSIDE_KV_SSID, "xing", strlen("xing"));
    set_info_by_key(JOYINSIDE_KV_PSK, "zhaoxing123", strlen("zhaoxing123"));
    set_info_by_key(JOYINSIDE_KV_DEV_DID, TEST_DEV_DID, strlen(TEST_DEV_DID));
    set_info_by_key(JOYINSIDE_KV_DEV_CERT, TEST_XCP_DEV_CRT_PEM, strlen(TEST_XCP_DEV_CRT_PEM));
    set_info_by_key(JOYINSIDE_KV_DEV_PRIVATE_KEY, TEST_XCP_PRIV_KEY_PEM, strlen(TEST_XCP_PRIV_KEY_PEM));
    set_info_by_key(JOYINSIDE_KV_ACCESS_POINT_URL, ACCESSPOINT_URL, strlen(ACCESSPOINT_URL)); 
    set_info_by_key(JOYINSIDE_KV_CONFIG_REQUEST_URL, PUBLIC_CONFIG_URL, strlen(PUBLIC_CONFIG_URL));
}