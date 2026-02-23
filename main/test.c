
#include <string.h>
#include <stdio.h>
#include <string.h>

#include "joyinside_kv.h"
#include "dev_info.h"
#include "joyinside_err.h"
#include "joyinside_log.h"

#include "version.h"

#define DEV_PID 14776069

#define TEST_DEV_TYPE           "urn:jd-spec:device:air-conditioner:00000005:jd:mhbkwy0521013515cw:1"

#define TEST_DEV_DID            "00@10wFJ"

#define TEST_XCP_DEV_CRT_PEM                                                  \
    "-----BEGIN CERTIFICATE-----\nMIIBWzCCAQECBADk4q0wCgYIKoZIzj0EAwIwODELMAkGA1UEBhMCQ04xFjAUBgNV\nBAoMDUpEIFhJT1QgQ2xvdWQxETAPBgNVBAMMCCouamQuY29tMCAXDTI1MTIyNTAz\nMjkwMFoYDzIwNzUxMjEzMDMyOTAwWjA2MQswCQYDVQQGEwJDTjEUMBIGA1UECgwL\nSkQgREVWSUNFXzExETAPBgNVBAMMCDAwQDEwd0ZKMFkwEwYHKoZIzj0CAQYIKoZI\nzj0DAQcDQgAE3WPO3E3M5cEBD4VYSyOQFOTDmyG6M5j1fccVmuOBMiLd73pWtOJk\n1UsjX+JiGGxlXijhZzfV13VYZlprJS55WzAKBggqhkjOPQQDAgNIADBFAiBDudiG\nz/J2vV6EUda/JohkOtj9DIcoabLpR+AIOI/A7gIhANExdNRWSW0/NZg98uaO2fBg\n59+Cllzn9hJC8/7T0yBN\n-----END CERTIFICATE-----"

#define TEST_XCP_PRIV_KEY_PEM                                                  \
    "-----BEGIN EC PRIVATE KEY-----\nMHcCAQEEIKrZlo9wEdb11jBWohSI0Zw42HPhq5d2XMjo+jpE33VnoAoGCCqGSM49\nAwEHoUQDQgAE3WPO3E3M5cEBD4VYSyOQFOTDmyG6M5j1fccVmuOBMiLd73pWtOJk\n1UsjX+JiGGxlXijhZzfV13VYZlprJS55Ww==\n-----END EC PRIVATE KEY-----"


#define ACCESSPOINT_URL "test-cert-xiot-device-accesspoint.jd.com:2000/00@10wEj/urn:jd-spec:device:light:00000012:jd:qil-led_ai:1"
#define PUBLIC_CONFIG_URL "https://api.m.jd.com/api?functionId=V1_xiot_getPublicConfig&appid=jdsmart-device-iot"

#if 0

//预发环境使用
#define ACCESSKEY_ID "9bd7f169bb504ceab47abcbd"
#define ACCESSKEY_SECRET "b180714bfac149c699ca8a3bc1d7324a"
#define APPID "10068"
#define VENDORID "100042"

//joyinside-demo使用
#define ACCESSKEY_ID "76d5a7a1cdee49a3b15c5ff5"
#define ACCESSKEY_SECRET "7925fb533c0f4c9982d0c88b72456fd3"
#define APPID "10285"
#define VENDORID "200073"

#endif


#if 1
//惠普AI灯使用
#define ACCESSKEY_ID "2d8289bfd8e54d1b8c1a6476"
#define ACCESSKEY_SECRET "114a5fb76d734be6a549bc2462677310"
#define APPID "10593"
#define VENDORID "100259"
#else
#define BOTID "3bf93fd96b804bb280976e6192697bee"
#define APPID "10376"
#define ACCESSKEY_ID "2e5946f5ff694e838270da7c"
#define ACCESSKEY_SECRET "f5f7776f4d2b4e329342ee85f3605cac"
#endif

//no use
#if 0
#define VENDORID "100259"
app ID：10593
AK：2d8289bfd8e54d1b8c1a6476
SK：114a5fb76d734be6a549bc2462677310
vendor ID：100259
#endif

void set_test_info()
{
#if 0
    set_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_ID, ACCESSKEY_ID, strlen(ACCESSKEY_ID));
    set_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_SECERT, ACCESSKEY_SECRET, strlen(ACCESSKEY_SECRET));
    set_info_by_key(JOYINSIDE_KV_JOYINSIDE_APPID, APPID, strlen(APPID));
    set_info_by_key(JOYINSIDE_KV_JOYINSIDE_BOTID, BOTID, strlen(BOTID));
#endif
#if 0
    return;
    joyinside_log_info(">>>>>>>>>>Set the test info.");

    int pid = DEV_PID;
    if (set_info_by_key(JOYINSIDE_KV_DEV_PID, (char *)&pid, sizeof(pid)) != JOYINSIDE_OK) {
        joyinside_log_err("Test set the pid error.");
    }
    uint8_t model_version = 1;
    if (set_info_by_key(JOYINSIDE_KV_DEV_FEATURE_VERSION, (char *)&model_version, sizeof(model_version)) != JOYINSIDE_OK) {
        joyinside_log_err("Test set the pid error.");
    }

    if (set_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_ID, ACCESSKEY_ID, strlen(ACCESSKEY_ID)) != JOYINSIDE_OK) {
        joyinside_log_err("Test set the accesskey_id error.");
    }
    if (set_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_SECERT, ACCESSKEY_SECRET, strlen(ACCESSKEY_SECRET)) != JOYINSIDE_OK) {
        joyinside_log_err("Test set the accesskey_secert error.");
    }

    if (set_info_by_key(JOYINSIDE_KV_JOYINSIDE_VENDORID, VENDORID, strlen(VENDORID)) != JOYINSIDE_OK) {
        joyinside_log_err("Test set the vendor id error.");
    }

    if (set_info_by_key(JOYINSIDE_KV_JOYINSIDE_APPID, APPID, strlen(APPID)) != JOYINSIDE_OK) {
        joyinside_log_err("Test set the vendor id error.");
    }

    //joyinside_kv_del(JOYINSIDE_KV_JOYINSIDE_BOTID);
    //if test config return here
    return;
    
    set_info_by_key(JOYINSIDE_KV_SSID, "xing", strlen("xing"));
    set_info_by_key(JOYINSIDE_KV_PSK, "zhaoxing123", strlen("zhaoxing123"));
    set_info_by_key(JOYINSIDE_KV_DEV_DID, TEST_DEV_DID, strlen(TEST_DEV_DID));
    set_info_by_key(JOYINSIDE_KV_DEV_CERT, TEST_XCP_DEV_CRT_PEM, strlen(TEST_XCP_DEV_CRT_PEM));
    set_info_by_key(JOYINSIDE_KV_DEV_PRIVATE_KEY, TEST_XCP_PRIV_KEY_PEM, strlen(TEST_XCP_PRIV_KEY_PEM));
    set_info_by_key(JOYINSIDE_KV_ACCESS_POINT_URL, ACCESSPOINT_URL, strlen(ACCESSPOINT_URL)); 
#endif

    return;
}