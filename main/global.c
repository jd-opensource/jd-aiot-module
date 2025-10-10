#include <stdio.h>
#include <string.h>

#include "global.h"
#include "hal_log.h"
#include "cloud.h"
#include "wifi_manager.h"

static char *g_uid = NULL;
static char *g_botid = NULL;
static char *g_did = NULL;

#define DEFAULT_BOTID "e5f16ff7259b459a98635809721868f8\0"
#define DEFAULT_USEID "esp32c3-test\0"

static void set_did(char *did)
{
    if (g_did) {
        free(g_did);
        g_did = NULL;
    }
    g_did = strdup(did);
}

static void set_botid(char *botid)
{
    if (g_botid) {
        free(g_botid);
        g_botid = NULL;
    }
    g_botid = strdup(botid);
    return;
}

static char *set_uid(char *uid)
{
    if (g_uid) {
        free(g_uid);
        g_uid = NULL;
    }
    g_uid = strdup(uid);
    return NULL;
}

void global_config_init()
{
    set_botid(DEFAULT_BOTID);
    set_uid(DEFAULT_USEID);
}

char *get_did()
{
    return g_did;
}

char *get_uid()
{
    return g_uid;
}

char *get_botid()
{
    return g_botid;
}



static int g_wifi_status = WIFI_DISCONNECT_LED_BLINK;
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
