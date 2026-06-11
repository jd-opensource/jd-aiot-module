#include "app_user.h"
#include "storage.h"
#include "work.h"
#include "spec_protocol.h"

extern int get_system_status();
extern void protocol_factory_reset(uint8_t *data, uint16_t len, void *user_data);
extern  void uart_factory_initialize(uint8_t *payload, uint16_t payload_len, void *user_data);
extern uint8_t get_factory_wifi_status(void);
/*******************************
按键：
1.短按按键开关插座
2.长按2秒开关氛围灯
3.长按10秒重新配网
状态灯：
1.未配网蓝灯闪烁
2.连接WiFi未连接云端白灯闪
3.连接WiFi连接云端白灯常量
********************************/

/******************************
*说明： 云端下发设置插座开关
*value： 0关闭 1开启
******************************/
void app_set_dev_switch(uint8_t value)
{
    set_dev_switch(value);
}
/******************************
*说明： 云端主动获取插座开关
*out 0关闭 1开启
******************************/
void app_get_dev_switch(uint8_t *out)
{
   *out = r_storage_para(DEV_SWITCH);
}
/******************************
*说明: 设备主动上报插座开关
*value 0关闭 1开启
******************************/
void app_updata_dev_switch(uint8_t value)
{
    protocol_prop_change_plug_switch(value);
}

/******************************
*说明： 云端下发设置上电状态
*value： 0关闭 1开启 2记忆
******************************/
void app_set_power_on_state(uint8_t value)
{
    set_power_state(value);
}
/******************************
*说明： 云端主动获取上电状态
*value： 0关闭 1开启 2记忆
******************************/
void app_get_power_on_state(uint8_t *out)
{
    *out = r_storage_para(POWER);
}
/******************************
*说明: 设备主动上报上电状态
*value 0关闭 1开启 2记忆
******************************/
void app_updata_power_on_state(uint8_t value)
{
    protocol_prop_change_power_on_state(value);
}
/******************************
*说明： 云端下发设置led亮度
*value： 0-100%
******************************/
void app_set_light_brightness(uint8_t value)
{
    set_led_pwm(value);
}
/******************************
*说明： 云端主动获取led亮度
*out: 0-100%
******************************/
void app_get_light_brightness(uint8_t *out)
{
    *out = r_storage_para(LED_PWM);
}
/******************************
*说明: 设备主动上报led亮度
value： 0-100%
******************************/
void app_updata_light_brightness(uint8_t value)
{
    protocol_prop_change_light_brightness(value);
}
/******************************
*说明： 云端下发设置led开关
*value：  0关闭 1开启
******************************/
void app_set_light_switch(uint8_t value)
{
    set_led_switch(value);
}
/******************************
*说明： 云端主动获取led开关
*out:  0关闭 1开启
******************************/
void app_get_light_switch(uint8_t *out)
{
    *out = r_storage_para(LED_SWITCH);
}
/******************************
*说明: 设备主动上报led开关
*value：  0关闭 1开启
******************************/
void app_updata_light_switch(uint8_t value)
{
    protocol_prop_change_light_switch(value);
}


/******************************
*说明： 模组网络状态变化主动变更
*value： 
0:等待模组信息中
1:模组等待配网中
2:模组已配网，等待连接WIFI中
3:模组已连接WIFI，初始化中
4:模组已连接WIFI，等待连接云中
5:模组已连接云端
网络状态未知
******************************/
void app_change_network_state(uint8_t value)
{
    set_network_state(value);
}
/******************************
*说明： 主动获取模组网络状态
*value： 
******************************/
void app_get_network_state(void)
{
    uint8_t value;
   value = (uint8_t)get_system_status();
    set_network_state(value);
}

/******************************
*说明： 重置网络 长按10秒
*value： 
******************************/
void app_reset_network(void)
{
  protocol_factory_reset(NULL,0,NULL); 
}

/******************************
*说明： 打开产测模式
*value： 
******************************/
void app_on_test_mode(void)
{
  uart_factory_initialize(NULL,0,NULL);   
}

/******************************
*说明： 设置产测wifi
**SSID:jd_mdev_test
*密码:wuhua123
******************************/
void app_set_test_wifi_info(void)
{
     const char *ssid = "jd_mdev_test";
     const char *psk  = "wuhua123";
     uint8_t buf[28];
     uint8_t len;
     
      len=strlen(ssid);
      buf[0] = len;
      memcpy(&buf[1],ssid,len);
      len=strlen(psk);
      buf[buf[0]+1] = len;
      memcpy(&buf[buf[0]+2],psk,len);
      extern  void uart_factory_wifi_info(uint8_t *payload, uint16_t payload_len, void *user_data);
      uart_factory_wifi_info(buf,buf[0]+buf[buf[0]+1]+2,NULL);
}
uint8_t app_get_factory_wifi_status(void)
{
    return  get_factory_wifi_status();
}

