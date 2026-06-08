#include "out.h"
#include "esp_log.h"
#include "driver/ledc.h"
#include "storage.h"

#define OUT_TIME  (uint16_t)100
#define OUT_TIME_OUT (uint16_t)(OUT_TIME/WORK_TASK_DELAY)

#define KM_TIME_OUT (uint8_t)6

static _out_t out_t={0};
static const char *TAG = "out";
static void km_func(_out_t *out_p);
static void led_fun(_out_t *out_p);

static void example_ledc_init(void)
{
    // Prepare and then apply the LEDC PWM timer configuration
    ledc_timer_config_t ledc_timer = {
        .speed_mode       = LEDC_MODE,
        .duty_resolution  = LEDC_DUTY_RES,
        .timer_num        = LEDC_TIMER,
        .freq_hz          = LEDC_FREQUENCY,  // Set output frequency at 4 kHz
        .clk_cfg          = LEDC_AUTO_CLK
    };
    ESP_ERROR_CHECK(ledc_timer_config(&ledc_timer));

    // Prepare and then apply the LEDC PWM channel configuration
    ledc_channel_config_t ledc_channel = {
        .speed_mode     = LEDC_MODE,
        .channel        = LEDC_CHANNEL,
        .timer_sel      = LEDC_TIMER,
        .intr_type      = LEDC_INTR_DISABLE,
        .gpio_num       = LEDC_OUTPUT_IO,
        .duty           = 0, // Set duty to 0%
        .hpoint         = 0
    };
    ESP_ERROR_CHECK(ledc_channel_config(&ledc_channel));
}

void out_init(void)
{
    gpio_config_t gpio_init_struct = {0};
    memset(&out_t,0,sizeof(_out_t));

    out_t.led_pwm = 0x5a;
    out_t.led_switch = 0x5a;

    gpio_init_struct.intr_type = GPIO_INTR_DISABLE;         /* 失能引脚中断 */
    gpio_init_struct.mode = GPIO_MODE_INPUT_OUTPUT;         /* 输入输出模式 */
    gpio_init_struct.pull_up_en = GPIO_PULLUP_ENABLE;       /* 使能上拉 */
    gpio_init_struct.pull_down_en = GPIO_PULLDOWN_DISABLE;  /* 失能下拉 */
    gpio_init_struct.pin_bit_mask = 1ull << R_LED_GPIO_PIN;   /* 设置的引脚的位掩码 */
    gpio_config(&gpio_init_struct);                         /* 配置GPIO */

    gpio_init_struct.pin_bit_mask = 1ull << B_LED_GPIO_PIN;   /* 设置的引脚的位掩码 */
    gpio_config(&gpio_init_struct);                         /* 配置GPIO */

    gpio_init_struct.pin_bit_mask = 1ull << KA_GPIO_PIN;   /* 设置的引脚的位掩码 */
    gpio_config(&gpio_init_struct);                         /* 配置GPIO */

    gpio_init_struct.pin_bit_mask = 1ull << KB_GPIO_PIN;   /* 设置的引脚的位掩码 */
    gpio_config(&gpio_init_struct);                         /* 配置GPIO */
    KA_OFF;KB_OFF;W_LED_OFF;B_LED_OFF;   
    example_ledc_init();
}

void out_func(void)
{
   if(out_t.delay>0){out_t.delay--;return;}
   out_t.delay = OUT_TIME_OUT;
   km_func(&out_t);
   led_fun(&out_t);
}

static void km_func(_out_t *out_p)
{
   if(out_p->km_on_time>0){out_p->km_on_time--;KA_ON;}
   else{KA_OFF;}

   if(out_p->km_off_time>0){out_p->km_off_time--;KB_ON;}
   else{KB_OFF;}
}

void set_km_on(void)
{
  out_t.km_on_time  = KM_TIME_OUT;
  out_t.km_off_time = 0;
}
void set_km_off(void)
{
    out_t.km_off_time = KM_TIME_OUT;
    out_t.km_on_time  = 0;
}
    
static void led_fun(_out_t *out_p)
{ 
    uint8_t pwm = r_storage_para(LED_PWM);
    uint8_t led_switch =r_storage_para(LED_SWITCH);
    uint16_t duty = 0; 

   if((out_p->led_pwm == pwm)&&(led_switch==out_p->led_switch)){return;}
    out_p->led_pwm = pwm;
    out_p->led_switch = led_switch;

    if(pwm>100){pwm=100;}
     duty = (LEDC_PERIOD*pwm)/100;
    
    ESP_LOGI(TAG, "led_pwm:%d,led_switch:%d,duty%d",pwm,led_switch,duty);

    if(led_switch==0)
    {
      ESP_ERROR_CHECK(ledc_set_duty(LEDC_MODE, LEDC_CHANNEL, 0));
      ESP_ERROR_CHECK(ledc_update_duty(LEDC_MODE, LEDC_CHANNEL));
    }
    else
    {
      ESP_ERROR_CHECK(ledc_set_duty(LEDC_MODE, LEDC_CHANNEL, duty));
      ESP_ERROR_CHECK(ledc_update_duty(LEDC_MODE, LEDC_CHANNEL));
    }
} 





