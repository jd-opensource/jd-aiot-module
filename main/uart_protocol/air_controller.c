#include <string.h>
#include <stdlib.h>
#include <sys/time.h>
#include "esp_system.h"

#include "air_controller.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "wifi_manager.h"
#include "global.h"

#include "hal_log.h"

typedef struct {
    bool enable;
    uint32_t create_timestamp;
} ac_timestamp_t;

static ac_timestamp_t g_ac_timestamp[2] = {0};

static ac_status_t current_status = {
    .power = false,
    .mode = AC_MODE_COOL,
    .temperature = 25,
    .fan_level = FAN_AUTO,
    .swing_vertical = false,
    .swing_horizontal = false,
    .eco_mode = false,
    .display = true,
    .health_mode = false,
    .strong_mode = false,
    .human_sensing = false,
    .self_cleaning = false,
    .auxiliary_heat = false,
    .timer_on_enabled = false,
    .timer_off_enabled = false,
    .timer_on_minutes = 0,
    .timer_off_minutes = 0,
    .temp_compensation = TEMP_COMPENSATION_0
};

static const uint8_t IR_HEADER[5] = {0x23, 0xCB, 0x26, 0x01, 0x00};
static const uint8_t XFID[4] = {0x58, 0x46, 0x00, 0x01};
static uart_send_cb_t uart_send_callback = NULL;

// 延迟发送机制相关变量
static esp_timer_handle_t delayed_send_timer = NULL;
static SemaphoreHandle_t send_mutex = NULL;
static bool timer_initialized = false;

#define DELAY_SEND_TIMEOUT_MS 200  // 200ms延迟

static esp_err_t init_delayed_send_timer(void);
static void ac_control_send_internal(void);

static void ac_control_property_change_message(void *param);

static uint8_t calculate_checksum(const uint8_t *data, uint16_t length)
{
    uint8_t sum = 0;
    for (int i = 0; i < length; i++) {
        sum += data[i];
    }
    return sum & 0xFF;
}

static error_code_t validata_frame(const protocol_frame_t *frame)
{
    if (frame->header != PROTOCOL_HEADER) {
        hal_log_err("Invalid frame header: 0x%04X", frame->header);
        return ERROR_INVALID_FRAME;
    }
    if (frame->version != PROTOCOL_VERSION) {
        hal_log_err("Unsupported protocol version: 0x%04X", frame->version);
        return ERROR_INVALID_FRAME;
    }
    return ERROR_NONE;
}

void ac_protocol_init(void) {
    // 初始化默认状态
    memset(&current_status, 0, sizeof(ac_status_t));
    current_status.power = false;
    current_status.mode = AC_MODE_COOL;
    current_status.temperature = 25;
    current_status.fan_level = FAN_AUTO;
    current_status.display = true;
    current_status.temp_compensation = TEMP_COMPENSATION_0;

    g_ac_timestamp[AC_CREATE_TIMESTAMP_ON].enable = false;
    g_ac_timestamp[AC_CREATE_TIMESTAMP_ON].create_timestamp = 0;
    g_ac_timestamp[AC_CREATE_TIMESTAMP_OFF].enable = false;
    g_ac_timestamp[AC_CREATE_TIMESTAMP_OFF].create_timestamp = 0;
    
    hal_log_info("AC Protocol initialized");
}

