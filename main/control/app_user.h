#ifndef __APP_USER_H_
#define __APP_USER_H_
#include "ctl_config.h"


//云端下发设置插座开关
void app_set_dev_switch(uint8_t value);
//云端下发设置上电状态
void app_set_power_on_state(uint8_t value);
//云端下发设置led亮度
void app_set_light_brightness(uint8_t value);
//云端下发设置led开关
void app_set_light_switch(uint8_t value);


//云端主动获取插座开关
void app_get_dev_switch(uint8_t *out);
//云端主动获取上电状态
void app_get_power_on_state(uint8_t *out);
//云端主动获取led亮度
void app_get_light_brightness(uint8_t *out);
//云端主动获取led开关
void app_get_light_switch(uint8_t *out);

//设备主动上报插座开关
void app_updata_dev_switch(uint8_t value);
//设备主动上报上电状态
void app_updata_power_on_state(uint8_t value);
//设备主动上报led亮度
void app_updata_light_brightness(uint8_t value);
//设备主动上报led开关
void app_updata_light_switch(uint8_t value);

//模组网络状态变化主动变更
void app_change_network_state(uint8_t value);

uint8_t app_get_factory_wifi_status(void);
void app_set_test_wifi_info(void);
void app_on_test_mode(void);
void app_reset_network(void);
void app_get_network_state(void);

#endif


