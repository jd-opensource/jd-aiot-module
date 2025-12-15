
#include <stdio.h>
#include <stdlib.h>

#include "joyinside_log.h"

#include "nimble_app.h"

#define DEV_PRODUCT_ID 4895308

static void ble_bind_cb(const uint8_t *mac_addr)
{
    joyinside_log_info("remote ble bind success; mac addr: 0x%02x%02x%02x%02x%02x%02x", mac_addr[0], mac_addr[1], mac_addr[2], mac_addr[3], mac_addr[4], mac_addr[5]);
}

static void ble_config_cb(void *usr_data, const char *server_url, const char *cert_token, const char *ssid, const char *psk, const char *timestamp_str, void *raw_param)
{
    if (timestamp_str != NULL) {
        uint64_t timestamp = strtoull(timestamp_str, NULL, 10);
        joyinside_log_info("timestamp: %llu", timestamp);
    }
}

void ble_start(unsigned char mac[6], char *did)
{
    joyinside_log_info("module mac: %02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4],mac[5]);
    char dev_name[32];
    snprintf(dev_name, sizeof(dev_name), "JD.TOY.%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2], mac[3], mac[4],mac[5]);

    nimble_app_set_cb(ble_config_cb, NULL);
    nimble_app_start(dev_name, did, mac, DEV_PRODUCT_ID);

    //nimble_adv_start();

    return;
}
