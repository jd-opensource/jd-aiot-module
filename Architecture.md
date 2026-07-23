# 架构说明

joyinside ESP32-S3 固件 —— clean-room 重写。本文是全局地图:固件如何分层、四大框架支柱、以及"已做 vs 待做"。遵循 `docs/rules/` 里的乐鑫 ESP-IDF / ESP-ADF 规范。

## 目标

把旧固件 `temp_code/`(ESP32-S3 + US673 语音协处理芯片,AI 对话 + 有声书)重写为可读、解耦、稳定的代码,建立清晰的**内存标杆**与**任务标准**——为后续低功耗(esp_pm / light-sleep)打底。US673/CIAS 等敏感路径的**行为 1:1 保真**;结构、命名、内存与任务接线彻底重做。

## 分层

```
main/app_main.c        上电 + 注册服务 + 运行
      |
app_system             系统状态机 + 启动编排(本身是一个 service)
      |
services               svc_dev_info · svc_wifi · svc_at_uart · svc_audio
      |
app_core (框架)         app_event · app_service · app_task · app_mem · app_err · app_runtime
      |
drivers                drv_us673 (CIAS/UART2) · drv_at_uart (AT 控制面/UART1)
      |
components (复用)       joyinside_util (kv/timer/mutex/time/err) · joyinside_log · wifi_manager · uthash
      |
ESP-IDF
```

铁律:服务之间**绝不直接调用**,只经事件总线 `app_event` 通信;驱动只依赖 `app_core`,绝不依赖服务或其它域(行为由拥有者通过回调注入)。

## 四大框架支柱(`components/app_core`)

### app_mem —— 内存标杆
三个命名分配器,在调用点表明意图:`app_mem_alloc`(内部 RAM,小控制结构)、`app_mem_alloc_psram`(大/批量/JSON/媒体)、`app_mem_alloc_dma`(外设 DMA)。`app_mem_free` 不分档通用。纪律:一个对象及其拥有的字符串放同一档;每个结构一个 `*_destroy()`;alloc/free 对称。大常驻缓冲经 `app_mem_pool_register` 登记,便于审计与低功耗回收。详见 `app_mem.h`。

### app_task —— 任务标准
所有任务经 `app_task_create(spec)` 创建。每个任务的优先级、核绑定、栈大小集中在 `app_task_prio.h` 一处命名——全系统调度一目了然,根治旧代码"15 处分散 xTaskCreate"的问题。保留承重不变量:`BOOK(4) < WS_CLIENT(5)`;CIAS RX/TX 绑定 core 1。

### app_event —— 事件总线
自实现的多订阅者总线:一个 FreeRTOS 队列喂给主控制任务上的分发循环;同一 topic 可多服务订阅。Topic 即 `app_event_id_t` 枚举。回调内**不得阻塞**(重活甩到服务自己的任务)。

### app_service —— 服务注册表 + 生命周期
每个域实现 `init/start/stop/deinit`。app 注册服务,`app_runtime` 按序拉起。`stop`/`deinit` 就是统一的低功耗 / 拆卸钩子。

## 驱动

### drv_us673 —— US673 语音协处理芯片(CIAS over UART2,1 Mbps)
旧 `cias_uart_codec.c` 的**忠实移植**:单写者 TX 队列、两侧 bound-check 的帧解析、统一播放状态机(提示音 / 云 TTS / 有声书仲裁)、2MB PSRAM 播放 ring + US673 GET 拉取模型、提示音播放、半双工上行门、drain 看门狗、US673 电源(IO9)。跨域耦合已去除:会话判定(是否在对话?全双工?麦是否开?)与通知(唤醒、上行就绪、答复播完)由拥有者经 `drv_us673_config_t` 回调注入。**本轮未移植**(留后续):factory 放音、US673 LOTA 桥接、OTA 帧转发、record 上行消费端。

### drv_at_uart —— 模组/MCU 控制通道(AT 帧 over UART1,115200)
旧 `uart_handler.c` 传输层的**忠实移植**:"AT" 分帧、带重同步的环形缓冲重组、请求-应答匹配、带应答等待的 TX 任务。命令语义经 `async_cb` 注入(依赖倒置)。**修复了旧代码 lost-notify-handle 的 bug**(句柄从 `app_task_create` 取回保存)。**未移植**:XMODEM 传输、USB-Serial-JTAG 命令镜像、完整 `protocol.c` 命令表 + IoT spec。

## 服务

- svc_dev_info —— NVS 身份 + 配网校验;`INFO_CHECK` 时投递启动分支(`WIFI_CONNECT_START` / `BLE_START` / 等待)。
- svc_wifi —— 封装 `wifi_manager`(已解耦:用 `wifi_manager_set_event_cb` 取代其内部 event-post);`WIFI_CONNECT_START` 时连接,拿到 IP 投递 `NET_READY`。
- svc_at_uart —— 拥有 `drv_at_uart`;打日志(未来命令表的分发接缝)。
- svc_audio —— 拥有 `drv_us673`;唤醒转成 `APP_EVT_WAKEUP`,spine 事件时放提示音。

## 启动主干

```
app_main: 上电 5V(IO8) -> app_runtime_init(kv, event, timer)
        -> 注册服务 -> app_runtime_run(init_all, start_all, 事件循环)
app_system.start 投递 INFO_CHECK
  svc_dev_info -> WIFI_CONNECT_START -> svc_wifi 连接;svc_audio 放提示音
  svc_wifi 拿到 IP -> NET_READY -> app_system -> CLOUD_CONNECT(云:后续轮次)
```

## 现状

已实现且编译绿(`idf.py build` -> `Project build complete.`,`-Wall -Werror` 净):app_core、app_system、svc_dev_info、svc_wifi、svc_at_uart、svc_audio、drv_us673(提示音路径 + 仲裁)、drv_at_uart(传输)。

留后续轮次:云层(AI 对话 WS + IoT/xiot 控制 + 鉴权)、有声书、OTA、BLE 配网、record 上行音频管道、AT 命令表(protocol.c)+ IoT spec、factory 放音、US673 LOTA。

未上板验证(本会话无板);验证终点为编译绿 + 评审。行为验证待上板。

## 构建

工程根目录,每次调用先 dot-source IDF 环境:

```
. 'C:\Espressif\tools\Microsoft.v5.5.4.PowerShell_profile.ps1'; idf.py build
```

或用 `/build`、`/flash`、`/monitor` skill。
