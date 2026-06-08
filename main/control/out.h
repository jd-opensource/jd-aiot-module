#ifndef __OUT_H_
#define __OUT_H_

#include "ctl_config.h"
#include "driver/gpio.h"


typedef struct {
    uint16_t delay;
    uint8_t km_on_time;
    uint8_t km_off_time;
    uint8_t led_switch;
    uint8_t led_pwm;
} _out_t;




/* 引脚定义 */
#define R_LED_GPIO_PIN    GPIO_NUM_21 //GPIO_NUM_14
#define B_LED_GPIO_PIN    GPIO_NUM_14

#define KA_GPIO_PIN    GPIO_NUM_5
#define KB_GPIO_PIN    GPIO_NUM_6

//#define LED_GPIO_PIN    GPIO_NUM_13 //氛围灯
#define LEDC_TIMER              LEDC_TIMER_0
#define LEDC_MODE               LEDC_LOW_SPEED_MODE
#define LEDC_OUTPUT_IO          (13) // Define the output GPIO
#define LEDC_CHANNEL            LEDC_CHANNEL_0
#define LEDC_DUTY_RES           LEDC_TIMER_10_BIT // Set duty resolution to 10 bits  (2^10)=1024(DUTY)
#define LEDC_PERIOD             (1023)
//#define LEDC_DUTY               (4096) // Set duty to 50%. (2 ** 13) * 50% = 4096
#define LEDC_FREQUENCY          (4000) // Frequency in Hertz. Set frequency at 4 kHz


/* 引脚的输出的电平状态 */
enum GPIO_OUTPUT_STATE
{
    PIN_RESET,
    PIN_SET
};

#define W_LED_OFF  gpio_set_level(R_LED_GPIO_PIN, PIN_SET)
#define W_LED_ON  gpio_set_level(R_LED_GPIO_PIN, PIN_RESET)

#define B_LED_OFF  gpio_set_level(B_LED_GPIO_PIN, PIN_SET)
#define B_LED_ON  gpio_set_level(B_LED_GPIO_PIN, PIN_RESET)

#define KA_ON  gpio_set_level(KA_GPIO_PIN, PIN_SET)
#define KA_OFF  gpio_set_level(KA_GPIO_PIN, PIN_RESET)

#define KB_ON  gpio_set_level(KB_GPIO_PIN, PIN_SET)
#define KB_OFF  gpio_set_level(KB_GPIO_PIN, PIN_RESET)


void out_init(void);
void out_func(void);
void set_km_on(void);
void set_km_off(void);


#endif
