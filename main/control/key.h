#ifndef __KEY_H_
#define __KEY_H_
#include "ctl_config.h"


typedef struct {
     uint16_t time;
	 uint16_t time1;
     uint8_t cat;
	 uint8_t val;
	 uint8_t long_val;
	 uint8_t long_val1;
	 uint8_t key_v;
	 uint8_t key_b;
	 uint8_t key_f;

} _key_t;

#define KEY_GPIO_PIN   GPIO_NUM_3
#define GET_KEY      gpio_get_level(KEY_GPIO_PIN)


void key_init(void);
void key_scan(void);
void key_read(void);
uint8_t r_key_val(void);
uint8_t r_longkey_val(void);
uint8_t r_long1key_val(void);

#endif

