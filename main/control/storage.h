#ifndef __STORAGE_H_
#define __STORAGE_H_

#include "ctl_config.h"


typedef struct {
    uint8_t dev_switch;
    uint8_t power;
    uint8_t led_pwm;
    uint8_t led_switch; 
    uint32_t flag;

} _para_t;

enum _para_index
{
    DEV_SWITCH,//设备开关
    POWER,     //上电状态
    LED_PWM,   //led亮度 0-100%
    LED_SWITCH, //led开关
};

#define ON (uint8_t)1
#define OFF (uint8_t)0


void storage_init(void);
void w_storage_para(enum _para_index index , uint8_t val);
uint8_t r_storage_para(enum _para_index index);


#endif