error_code_t ac_process_data(uint8_t *data, uint16_t length)
{
    hal_log_hex_warn(data, length);

    protocol_frame_t frame = {0};
    if (data == NULL) {
        return ERROR_INVALID_DATA;
    }

    if (length < 9) {
        hal_log_err("Frame too short %d bytes", length);
        return ERROR_INVALID_FRAME;
    }

    frame.header = (data[0] << 8) | data[1];
    frame.version = (data[2] << 8) | data[3];
    frame.action_id = (data[4] << 8) | data[5];
    frame.length = (data[6] << 8) | data[7];

    uint16_t expected_frame_len = 9 + frame.length;
    if (length != expected_frame_len) {
        hal_log_err("Frame length mismatch: expected %d bytes, got %d bytes", expected_frame_len, length);
        return ERROR_INVALID_FRAME;
    }
    if (frame.length < 0) {
        frame.payload = NULL;
        return ERROR_INVALID_FRAME;
    }
    if (frame.length == 0) {
        frame.payload = NULL;
    }
    if (frame.length > 0) {
        frame.payload = malloc(frame.length);
        if (frame.payload == NULL) {
            hal_log_err("Failed to allocate memory for payload");
            return ERROR_SYSTEM;
        }
        memcpy(frame.payload, &data[8], frame.length);
    }
    frame.checksum = data[8 + frame.length];

    error_code_t error = validata_frame(&frame);
    if (error != ERROR_NONE) {
        hal_log_err("Invalid frame: %d", error);
        if (frame.payload != NULL) {
            free(frame.payload);
        }
        return error;
    }

    uint8_t checksum = calculate_checksum(data, length - 1);
    if (checksum != frame.checksum) {
        hal_log_err("Checksum error: expect 0x%02X, got 0x%02X", checksum, frame.checksum);
        if (frame.payload != NULL) {
            free(frame.payload);
        }
        return ERROR_CHECKSUM;
    }

    switch (frame.action_id) {
    case ACTION_SEND_STATUS:
        hal_log_info("action id: ACTION_SEND_STATUS");
        ac_send_status_response();
        ac_parse_ir_data(frame.payload, &current_status);
        if (current_status.wifi_reset == true) {
            if (frame.payload != NULL) {
                free(frame.payload);
            }
            hal_log_info("wifi_manager_clear_config");
            ac_control_buzzer(BUZZER_SOUND_TWICE);
            wifi_manager_clear_config();
            esp_restart();
            // 修改为恢复出厂设置
        }

        // 属性上报
        ac_control_property_change_message(NULL);
        break;
    case ACTION_GET_STATUS_RESPONSE:
        hal_log_info("action id: ACTION_GET_STATUS_RESPONSE");
        ac_parse_ir_data(frame.payload, &current_status);
        ac_control_property_change_message(NULL);
        break;
    case ACTION_SET_STATUS_RESPONSE:
        hal_log_info("action id: ACTION_SET_STATUS_RESPONSE");
        // ac_control_property_change_message(NULL);
        break;
    case ACTION_CONTROL_BUZZER_RESPONSE:
        hal_log_info("action id: ACTION_CONTROL_BUZZER_RESPONSE");
        break;
    case ACTION_GET_LED:
        // hal_log_info("action id: ACTION_GET_LED");
        ac_get_led_response();
        break;
    default:
        hal_log_err("Unknown action ID: 0x%04X", frame.action_id);
        break;
    }

    if (frame.payload != NULL) {
        free(frame.payload);
    }
    return ERROR_NONE;
}
#define OEMID_INDEX         0
#define OEMID_LENGTH        4
#define HEADER_INDEX        (OEMID_INDEX + OEMID_LENGTH)
#define HEADER_LENGTH       4
#define DATA_INDEX          (HEADER_INDEX + HEADER_LENGTH)
void ac_parse_ir_data(const uint8_t* ir_data, ac_status_t* status) {
    if (ir_data == NULL || status == NULL) {
        return;
    }

    ac_status_t new_status = {0};

    //检查厂商ID
    if (memcmp(ir_data, XFID, sizeof(XFID)) != 0) {
        hal_log_warn("IR data OEM_ID doesn't match expected value");
    }
    
    // 检查固定头
    if (memcmp(ir_data + 4, IR_HEADER, sizeof(IR_HEADER)) != 0) {
        hal_log_warn("IR data header doesn't match expected value");
    }

    uint8_t *data = (uint8_t*)ir_data + DATA_INDEX;
    data ++;
    
    // 解析Byte5
    new_status.timer_on_enabled = (*data & 0x10) != 0;
    new_status.display = (*data & 0x40) != 0;
    new_status.eco_mode = (*data & 0x80) != 0;
    new_status.power = (*data & 0x04) != 0;
    new_status.timer_off_enabled = (*data & 0x08) != 0;
    data++;
    
    // 解析Byte6
    new_status.health_mode = (*data & 0x10) != 0;
    new_status.strong_mode = (*data & 0x40) != 0;
    new_status.mode = (ac_mode_t)((*data) & 0x0F);
    data++;
    
    // 解析Byte7
    new_status.temp_compensation = (temp_compensation_t)((*data >> 4) & 0x0F);
    new_status.temperature = ((*data) & 0x0F) + 16;
    data++;
    
    // 解析Byte8
    new_status.swing_vertical = ((*data & 0x38) == 0x38); // bit0和bit7都为1
    new_status.human_sensing = (*data & 0x80) != 0;
    new_status.fan_level = (fan_speed_t)((*data) & 0x07);
    data++;
    
    // 解析Byte9
    uint8_t timer_off_data = *data;
    new_status.timer_off_minutes = ((timer_off_data << 4) | (timer_off_data >> 4));
    data++;
    
    // 解析Byte10
    uint8_t timer_on_data = *data;
    new_status.timer_on_minutes = ((timer_on_data << 4) | (timer_on_data >> 4));
    data++;
    
    // 解析Byte12
    new_status.self_cleaning = (*data & 0x40) != 0;
    new_status.auxiliary_heat = (*data & 0x80) != 0;
    new_status.swing_horizontal = (*data & 0x08) != 0;

    //wifi重置 - 需要ir_data[10]的bit1和ir_data[16]的bit5同时为1
    uint8_t wifi_reset_bit10 = ir_data[10] & 0x20;  // 检查bit5 (0x20 = 00100000)
    uint8_t wifi_reset_bit16 = ir_data[16] & 0x02;  // 检查bit2 (0x04 = 00000100)
    hal_log_info("WiFi Reset Debug: ir_data[10]=0x%02X (bit5=%s), ir_data[16]=0x%02X (bit2=%s)", 
                 ir_data[10], (wifi_reset_bit10 ? "1" : "0"),
                 ir_data[16], (wifi_reset_bit16 ? "1" : "0"));
    hal_log_info("WiFi Reset Result: %s", 
                 ((wifi_reset_bit10 && wifi_reset_bit16) ? "TRIGGERED" : "NOT TRIGGERED"));
    new_status.wifi_reset = (wifi_reset_bit10 && wifi_reset_bit16);

    if ((status->timer_on_enabled == false) && (new_status.timer_on_enabled == true)) {
        ac_set_delay_switch_create_time(true, AC_CREATE_TIMESTAMP_ON);
    } else if ((status->timer_on_enabled == true) && (new_status.timer_on_enabled == false)) {
        ac_set_delay_switch_create_time(false, AC_CREATE_TIMESTAMP_ON);
    }
    if ((status->timer_off_enabled == false) && (new_status.timer_off_enabled == true)) {
        ac_set_delay_switch_create_time(true, AC_CREATE_TIMESTAMP_OFF);
    } else if ((status->timer_off_enabled == true) && (new_status.timer_off_enabled == false)) {
        ac_set_delay_switch_create_time(false, AC_CREATE_TIMESTAMP_OFF);
    }

    memcpy(status, &new_status, sizeof(ac_status_t));
#if 1
    //打印 ac_status_t 所有字段
    hal_log_info("=== AC Status Debug Info ===");
    hal_log_info("Power: %s", new_status.power ? "ON" : "OFF");
    
    // 打印模式
    const char* mode_names[] = {"AUTO", "COOL", "DRY", "FAN", "HEAT"};
    hal_log_info("Mode: %s (%d)", 
                 (new_status.mode < AC_MODE_MAX) ? mode_names[new_status.mode] : "UNKNOWN", 
                 new_status.mode);
    
    hal_log_info("Temperature: %d°C", new_status.temperature);
    
    // 打印风扇速度
    const char* fan_names[] = {"AUTO", "SLEEP", "LOW", "MEDIUM", "RESERVED", "HIGH"};
    hal_log_info("Fan Speed: %s (%d)", 
                 (new_status.fan_level < FAN_MAX) ? fan_names[new_status.fan_level] : "UNKNOWN", 
                 new_status.fan_level);
    
    hal_log_info("Swing Vertical: %s", new_status.swing_vertical ? "ON" : "OFF");
    hal_log_info("Swing Horizontal: %s", new_status.swing_horizontal ? "ON" : "OFF");
    hal_log_info("ECO Mode: %s", new_status.eco_mode ? "ON" : "OFF");
    hal_log_info("Display: %s", new_status.display ? "ON" : "OFF");
    hal_log_info("Health Mode: %s", new_status.health_mode ? "ON" : "OFF");
    hal_log_info("Strong Mode: %s", new_status.strong_mode ? "ON" : "OFF");
    hal_log_info("Human Sensing: %s", new_status.human_sensing ? "ON" : "OFF");
    hal_log_info("Self Cleaning: %s", new_status.self_cleaning ? "ON" : "OFF");
    hal_log_info("Auxiliary Heat: %s", new_status.auxiliary_heat ? "ON" : "OFF");
    hal_log_info("Timer ON Enabled: %s", new_status.timer_on_enabled ? "YES" : "NO");
    hal_log_info("Timer OFF Enabled: %s", new_status.timer_off_enabled ? "YES" : "NO");
    hal_log_info("Timer ON Minutes: %d", new_status.timer_on_minutes);
    hal_log_info("Timer OFF Minutes: %d", new_status.timer_off_minutes);
    
    // 打印温度补偿
    const char* temp_comp_names[] = {"+2°C", "+1°C", "0°C", "-1°C", "-2°C"};
    hal_log_info("Temperature Compensation: %s (%d)", 
                 (new_status.temp_compensation < TEMP_COMPENSATION_MAX) ? 
                 temp_comp_names[new_status.temp_compensation] : "UNKNOWN", 
                 new_status.temp_compensation);
    
    hal_log_info("WiFi Reset: %s", new_status.wifi_reset ? "YES" : "NO");
    hal_log_info("=== End AC Status ===");
#endif
}

