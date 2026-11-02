/*
 * iot_service.h — IoT 控制云服务（xiot / xcp_client）。
 * 管理物模型属性与事件、OTA、定时器和下载，响应
 * APP_EVT_CLOUD_CONNECT 并上报 APP_EVT_IOT_CLOUD_*。
 */

#pragma once

#include <stdbool.h>
#include "app_service.h"

#ifdef __cplusplus
extern "C"
{
#endif

    /**
     * @brief 获取用于注册的服务描述符。
     * @return 指向静态描述符的非空指针
     */
    const app_service_t *iot_service(void);

    /**
     * @brief 暂停或恢复 XIOT 控制云。
     * @param[in] suspended true：等待连接任务退出并停止客户端线程；
     *                       false：通过统一云连接事件异步重启客户端。
     * @return ESP_OK：暂停完成或恢复事件投递成功；ESP_ERR_TIMEOUT：连接任务未及时退出；
     *         其他错误码：恢复事件投递失败。
     * @note 恢复成功只表示事件已投递，不表示控制云已连接。
     */
    esp_err_t iot_service_set_suspended(bool suspended);

    /**
     * @brief 判断声学测试是否允许进入资源占用阶段。
     * @return true：ESP32、US673 和外部 MCU OTA 全部空闲；false：至少一类 OTA 正在运行。
     */
    bool iot_service_allows_audio_test(void);

    /**
     * @brief 注册声学测试活动态查询函数，供 OTA 入口执行反向互斥。
     * @param[in] active 声学测试活动态查询函数；传入 NULL 表示取消注册。
     * @return 无返回值。
     */
    void iot_service_set_audio_test_guard(bool (*active)(void));

    /**
     * @brief 查询声学测试是否已进入资源占用阶段。
     * @return true：声学测试处于活动状态；false：声学测试未活动或查询函数未注册。
     */
    bool iot_service_audio_test_active(void);

    /**
     * @brief 禁用最近触发的闹钟，阻止其后续周期继续触发。
     * @return ESP_OK：闹钟已写入 Flash 并禁用；
     *         ESP_ERR_INVALID_STATE：尚无已触发闹钟；其他值：写入 Flash 失败。
     * @note 已经提交的本次铃声或TTS不会被打断，将自然播放结束。
     * @note 必须在任务上下文调用；按键中断应先投递事件，不得在ISR中直接调用。
     */
    esp_err_t iot_service_stop_alarm(void);

#ifdef __cplusplus
}
#endif
