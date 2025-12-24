
#include "joyinside_kv.h"
#include "dev_info.h"


#define DEV_PID 4895308
#define DEV_DID "12345678"
#define DEV_CERT "CERT"
#define DEV_PRIVAT_KEY "KEY"

#define ACCESSPOINT_URL "..."
#define PUBLIC_CONFIG_URL "..."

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

    set_info_by_key(JOYINSIDE_KV_DEV_DID, DEV_DID, strlen(DEV_DID));
    set_info_by_key(JOYINSIDE_KV_DEV_CERT, DEV_CERT, strlen(DEV_CERT));
    set_info_by_key(JOYINSIDE_KV_DEV_PRIVATE_KEY, DEV_PRIVAT_KEY, strlen(DEV_PRIVAT_KEY));
    set_info_by_key(JOYINSIDE_KV_ACCESS_POINT_URL, PUBLIC_CONFIG_URL, strlen(PUBLIC_CONFIG_URL)); 
    set_info_by_key(JOYINSIDE_KV_CONFIG_REQUEST_URL, PUBLIC_CONFIG_URL, strlen(PUBLIC_CONFIG_URL));
}