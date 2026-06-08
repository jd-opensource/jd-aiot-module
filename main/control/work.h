#ifndef __WORK_H_
#define __WORK_H_
#include "ctl_config.h"

#define FUN_TEST_FLAG  0x5a

#define W_STORAGE_FALG (uint8_t)0x5a

#define UP_SWITCH     (uint8_t)0x01
#define UP_POWER      (uint8_t)0x02
#define UP_LED_SWITCH (uint8_t)0x04
#define UP_LED_PWM    (uint8_t)0x08

typedef struct {
    uint16_t delay;
    uint16_t test_init_time;
    uint16_t test_work_time;
    uint8_t  test_mode;
    uint8_t  test_flag;
    
    uint8_t storage_flag;
    uint8_t network_state;
    uint8_t updata_para_falg;





} _work_t;

void work_init(void);
void set_storage_falg(void);
void set_dev_switch(uint8_t val);
void set_power_state(uint8_t val);
void set_led_pwm(uint8_t val);
void set_led_switch(uint8_t val);
void set_network_state(uint8_t val);

#endif