void ac_query_status(void)
{
    ac_send_protocol_data(ACTION_GET_STATUS, NULL, 0);
}

void ac_control_send(void)
{
    // 初始化延迟发送机制（如果尚未初始化）
    if (init_delayed_send_timer() != ESP_OK) {
        hal_log_err("Failed to initialize delayed send timer, falling back to immediate send");
        // 如果初始化失败，立即发送
        uint8_t ir_data[18] = {0};
        memcpy(ir_data, XFID, sizeof(XFID));
        ac_generate_ir_data(&current_status, &ir_data[4]);
        ac_send_protocol_data(ACTION_SET_STATUS, ir_data, sizeof(ir_data));
        return;
    }
    
    // 获取互斥锁
    if (xSemaphoreTake(send_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        // 停止当前运行的定时器（如果有）
        if (esp_timer_is_active(delayed_send_timer)) {
            esp_timer_stop(delayed_send_timer);
            hal_log_info("Stopped previous delayed send timer");
        }
        
        // 启动新的延迟发送定时器
        esp_err_t ret = esp_timer_start_once(delayed_send_timer, DELAY_SEND_TIMEOUT_MS * 1000);
        if (ret == ESP_OK) {
            // hal_log_info("Started delayed send timer (%d ms)", DELAY_SEND_TIMEOUT_MS);
        } else {
            hal_log_err("Failed to start delayed send timer: %s", esp_err_to_name(ret));
            // 如果定时器启动失败，立即发送
            ac_control_send_internal();
        }
        
        xSemaphoreGive(send_mutex);
    } else {
        hal_log_warn("Failed to acquire send mutex, skipping send request");
    }
}

void ac_control_param_send(ac_status_t *status)
{
    uint8_t ir_data[18] = {0};
    memcpy(ir_data, XFID, sizeof(XFID));
    ac_generate_ir_data(status, &ir_data[4]);
    ac_send_protocol_data(ACTION_SET_STATUS, ir_data, sizeof(ir_data));
}

void ac_send_protocol_data(uint16_t action_id, uint8_t *payload, size_t payload_len)
{   
    // 创建协议帧
    protocol_frame_t frame = {
        .header = PROTOCOL_HEADER,
        .version = PROTOCOL_VERSION,
        .action_id = action_id,
        .length = payload_len,
        .payload = payload,
        .checksum = 0
    };
    
    // 计算总帧长度: header(2) + version(2) + action_id(2) + length(2) + payload + checksum(1)
    uint16_t total_frame_len = 8 + frame.length + 1;
    uint8_t *frame_data = malloc(total_frame_len);
    if (frame_data == NULL) {
        hal_log_err("Failed to allocate memory for frame data");
        return;
    }
    
    // 构建完整的协议帧数据
    frame_data[0] = (frame.header >> 8) & 0xFF;
    frame_data[1] = frame.header & 0xFF;
    frame_data[2] = (frame.version >> 8) & 0xFF;
    frame_data[3] = frame.version & 0xFF;
    frame_data[4] = (frame.action_id >> 8) & 0xFF;
    frame_data[5] = frame.action_id & 0xFF;
    frame_data[6] = (frame.length >> 8) & 0xFF;
    frame_data[7] = frame.length & 0xFF;
    
    // 复制载荷数据
    if ((frame.payload != NULL) && (frame.length > 0)) {
        memcpy(frame_data + 8, frame.payload, frame.length);
    }
    
    // 计算校验和(不包括校验和字节本身)
    uint8_t checksum = calculate_checksum(frame_data, total_frame_len - 1);
    frame_data[total_frame_len - 1] = checksum;
    
    // hal_log_info("Sending AC status packet, total length: %d bytes", total_frame_len);
    hal_log_hex_info(frame_data, total_frame_len);
    
    // 通过UART发送数据
    if (uart_send_callback != NULL) {
        uart_send_callback(frame_data, total_frame_len);
    } else {
        hal_log_warn("UART send callback not registered");
    }
    
    free(frame_data);
}

void ac_generate_ir_data(const ac_status_t* status, uint8_t* ir_data) {
    if (status == NULL || ir_data == NULL) {
        return;
    }

    memset(ir_data, 0, 14);
    
    memcpy(ir_data, IR_HEADER, sizeof(IR_HEADER));
    
    // 设置Byte5
    if (status->timer_on_enabled) ir_data[5] |= 0x10;
    ir_data[5] |= 0x20;
    if (status->display) ir_data[5] |= 0x40;
    if (status->eco_mode) ir_data[5] |= 0x80;
    if (status->power) ir_data[5] |= 0x04;
    if (status->timer_off_enabled) ir_data[5] |= 0x08;
    
    // 设置Byte6
    if (status->health_mode) ir_data[6] |= 0x10;
    // WiFi重置位需要同时设置bit1和Byte12的bit5
    if (status->strong_mode) ir_data[6] |= 0x40;
    ir_data[6] |= (status->mode & 0x0F);
    
    // 设置Byte7
    ir_data[7] = (status->temp_compensation << 4) | (status->temperature - 16);
    
    // 设置Byte8
    if (status->swing_vertical) {
        ir_data[8] |= 0x38; // 设置bit0、1和bit7
    }
    if (status->human_sensing) ir_data[8] |= 0x80;
    ir_data[8] |= (status->fan_level & 0x07);
    
    // 设置Byte9
    ir_data[9] = (((status->timer_off_minutes / 10) << 4) | ((status->timer_off_minutes / 10) >> 4));
    
    // 设置Byte10
    ir_data[10] = (((status->timer_on_minutes / 10) << 4) | ((status->timer_on_minutes / 10) >> 4));
    
    // 设置Byte12
    if (status->self_cleaning) ir_data[12] |= 0x40;
    if (status->auxiliary_heat) ir_data[12] |= 0x80;
    // WiFi重置位需要同时设置Byte6的bit1和bit5
    if (status->swing_horizontal) ir_data[12] |= 0x08;
    
    // 计算校验和(Byte13)
    ir_data[13] = calculate_checksum(ir_data, 13);

#if 1
    //打印 ac_status_t 所有字段
    hal_log_info("=== AC Status Debug Info ===");
    hal_log_info("Power: %s", status->power ? "ON" : "OFF");
    
    // 打印模式
    const char* mode_names[] = {"AUTO", "COOL", "DRY", "FAN", "HEAT"};
    hal_log_info("Mode: %s (%d)", 
                 (status->mode < AC_MODE_MAX) ? mode_names[status->mode] : "UNKNOWN", 
                 status->mode);
    
    hal_log_info("Temperature: %d°C", status->temperature);
    
    // 打印风扇速度
    const char* fan_names[] = {"AUTO", "SLEEP", "LOW", "MEDIUM", "RESERVED", "HIGH"};
    hal_log_info("Fan Speed: %s (%d)", 
                 (status->fan_level < FAN_MAX) ? fan_names[status->fan_level] : "UNKNOWN", 
                 status->fan_level);
    
    hal_log_info("Swing Vertical: %s", status->swing_vertical ? "ON" : "OFF");
    hal_log_info("Swing Horizontal: %s", status->swing_horizontal ? "ON" : "OFF");
    hal_log_info("ECO Mode: %s", status->eco_mode ? "ON" : "OFF");
    hal_log_info("Display: %s", status->display ? "ON" : "OFF");
    hal_log_info("Health Mode: %s", status->health_mode ? "ON" : "OFF");
    hal_log_info("Strong Mode: %s", status->strong_mode ? "ON" : "OFF");
    hal_log_info("Human Sensing: %s", status->human_sensing ? "ON" : "OFF");
    hal_log_info("Self Cleaning: %s", status->self_cleaning ? "ON" : "OFF");
    hal_log_info("Auxiliary Heat: %s", status->auxiliary_heat ? "ON" : "OFF");
    hal_log_info("Timer ON Enabled: %s", status->timer_on_enabled ? "YES" : "NO");
    hal_log_info("Timer OFF Enabled: %s", status->timer_off_enabled ? "YES" : "NO");
    hal_log_info("Timer ON Minutes: %d", status->timer_on_minutes);
    hal_log_info("Timer OFF Minutes: %d", status->timer_off_minutes);
    
    // 打印温度补偿
    const char* temp_comp_names[] = {"+2°C", "+1°C", "0°C", "-1°C", "-2°C"};
    hal_log_info("Temperature Compensation: %s (%d)", 
                 (status->temp_compensation < TEMP_COMPENSATION_MAX) ? 
                 temp_comp_names[status->temp_compensation] : "UNKNOWN", 
                 status->temp_compensation);
    
    hal_log_info("WiFi Reset: %s", status->wifi_reset ? "YES" : "NO");
    hal_log_info("=== End AC Status ===");
#endif
}

void ac_control_buzzer(uint16_t buzzer_status)
{
    uint8_t data[2] = {0};
    data[0] = (buzzer_status >> 8) & 0xFF;
    data[1] = buzzer_status & 0xFF;
    ac_send_protocol_data(ACTION_CONTROL_BUZZER, data, sizeof(data));
}

// 0x8001
void ac_send_status_response(void)
{
    ac_send_protocol_data(ACTION_SEND_STATUS_RESPONSE, NULL, 0);
}

// 0x8005
void ac_get_led_response(void)
{
    uint16_t led_status = 0;
    //get wifi status
    led_status = wifi_get_connect_status();
    uint8_t data[2];
    data[0] = (led_status >> 8) & 0xFF;
    data[1] = led_status & 0xFF;
    ac_send_protocol_data(ACTION_GET_LED_RESPONSE, data, sizeof(data));
}

void ac_get_current_status(ac_status_t* status) {
    if (status != NULL) {
        memcpy(status, &current_status, sizeof(ac_status_t));
    }
}

error_code_t ac_set_status(const ac_status_t* new_status) {
    if (new_status == NULL) {
        return ERROR_INVALID_DATA;
    }
    
    if (new_status->temperature < 16 || new_status->temperature > 31) {
        return ERROR_INVALID_DATA;
    }
    
    memcpy(&current_status, new_status, sizeof(ac_status_t));

    // hal_log_info("AC status updated:");
    // hal_log_info("  Power: %s", current_status.power ? "ON" : "OFF");
    // hal_log_info("  Mode: %d", current_status.mode);
    // hal_log_info("  Temperature: %d", current_status.temperature);
    // hal_log_info("  Fan speed: %d", current_status.fan_level);
    // hal_log_info("  Swing V/H: %s/%s", 
    //          current_status.swing_vertical ? "ON" : "OFF",
    //          current_status.swing_horizontal ? "ON" : "OFF");
    
    return ERROR_NONE;
}

void register_uart_send_callback(uart_send_cb_t callback)
{
    uart_send_callback = callback;
}

// =====================================
// Bool字段的Getter和Setter函数实现
// =====================================

static void cmd_set_power(bool value) {
    current_status.power = value;
    hal_log_info("Power set to: %s", value ? "ON" : "OFF");
}

static void cmd_set_swing_vertical(bool value) {
    current_status.swing_vertical = value;
    hal_log_info("Vertical swing set to: %s", value ? "ON" : "OFF");
}

static void cmd_set_swing_horizontal(bool value) {
    current_status.swing_horizontal = value;
    hal_log_info("Horizontal swing set to: %s", value ? "ON" : "OFF");
}

static void cmd_set_eco_mode(bool value) {
    current_status.eco_mode = value;
    hal_log_info("ECO mode set to: %s", value ? "ON" : "OFF");
}

static void cmd_set_display(bool value) {
    current_status.display = value;
    hal_log_info("Display set to: %s", value ? "ON" : "OFF");
}

static void cmd_set_health_mode(bool value) {
    current_status.health_mode = value;
    hal_log_info("Health mode set to: %s", value ? "ON" : "OFF");
}

static void cmd_set_strong_mode(bool value) {
    current_status.strong_mode = value;
    hal_log_info("Strong mode set to: %s", value ? "ON" : "OFF");
}

static void cmd_set_human_sensing(bool value) {
    current_status.human_sensing = value;
    hal_log_info("Human sensing set to: %s", value ? "ON" : "OFF");
}

static void cmd_set_self_cleaning(bool value) {
    current_status.self_cleaning = value;
    hal_log_info("Self cleaning set to: %s", value ? "ON" : "OFF");
}

static void cmd_set_auxiliary_heat(bool value) {
    current_status.auxiliary_heat = value;
    hal_log_info("Auxiliary heat set to: %s", value ? "ON" : "OFF");
}

static void cmd_set_timer_on_enabled(bool value) {
    current_status.timer_on_enabled = value;
    hal_log_info("Timer ON enabled set to: %s", value ? "ON" : "OFF");
}

static void cmd_set_timer_off_enabled(bool value) {
    current_status.timer_off_enabled = value;
    hal_log_info("Timer OFF enabled set to: %s", value ? "ON" : "OFF");
}


typedef void (*command_handler_t)(bool value);


static const command_handler_t command_handlers[AC_CMD_MAX] = {
    [AC_CMD_POWER] = cmd_set_power,
    [AC_CMD_SWING_VERTICAL] = cmd_set_swing_vertical,
    [AC_CMD_SWING_HORIZONTAL] = cmd_set_swing_horizontal,
    [AC_CMD_ECO_MODE] = cmd_set_eco_mode,
    [AC_CMD_DISPLAY] = cmd_set_display,
    [AC_CMD_HEALTH_MODE] = cmd_set_health_mode,
    [AC_CMD_STRONG_MODE] = cmd_set_strong_mode,
    [AC_CMD_HUMAN_SENSING] = cmd_set_human_sensing,
    [AC_CMD_SELF_CLEANING] = cmd_set_self_cleaning,
    [AC_CMD_AUXILIARY_HEAT] = cmd_set_auxiliary_heat,
};

void ac_set_command_status(ac_command_type_t command, bool value)
{
    // 参数验证
    if (command >= AC_CMD_MAX) {
        hal_log_err("Invalid command type: %d", command);
        return;
    }
    
    // 检查函数指针是否有效
    if (command_handlers[command] == NULL) {
        hal_log_err("Command handler not implemented for command: %d", command);
        return;
    }
    
    // 调用对应的处理函数
    command_handlers[command](value);
}

static bool cmd_get_power(void) {
    return current_status.power;
}
static bool cmd_get_swing_vertical(void) {
    return current_status.swing_vertical;
}
static bool cmd_get_swing_horizontal(void) {
    return current_status.swing_horizontal;
}
static bool cmd_get_eco_mode(void) {
    return current_status.eco_mode;
}
static bool cmd_get_display(void) {
    return current_status.display;
}
static bool cmd_get_health_mode(void) {
    return current_status.health_mode;
}
static bool cmd_get_strong_mode(void) {
    return current_status.strong_mode;
}
static bool cmd_get_human_sensing(void) {
    return current_status.human_sensing;
}
static bool cmd_get_self_cleaning(void) {
    return current_status.self_cleaning;
}
static bool cmd_get_auxiliary_heat(void) {
    return current_status.auxiliary_heat;
}

typedef bool (*getter_handler_t)(void);

static const getter_handler_t getter_handlers[AC_CMD_MAX] = {
    [AC_CMD_POWER] = cmd_get_power,
    [AC_CMD_SWING_VERTICAL] = cmd_get_swing_vertical,
    [AC_CMD_SWING_HORIZONTAL] = cmd_get_swing_horizontal,
    [AC_CMD_ECO_MODE] = cmd_get_eco_mode,
    [AC_CMD_DISPLAY] = cmd_get_display,
    [AC_CMD_HEALTH_MODE] = cmd_get_health_mode,
    [AC_CMD_STRONG_MODE] = cmd_get_strong_mode,
    [AC_CMD_HUMAN_SENSING] = cmd_get_human_sensing,
    [AC_CMD_SELF_CLEANING] = cmd_get_self_cleaning,
    [AC_CMD_AUXILIARY_HEAT] = cmd_get_auxiliary_heat
};

/**
 * @brief 统一的空调状态获取接口
 * @param command 命令类型
 * @return bool 对应字段的状态值
 */
bool ac_get_command_status(ac_command_type_t command)
{
    // 参数验证
    if (command >= AC_CMD_MAX) {
        hal_log_err("Invalid command type for getter: %d", command);
        return false;
    }
    
    // 检查函数指针是否有效
    if (getter_handlers[command] == NULL) {
        hal_log_err("Getter handler not implemented for command: %d", command);
        return false;
    }
    
    // 调用对应的处理函数并返回结果
    return getter_handlers[command]();
}
void ac_control_scheduled_open(uint8_t time)
{
    if (time == 0) {
        current_status.timer_on_enabled = false;
        current_status.timer_on_minutes = 0;
    } else {
        current_status.timer_on_enabled = true;
        current_status.timer_on_minutes = time;
    }
}
void ac_control_scheduled_close(uint8_t time)
{
    if (time == 0) {
        current_status.timer_off_enabled = false;
        current_status.timer_off_minutes = 0;
    } else {
        current_status.timer_off_enabled = true;
        current_status.timer_off_minutes = time;
    }
}
void ac_set_temp_compensation(int value)
{
    hal_log_info("ac_set_temp_compensation:%d", value);
    current_status.temp_compensation = value;
}
void ac_set_mode(int value)
{
    hal_log_info("ac_set_mode:%d", value);
    if (value < AC_MODE_MAX) {
        current_status.mode = value;
    }
}
void ac_set_temperature(int value)
{
    hal_log_info("ac_set_temperature:%d", value);
    current_status.temperature = value;
}
void ac_set_fan_speed(int value)
{
    hal_log_info("ac_set_fan_speed:%d", value);
    current_status.fan_level = value;
}

#define timestamp_standard  1750208400      // 2025-06-18 09:00:00
void ac_set_delay_switch_create_time(bool enable, ac_create_timestamp_t type)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    hal_log_warn("create time: %ld", tv.tv_sec);
    if (tv.tv_sec < timestamp_standard) {
        return;
    }
    if (enable) {
        g_ac_timestamp[type].enable = true;
        g_ac_timestamp[type].create_timestamp = (uint32_t)tv.tv_sec;
    } else {
        g_ac_timestamp[type].enable = false;
        g_ac_timestamp[type].create_timestamp = 0;
    }
}

