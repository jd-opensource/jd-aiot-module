#include "work.h"
#include "out.h"
#include "key.h"
#include "storage.h"
#include "app_user.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"


#define TASK_STACK_SIZE (uint32_t)(1024*4)
#define TASK_PRIORITY (int)2

#define WORK_TIME (uint16_t)50
#define WORK_TIME_OUT (uint16_t)(WORK_TIME/WORK_TASK_DELAY)

#define INIT_TEST_TIME_OUT (5000/WORK_TIME) //5秒
#define WORK_TEST_TIME_OUT 2400//(60000/WORK_DELAY_OUT)//2分钟

static _work_t work_t={0};
static const char *TAG = "work";

static void work_func(void *p);
static void work_main_func(_work_t *work_p);
static void init_power_state(_work_t *work_p);
static void storage_func(_work_t *work_p);
static void key_func(_work_t *work_p);
static void led_func(_work_t *work_p);
static void updata_para_func(_work_t *work_p);
static void set_updata_state(uint8_t val);
static void test_func(_work_t *work_p);
static void get_network_state_func(_work_t *work_p);

extern  esp_err_t storage_para(void);

TaskHandle_t xHandle = NULL;

/*

TaskHandle_t xHandle1 = NULL;
void test_work(void *p)
{
 while (1)
 {
   vTaskDelay(pdMS_TO_TICKS((TickType_t )1000));
    UBaseType_t high_water_mark_words = uxTaskGetStackHighWaterMark(xHandle);
   ESP_LOGI(TAG, "high_water_mark_words%d",high_water_mark_words); 
 }
}
*/
void work_init(void)
{  
    BaseType_t xReturned;

   xReturned = xTaskCreate(work_func, "work_func", TASK_STACK_SIZE, (void*)&work_t, TASK_PRIORITY, &xHandle);
  if(xReturned != pdPASS)
  {
     ESP_LOGI(TAG, "work_create_err");
  }
 /*
   xReturned = xTaskCreate(test_work, "test_work", 1024*2, NULL ,TASK_PRIORITY, &xHandle1);
  if(xReturned != pdPASS)
  {
     ESP_LOGI(TAG, "work_create_err");
  }
  */
}

static void work_func(void *p)
{
    if(p==NULL){ ESP_LOGI(TAG, "p_NULL");return;}
    _work_t *work_p = (_work_t*)p;
     //vTaskDelay(pdMS_TO_TICKS((TickType_t )2000));
    memset(work_p,0,sizeof(_work_t));  
    work_p->test_init_time = INIT_TEST_TIME_OUT;
    out_init();
    key_init();
    storage_init();
    init_power_state(&work_t);
    while(1)
    {
      key_scan();
      work_main_func(work_p);
      out_func();
      vTaskDelay(pdMS_TO_TICKS((TickType_t )WORK_TASK_DELAY));
    }
}

static void work_main_func(_work_t *work_p)
{
     if(work_p->delay>0){work_p->delay--;return;}
       work_p->delay = WORK_TIME_OUT;
       key_read();
       key_func(work_p);
       led_func(work_p);
       storage_func(work_p);
       updata_para_func(work_p);
       test_func(work_p);
       get_network_state_func(work_p);
}
static void init_power_state(_work_t *work_p)
{

   if(r_storage_para(POWER)==0)
   {
     w_storage_para(DEV_SWITCH,OFF);
   }
   else if(r_storage_para(POWER)==1)
   {
     w_storage_para(DEV_SWITCH,ON);
   }

   if(r_storage_para(DEV_SWITCH)==0)
   {
      set_km_off();ESP_LOGI(TAG, "device_off");
   }
   else
   {
      set_km_on();ESP_LOGI(TAG, "device_on");
   }
    set_storage_falg();   
}

