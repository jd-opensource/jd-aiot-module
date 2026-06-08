#include "key.h"
#include "esp_log.h"
#include "driver/gpio.h"

#define KEY_CAR (uint8_t)(30/WORK_TASK_DELAY)

#define LONG_TIME    (uint16_t)(2000/WORK_TASK_DELAY)  
#define LONG_TIME1    (uint16_t)(10000/WORK_TASK_DELAY)

static _key_t key_t={0};
//static const char *TAG = "key";

void gpio_init(void)
{
    gpio_config_t gpio_init_struct;

    gpio_init_struct.intr_type = GPIO_INTR_DISABLE;         /* 失能引脚中断 */
    gpio_init_struct.mode = GPIO_MODE_INPUT;                /* 输入模式 */
    gpio_init_struct.pull_up_en = GPIO_PULLUP_ENABLE;       /* 使能上拉 */
    gpio_init_struct.pull_down_en = GPIO_PULLDOWN_DISABLE;  /* 失能下拉 */
    gpio_init_struct.pin_bit_mask = 1ull << KEY_GPIO_PIN; 
    gpio_config(&gpio_init_struct);

   gpio_init_struct.pin_bit_mask = 1ull << KEY_GPIO_PIN; 
    gpio_config(&gpio_init_struct);
}

void key_init(void)
{
   memset(&key_t,0,sizeof(key_t));
   gpio_init();
}

void key_scan(void)
{
     if(key_t.time1>1){key_t.time1--;}
     if(key_t.time>1){key_t.time--;}
	 if(key_t.cat>=KEY_CAR){return;}
	 if(key_t.cat==0)
	 {
	   key_t.key_v = (uint8_t)GET_KEY;
	   key_t.key_b =1; 
	 }
	 else
	 {
	  if(key_t.key_v != (uint8_t)GET_KEY)
	   key_t.key_b =0;
	 }
	 key_t.cat++;
}

void key_read(void)
{
   if(key_t.cat < KEY_CAR){return;}
   if(key_t.key_b!=0)
   {
      if(key_t.key_v==0)
      //if(key_t.key_v==1)
      {
          if(key_t.key_f==0){key_t.key_f=1;key_t.time = LONG_TIME;key_t.time1 = LONG_TIME1;}
          else
          {
             if(key_t.time==1){key_t.time=0;  key_t.long_val =1;   }
             if(key_t.time1==1){key_t.time1=0; key_t.long_val1 =1;  }
          }
      }
      else
      {
          if(key_t.time>(LONG_TIME>>1)){key_t.val =1;}
          key_t.time =0;key_t.time1=0;key_t.key_f=0;
      }
   }
   key_t.cat =0;
}

uint8_t r_key_val(void)
{
   uint8_t val =key_t.val;
   key_t.val=0;
   return val;
}
uint8_t r_longkey_val(void)
{
  uint8_t val =key_t.long_val;
  key_t.long_val=0;
  return val;
}
uint8_t r_long1key_val(void)
{
  uint8_t val =key_t.long_val1;
  key_t.long_val1=0;
  return val;
}