uint32_t ac_get_delay_switch_create_time(ac_create_timestamp_t type)
{
    if (type >= AC_CREATE_TIMESTAMP_MAX) {
        return 0;
    }
    if (g_ac_timestamp[type].enable == false) {
        return 0;
    }
    return g_ac_timestamp[type].create_timestamp;
}

// 清理延迟发送机制资源
void ac_delayed_send_cleanup(void)
{
    if (timer_initialized) {
        if (delayed_send_timer != NULL) {
            if (esp_timer_is_active(delayed_send_timer)) {
                esp_timer_stop(delayed_send_timer);
            }
            esp_timer_delete(delayed_send_timer);
            delayed_send_timer = NULL;
        }
        
        if (send_mutex != NULL) {
            vSemaphoreDelete(send_mutex);
            send_mutex = NULL;
        }
        
        timer_initialized = false;
        hal_log_info("Delayed send mechanism cleaned up");
    }
}
// 实际执行发送的内部函数
static void ac_control_send_internal(void)
{
    uint8_t ir_data[18] = {0};
    memcpy(ir_data, XFID, sizeof(XFID));
    ac_generate_ir_data(&current_status, &ir_data[4]);
    ac_send_protocol_data(ACTION_SET_STATUS, &ir_data, sizeof(ir_data));
    // hal_log_info("Delayed send executed");
}

