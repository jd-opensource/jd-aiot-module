#include <stdio.h>
#include <string.h>

#include "global.h"
#include "hal_log.h"
#include "cloud.h"
#include "wifi_manager.h"

static char *g_uid = NULL;
static char *g_botid = NULL;
static char *g_did = NULL;

#define DEFAULT_BOTID "0ccbf5a68770450e98798e429b8d1f74\0"
#define DEFAULT_USEID "esp32c3-test\0"
#define WEBSERVER_ACCESS_KEY "9bd7f169bb504ceab47abcbd\0"
#define WEBSERVER_ACCSSS_SECRET "b180714bfac149c699ca8a3bc1d7324a\0"
#define WEBSERVER_VERSION "V2"

void global_config_init()
{
    set_did("12345678");
    set_botid(DEFAULT_BOTID);
    set_uid(DEFAULT_USEID);
}

char *get_did()
{
    return g_did;
}

void set_did(char *did)
{
    if (g_did) {
        free(g_did);
        g_did = NULL;
    }
    g_did = strdup(did);
}

char *get_uid()
{
    return g_uid;
}

char *get_botid()
{
    return g_botid;
}

void set_botid(char *botid)
{
    if (g_botid) {
        free(g_botid);
        g_botid = NULL;
    }
    g_botid = strdup(botid);
    return;
}

char *set_uid(char *uid)
{
    if (g_uid) {
        free(g_uid);
        g_uid = NULL;
    }
    g_uid = strdup(uid);
    return NULL;
}

static int g_wifi_status = WIFI_DISCONNECT_CLOUD_DISCONNECT;
void wifi_set_connect_status(int status)
{
    if (status < WIFI_STATUS_MAX) {
        g_wifi_status = status;
    }
}
int wifi_get_connect_status(void)
{
    return g_wifi_status;
}   

int wifi_reset(void)
{
    cloud_stop(get_xcp_client_ctx());
    wifi_manager_disconnect();
    return 0;
}