static void key_func(_work_t *work_p)
{
    #define 	KEY_DELAY_OUT (uint16_t)(300/WORK_TIME)
   static uint16_t key_delay=0;
   static uint16_t key_count=0;

    if(key_delay>0){key_delay--;}
    if(work_p->test_mode == FUN_TEST_FLAG){return;}
    if(r_key_val()!=0)
    {
      if(key_delay==0)
      {
        if(r_storage_para(DEV_SWITCH)==OFF)
        {
          set_dev_switch(ON);ESP_LOGI(TAG, "device_on");
        }
        else
        {
          set_dev_switch(OFF);ESP_LOGI(TAG, "device_off");
        }
        set_storage_falg();
      }
      key_delay = KEY_DELAY_OUT;

      key_count++;
    }

    if(work_p->test_init_time>0)
    {
      work_p->test_init_time--;
      if((key_count>5)&&(key_count<20))
      {
         work_p->test_init_time =0;
         work_p->test_flag =0;
         work_p->test_mode = FUN_TEST_FLAG;
         work_p->test_work_time = WORK_TEST_TIME_OUT;
         app_on_test_mode();
         app_set_test_wifi_info();
         ESP_LOGI(TAG, "on_test_mode,key_count:%d",key_count);
         key_count=0;
      }
    }
    else{key_count=0;}

  if(r_longkey_val()!=0)
  {
     ESP_LOGI(TAG, "switch_led");
     if(r_storage_para(LED_SWITCH)>0)
     {
        if(r_storage_para(LED_PWM)>0){w_storage_para(LED_SWITCH,OFF);}
        else{w_storage_para(LED_PWM,50);}
     }
     else
     {
        if(r_storage_para(LED_PWM)>0){w_storage_para(LED_SWITCH,ON);}
        else{w_storage_para(LED_SWITCH,ON);w_storage_para(LED_PWM,50);}
     }
     set_updata_state(UP_LED_PWM);
     set_updata_state(UP_LED_SWITCH);
     set_storage_falg();
  }

   if(r_long1key_val()!=0)
   { 
     app_reset_network();
     ESP_LOGI(TAG, "reset_network");
   }
}

static void led_func(_work_t *work_p)
{
   #define 	LED_DELAY_OUT (uint16_t)(500/WORK_TIME)
   static uint16_t led_delay=(LED_DELAY_OUT>>1);
   static uint8_t flag=0;
   if(led_delay>0){led_delay--;return;}
   if(work_p->test_mode == FUN_TEST_FLAG){return;}
   if(flag==0){flag=1;}
   else{flag=0;}
  switch(work_p->network_state)
	{
		case 0://printf("0:等待模组信息中\n");
          led_delay = (LED_DELAY_OUT>>1);
          if(flag==0){B_LED_ON;}else{B_LED_OFF;}
          W_LED_OFF;
			break;
		case 1://printf("1:模组等待配网中\n");
			    led_delay = LED_DELAY_OUT;
		      if(flag==0){B_LED_ON;}else{B_LED_OFF;}
          W_LED_OFF;
			break;
		case 2://printf("2:模组已配网，等待连接WIFI中\n");			
		          led_delay = (LED_DELAY_OUT>>1);
		      if(flag==0){W_LED_ON;}else{W_LED_OFF;}
          B_LED_OFF;
			break;
		case 3://printf("3:模组已连接WIFI，初始化中\n");
				led_delay = LED_DELAY_OUT;
		    if(flag==0){W_LED_ON;}else{W_LED_OFF;}
          B_LED_OFF;
			break;
		case 4://printf("4:模组已连接WIFI，等待连接云中\n");
				led_delay = LED_DELAY_OUT;
		      if(flag==0){W_LED_ON;}else{W_LED_OFF;}
          B_LED_OFF;
			break;
		case 5://printf("5:模组已连接云端\n");
					led_delay = LED_DELAY_OUT;
			     W_LED_ON;
		       B_LED_OFF;
			break;	
	    default://printf("网络状态未知\n");
		      led_delay = (LED_DELAY_OUT<<1);
		      if(flag==0){W_LED_ON;B_LED_OFF;}
				  else{B_LED_ON;W_LED_OFF;}
		break;	
	}
}

static void test_func(_work_t *work_p)
{
  #define 	LED_DELAY_OUT (uint16_t)(500/WORK_TIME)
   static uint16_t led_delay=0;
   static uint8_t flag=0;
   static uint8_t count=0;
    if(work_p->test_mode != FUN_TEST_FLAG){count=0;return;}

    if((r_key_val()!=0)&&(work_p->test_flag!=0))
    {
        w_storage_para(LED_PWM,90);
        if(r_storage_para(DEV_SWITCH)==0)
        {
           w_storage_para(DEV_SWITCH,ON);
           w_storage_para(LED_SWITCH,ON);
           set_km_on();
           W_LED_ON;B_LED_ON;
        }
        else
        {
          w_storage_para(DEV_SWITCH,OFF);
          w_storage_para(LED_SWITCH,OFF);
          set_km_off();
          W_LED_OFF;B_LED_OFF;
        }
    }
    if(work_p->test_flag==0)
    {
      if(led_delay>0){led_delay--;}
      else
      {
        led_delay = LED_DELAY_OUT;
        if(flag==0){flag=1; W_LED_ON;B_LED_OFF;}
        else{flag=0;B_LED_ON;W_LED_OFF;}
        if(app_get_factory_wifi_status()==0)
        {
           if(count++ > 4)
            {
              work_t.test_flag = 1;
              W_LED_ON;B_LED_ON;
              count=0;
              ESP_LOGI(TAG, "factory_Network_connection_successful");
            }
        }
        else
        {
          count=0;
        }
      }
    }
     r_longkey_val();
     r_long1key_val();
    if(work_p->test_work_time>0){work_p->test_work_time--;}
    else{work_p->test_mode=0;ESP_LOGI(TAG, "exit_test");esp_restart();}

}