// 定时器回调函数
static void delayed_send_timer_callback(void* arg)
{
    
    if (xSemaphoreTake(send_mutex, 0) == pdTRUE) {
        // hal_log_info("Delayed send timer expired, executing send");
        ac_control_send_internal();
        xSemaphoreGive(send_mutex);
    } else {
        hal_log_warn("Failed to acquire mutex in timer callback");
    }
}

// 初始化延迟发送机制
static esp_err_t init_delayed_send_timer(void)
{
    if (timer_initialized) {
        return ESP_OK;
    }
    
    // 创建互斥锁
    send_mutex = xSemaphoreCreateMutex();
    if (send_mutex == NULL) {
        hal_log_err("Failed to create send mutex");
        return ESP_ERR_NO_MEM;
    }
    
    // 创建定时器
    esp_timer_create_args_t timer_args = {
        .callback = delayed_send_timer_callback,
        .arg = NULL,
        .name = "ac_delayed_send"
    };
    
    esp_err_t ret = esp_timer_create(&timer_args, &delayed_send_timer);
    if (ret != ESP_OK) {
        hal_log_err("Failed to create delayed send timer: %s", esp_err_to_name(ret));
        vSemaphoreDelete(send_mutex);
        send_mutex = NULL;
        return ret;
    }
    
    timer_initialized = true;
    hal_log_info("Delayed send mechanism initialized successfully");
    return ESP_OK;
}

