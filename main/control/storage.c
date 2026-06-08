#include "storage.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "nvs.h"

#define STORAGE_NAMESPACE "user_para"

static const char *TAG = "user_para";


#define PARA_FALG (uint32_t)0x5a5a5a5b

static _para_t para_t={0};

const  _para_t para_rest={
                          .dev_switch = 0,
                          .led_pwm = 50,
                          .power = 0,
                          .led_switch = 0,
                          .flag = PARA_FALG,
                           };

void reset_storage_para(void)
{
    ESP_LOGE(TAG,"reset_storage_para");
   memcpy(&para_t,&para_rest,sizeof(_para_t));
}

static esp_err_t init_storage_para(void)
{
    nvs_handle_t my_handle;
    esp_err_t err;

     // Open NVS handle
    err = nvs_open(STORAGE_NAMESPACE, NVS_READWRITE, &my_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error (%s) opening NVS handle!", esp_err_to_name(err));
        return err;
    }  
    size_t required_size = sizeof(_para_t);
    err = nvs_get_blob(my_handle, "para", (void*)&para_t, &required_size);
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGE(TAG, "Error (%s) reading array size!", esp_err_to_name(err));
        nvs_close(my_handle);
        return err;
    }
    ESP_LOGE(TAG, "init_para  dev_switch:0x%02x, power:0x%02x, led_pwm:0x%02x,led_switch:0x%02x flag:0x%08x ",
            para_t.dev_switch,para_t.power,para_t.led_pwm,para_t.led_switch,para_t.flag
          ); 
    if(para_t.flag != PARA_FALG)
    {
         reset_storage_para();
         required_size = sizeof(_para_t);
         err = nvs_set_blob(my_handle, "para", (void*)&para_t, required_size);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Error (%s) saving array data!", esp_err_to_name(err));
        }
    }
    nvs_close(my_handle);
    return err;
}
void storage_init(void)
{
   memset(&para_t,0,sizeof(_para_t));
   //reset_storage_para();
   init_storage_para();
   para_t.led_switch =0;
}

void w_storage_para(enum _para_index index , uint8_t val)
{
    //ESP_LOGI(TAG, "w_index%d",index);
    switch (index)
    {
    case DEV_SWITCH:
         para_t.dev_switch = val;
        break;
    case POWER:
        if(val>2){val=2;}
         para_t.power = val;
        break;
     case LED_PWM:
          if(val>100){val=100;}
          para_t.led_pwm = val;
        break;
     case LED_SWITCH:
         para_t.led_switch = val;
        break;                  
    default:

        break;
    }
}

uint8_t r_storage_para(enum _para_index index)
{
     //ESP_LOGI(TAG, "r_index%d",index);
      switch (index)
    {
    case DEV_SWITCH:
        return para_t.dev_switch;
        break;
    case POWER:
        return para_t.power;
        break;
     case LED_PWM:
        return  para_t.led_pwm;
        break;
     case LED_SWITCH:
        return para_t.led_switch;
        break;                  
    default:   
       return 0;
        break;
    }
}

esp_err_t storage_para(void)
{
   nvs_handle_t my_handle;
    esp_err_t err;

    ESP_LOGI(STORAGE_NAMESPACE,"storage_para");
   err = nvs_open(STORAGE_NAMESPACE, NVS_READWRITE, &my_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error (%s) opening NVS handle!", esp_err_to_name(err));
        return err;
    }  
    size_t required_size = sizeof(_para_t);
    err = nvs_set_blob(my_handle, "para", (void*)&para_t,required_size);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error (%s) saving array data!", esp_err_to_name(err));
    }
    nvs_close(my_handle);
    return err;
}











