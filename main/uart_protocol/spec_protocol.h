#ifndef __SPEC_PROTOCOL_H__
#define __SPEC_PROTOCOL_H__

#include "xiot_protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

void protocol_result_release(void *user_data);

void protocol_prop_change_rsp(uint8_t result);

void protocol_prop_change(uint8_t *payload, uint16_t payload_len, void *user_data);

void protocol_event_notify_rsp(uint8_t result);

void protocol_event_notify(uint8_t *payload, uint16_t payload_len, void *user_data);

void protocol_prop_notify_rsp(uint8_t result);

void protocol_prop_notify(uint8_t *payload, uint16_t payload_len, void *user_data);

void protocol_req_notify_all();

void protocol_req_notify_all_resp_cb(uint8_t *payload, uint16_t payload_len, void *user_data);

void protocol_prop_read_rsp_cb(uint8_t *payload, uint16_t payload_len, void *user_data);

/**
 * @brief 模组端(本地)已处理完成的属性结果集
 *
 * 由调用方(cloud 层)在本地处理属性后填充，随 MCU 请求一起传入
 * protocol_prop_read() / protocol_prop_write()，待 MCU 回复后与 MCU 结果
 * 合并为一条结果上报云端。
 */
typedef struct {
    int                 cnt;      /*!< 本地已处理的属性数量，为 0 表示无本地结果 */
    xiot_prop_info_t   *infos;    /*!< 本地已处理的属性标识数组 */
    xiot_prop_result_t *results;  /*!< 与 infos 平行的本地处理结果数组 */
} xiot_prop_local_result_t;

/**
 * @brief 将需要 MCU 处理的属性读取请求转发到串口
 *
 * 本函数只负责 MCU 侧的组包、发送与结果合并上报，不做任何模组端本地属性处理。
 *
 * @param[in] id                云端请求 id
 * @param[in] read_prop_params  需要 MCU 处理的属性集合(调用方已过滤本地属性)
 * @param[in] local_result      模组端已处理完成的结果，可为 NULL
 */
void protocol_prop_read(const char *id, xiot_query_read_prop_params_t *read_prop_params,
                        const xiot_prop_local_result_t *local_result);

void protocol_prop_write_rsp_cb(uint8_t *payload, uint16_t payload_len, void *user_data);

/**
 * @brief 将需要 MCU 处理的属性写入请求转发到串口
 *
 * 本函数只负责 MCU 侧的组包、发送与结果合并上报，不做任何模组端本地属性处理。
 *
 * @param[in] id                 云端请求 id
 * @param[in] write_prop_params  需要 MCU 处理的属性集合(调用方已过滤本地属性)
 * @param[in] local_result       模组端已处理完成的结果，可为 NULL
 */
void protocol_prop_write(const char *id, xiot_query_write_prop_params_t *write_prop_params,
                         const xiot_prop_local_result_t *local_result);

void protocol_invoke_action_rsp_cb(uint8_t *payload, uint16_t payload_len, void *user_data);

void protocol_invoke_action(const char *id, xiot_query_action_params_t *action_in);

#ifdef __cplusplus
}
#endif




#endif