#include "object_model.h"
#include "xcp_client.h"
#include "xiot_protocol.h"
#define AC_CONTROL_SRV_SIZE     15
static void device_prop_notify(int siid, int piid, xiot_prop_val_t *val, ac_status_t *status)
{
    if (siid != AC_SRV_CONTROL) {
        return;
    }

    switch (piid) {
    case AC_PIID_POWER:
        val->u = status->power;
        val->type = XIOT_PROPERTY_TYPE_BOOL;
        break;
    case AC_PIID_MODE:
        val->u = status->mode;
        val->type = XIOT_PROPERTY_TYPE_UINT8;
        break;
    case AC_PIID_TARGET_TEMP:
        val->u = status->temperature;
        val->type = XIOT_PROPERTY_TYPE_UINT8;
        break;
    case AC_PIID_FAN_LEVEL:
        if (status->fan_level == FAN_AUTO) {
            val->u = 0;
            val->type = XIOT_PROPERTY_TYPE_UINT8;
        } else if (status->fan_level == FAN_LOW) {
            val->u = 1;
            val->type = XIOT_PROPERTY_TYPE_UINT8;
        } else if (status->fan_level == FAN_MIDDLE) {
            val->u = 2;
            val->type = XIOT_PROPERTY_TYPE_UINT8;
        } else if (status->fan_level == FAN_HIGH) {
            val->u = 3;
            val->type = XIOT_PROPERTY_TYPE_UINT8;
        } else {
            val->u = 0;
            val->type = XIOT_PROPERTY_TYPE_UINT8;
        }
        break;
    case AC_PIID_FAN_HORI:
        val->u = status->swing_horizontal;
        val->type = XIOT_PROPERTY_TYPE_BOOL;
        break;
    case AC_PIID_FAN_VERT:
        val->u = status->swing_vertical;
        val->type = XIOT_PROPERTY_TYPE_BOOL;
        break;
    case AC_PIID_STRONG:
        val->u = status->strong_mode;
        val->type = XIOT_PROPERTY_TYPE_BOOL;
        break;
    case AC_PIID_SLEEP:
        if (status->fan_level != FAN_SLEEP_ON) {
            val->u = 0;
            val->type = XIOT_PROPERTY_TYPE_BOOL;
        } else {
            val->u = status->fan_level;
            val->type = XIOT_PROPERTY_TYPE_BOOL;
        }
        break;
    case AC_PIID_ECO:
        val->u = status->eco_mode;
        val->type = XIOT_PROPERTY_TYPE_BOOL;
        break;
    case AC_PIID_SAN:
        val->u = status->health_mode;
        val->type = XIOT_PROPERTY_TYPE_BOOL;
        break;
    case AC_PIID_HEAT:
        val->u = status->auxiliary_heat;
        val->type = XIOT_PROPERTY_TYPE_BOOL;
        break;
    case AC_PIID_DELAY_ON:
        val->u = status->timer_on_minutes;
        val->type = XIOT_PROPERTY_TYPE_UINT16;
        break;
    case AC_PIID_DELAY_ON_CREATE_TIME:
        val->u = ac_get_delay_switch_create_time(AC_CREATE_TIMESTAMP_ON);
        val->type = XIOT_PROPERTY_TYPE_UINT32;
        break;
    case AC_PIID_DELAY_OFF:
        val->u = status->timer_off_minutes;
        val->type = XIOT_PROPERTY_TYPE_UINT16;
        break;
    case AC_PIID_DELAY_OFF_CREATE_TIME:
        val->u = ac_get_delay_switch_create_time(AC_CREATE_TIMESTAMP_OFF);
        val->type = XIOT_PROPERTY_TYPE_UINT32;
        break;
    case AC_PIID_EXCEPTION:
        val->u = 0;
        val->type = XIOT_PROPERTY_TYPE_UINT16;
        break;
    default:
        break;    
    }
}
static void ac_control_property_change_message(void *param)
{
    xiot_prop_info_t info[AC_CONTROL_SRV_SIZE];
    xiot_prop_val_t *val = calloc(AC_CONTROL_SRV_SIZE, sizeof(xiot_prop_val_t));
    for (int i = 0; i < AC_CONTROL_SRV_SIZE; i++) {
        info[i].did = global_did_get();
        info[i].siid = AC_SRV_CONTROL;
        info[i].piid = i + 1;
        device_prop_notify(info[i].siid, info[i].piid, &val[i], &current_status);
    }

    hal_log_warn(" %u", val[12].u);
    if (get_xcp_client_ctx() == NULL) {
        return;
    }
    char ids[21];
    xcp_client_get_packet_id(get_xcp_client_ctx(), ids);
    cJSON *result = xiot_property_change_message_create(ids, info, val, AC_CONTROL_SRV_SIZE);
    xcp_client_send(get_xcp_client_ctx(), result);
    free(val);
    cJSON_Delete(result);
}