static void storage_func(_work_t *work_p)
{
      #define 	DELAY_OUT (uint16_t)(3000/WORK_TIME)
      static uint16_t delay=0;

    if(delay>0){delay--;return;}
   if(work_p->storage_flag ==W_STORAGE_FALG)
   {
     if(storage_para()==ESP_OK)
     {
       work_p->storage_flag=0;
     }
     else{delay = DELAY_OUT;}
   }
}

static void get_network_state_func(_work_t *work_p)
{
    #define 	GET_NETWORK_DELAY_OUT (uint16_t)(2000/WORK_TIME)
      static uint16_t get_network_delay=0;
      if(get_network_delay>0){get_network_delay--;return;}
      get_network_delay = GET_NETWORK_DELAY_OUT;
      // ESP_LOGI(TAG, "get_network_state");
     app_get_network_state();
}



static void set_updata_state(uint8_t val)
{
  work_t.updata_para_falg |=val;
}
static void clear_updata_state(uint8_t val)
{
  work_t.updata_para_falg &=~val;
}

static void updata_para_func(_work_t *work_p)
{
   if((work_p->updata_para_falg & UP_SWITCH)==UP_SWITCH){clear_updata_state(UP_SWITCH);app_updata_dev_switch(r_storage_para(DEV_SWITCH));}
   if((work_p->updata_para_falg & UP_POWER)==UP_POWER){clear_updata_state(UP_POWER);app_updata_power_on_state(r_storage_para(POWER));}
   if((work_p->updata_para_falg & UP_LED_SWITCH)==UP_LED_SWITCH){clear_updata_state(UP_LED_SWITCH);app_updata_light_switch(r_storage_para(LED_SWITCH));}
   if((work_p->updata_para_falg & UP_LED_PWM)==UP_LED_PWM){clear_updata_state(UP_LED_PWM);app_updata_light_brightness(r_storage_para(LED_PWM));}
}
void set_storage_falg(void)
{
   work_t.storage_flag = W_STORAGE_FALG;
}
void set_dev_switch(uint8_t val)
{
   if(val>1){val=1;}
   if(val!=r_storage_para(DEV_SWITCH))
   {
      if(val==OFF)
      {
          w_storage_para(DEV_SWITCH,OFF);
          set_km_off();
      }
      else
      {
          w_storage_para(DEV_SWITCH,ON);
          set_km_on();
      }
     set_storage_falg();
     set_updata_state(UP_SWITCH);
   }
}
void set_power_state(uint8_t val)
{
   if(val>2){val=2;}
   w_storage_para(POWER,val);
   set_updata_state(UP_POWER);
   set_storage_falg();
}
void set_led_pwm(uint8_t val)
{
   if(val>100){val=100;}

   if((r_storage_para(LED_SWITCH)==OFF)&&(val!=0))
   {
     w_storage_para(LED_SWITCH,ON);
     set_updata_state(UP_LED_SWITCH);
   }
   w_storage_para(LED_PWM,val);
   set_updata_state(UP_LED_PWM);
   set_storage_falg();
}

void set_led_switch(uint8_t val)
{
   if(val>1){val=1;}
    if(val!=0)
    {
       if(r_storage_para(LED_PWM)==0)
       {
          w_storage_para(LED_PWM,50);
          set_updata_state(UP_LED_PWM);
       }
    }
   w_storage_para(LED_SWITCH,val);
   set_updata_state(UP_LED_SWITCH);
   set_storage_falg();
}
void set_network_state(uint8_t val)
{
 /* if((work_t.test_mode==FUN_TEST_FLAG)&&(val==4))
  {
     work_t.test_flag = 1;
     W_LED_ON;B_LED_ON;
  } 
  if(work_t.network_state != val)
  {ESP_LOGI(TAG, "network_state:%d",val);}*/
  
  work_t.network_state = val;
}

