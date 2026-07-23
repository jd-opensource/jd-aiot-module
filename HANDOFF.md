# 交接文档(HANDOFF)

给新会话接手用。**先读这份 + `Architecture.md` + memory `project-state`,不必回放旧对话。**

## 一句话

把旧固件 `temp_code/`(ESP32-S3 + US673 语音芯片,AI 对话 + 有声书)在本工程根做 clean-room 重写。架构与四大支柱见 `Architecture.md`。

## 三条已定死的决策

1. **落点**:`D:\Work\joyinside_demo\` 根目录**就是** ESP-IDF 工程(不建子目录)。`temp_code/` 是旧代码,**只作重写参照,已 gitignore,全部重写完后删除**——不要改它。
2. **里程碑**:分阶段推进,每阶段一道 `idf.py build` 编译门,始终保持绿。
3. **行为等价**:CIAS 播放仲裁 / US673 协议 / 半双工抑制等敏感区**逐条 1:1 保真**,其余干净重实现。**无板**,验证终点 = 编译绿 + 评审,行为上板后再验。

## 语言规范(重要)

**所有文档、给用户的正文一律简体中文**;只有**代码注释、标识符、命令、专有名词**用英文。严禁日语。

## 编码规范

严格遵循 `temp_code/docs/rules/` 的乐鑫规范:`c-coding-style`(段序/对齐/switch/日志格式/120 列/赋值单空格)、`api-design-rules`(不透明句柄 / create-destroy 配对 / esp_err_t 统一 / 线程安全契约)、`c-code-review`(**`.c` 内禁函数注释**、错误路径必有一条 `ESP_LOGE/W`、`@return` 对齐)、`dev-guidelines`(SOLID / 无魔数 / 无可变全局 / 优先 IDF 原生件)。

## 架构铁律(写新代码必须守)

- 新代码统一 `esp_err_t` 返回;分配走 `app_mem_*`(内部/psram/dma 三档);建任务走 `app_task_create` + `app_task_prio.h` 命名常量。
- **服务之间绝不直接调用**,只经 `app_event`(多订阅者总线,topic = `app_event_id_t`)收发;回调内不得阻塞。
- **驱动只依赖 `app_core`**,不依赖服务/其它域——跨域行为用回调 config 注入(见 `drv_us673_config_t` / `drv_at_uart` 的 `async_cb` 范式)。
- 新域 = 一个 service(`init/start/stop/deinit`),在 `main/app_main.c` 注册。

## 当前状态:阶段 0-3 全绿

已建组件(全部编译链接通过、`-Wall -Werror` 净):
```
components/app_core      # app_event/app_service/app_task(+app_task_prio.h)/app_mem/app_err/app_runtime
components/app_system    # 系统状态机(service)
components/svc_dev_info  # KV 身份 + 配网校验
components/svc_wifi      # 封装 wifi_manager
components/svc_at_uart   # 拥有 drv_at_uart
components/svc_audio     # 拥有 drv_us673
components/drv_us673     # CIAS/UART2 忠实移植(提示音+仲裁,见下"未移植")
components/drv_at_uart   # AT/UART1 传输忠实移植(见下"未移植")
components/{joyinside_util,joyinside_log,uthash,wifi_manager}  # 复用件
main/app_main.c          # 上电+注册4服务+跑
```

## 构建 / 验证

```
. 'C:\Espressif\tools\Microsoft.v5.5.4.PowerShell_profile.ps1'; idf.py build
```
成功标志 `Project build complete.`,给 600000ms 超时。或 `/build` skill。主机单测跑不了(无 host toolchain),烧板需硬件(当前无板)。

## 未移植 / 下一步 roadmap

**已建驱动里刻意跳过的部分**:
- drv_us673:factory 放音、US673 LOTA 串口透传桥接、OTA 帧(0x05xx)转发、record 上行消费端。
- drv_at_uart:XMODEM 传输、USB-Serial-JTAG 命令镜像、**完整 `protocol.c` 命令表 + `spec_protocol.c` IoT 物模型**。

**尚未开工的域**:云层(AI 对话 WS = `joyinside_ai_cloud/`;IoT 控制 = `xiot_cloud/`;含 jwt/hmac/botid 鉴权)、有声书(`joyinside_book.c`)、OTA(`joyinside_ota` + `cias_ota.c`)、BLE 配网(`ble.c`/`nimble_app`)。

**建议下一轮切入点**(二选一):
- A) **补全 AT 命令表**:把 `temp_code/main/uart_protocol/protocol.c` 的 `protocol_msg_process_table[]` 移到 svc_at_uart 的分发,处理本地命令(版本/PID/MAC/音量/状态/复位),自包含、不依赖云。
- B) **云层**:先 `svc_iot_cloud` 或 `svc_ai_cloud`,把 record 上行管道接上 drv_us673 的 `recv_encode` + `on_uplink_ready` 回调。

## 移植方法(照此做)

对敏感区:读 `temp_code` 对应源码 → 保结构/状态机/锁序/时序/协议字节**逐条保真** → 只重做命名/内存/任务/日志/头文件契约 → 跨域 extern 换回调。参照源路径:
- CIAS:`temp_code/main/uart_protocol/cias_uart_codec.{c,h}`
- AT 控制面:`temp_code/main/uart_protocol/{uart_handler,protocol,spec_protocol}.c`
- 云:`temp_code/main/joyinside_ai_cloud/`、`temp_code/main/xiot_cloud/`
- 有声书:`temp_code/main/joyinside_ai_cloud/joyinside_book.c`
结构/调用关系用 codegraph;行为坑看知识库 `D:\Work\knowledge-base\projects\joyinside-esp32s3-tk\lessons.md`(顶部触发表,按需读)。

## 已知坑(本轮踩过,别再踩)

- 复用件 `wifi_manager` 原依赖 `state.h` + `joyinside_event` + `ntp_init`——已改成 `wifi_manager_set_event_cb` 回调解耦、删掉那三个依赖。其它复用件若也反向依赖 main/,同法处理。
- `app_event` 已是**自实现多订阅者**总线(不再包 joyinside_event);多个服务订阅同一 topic 没问题。
- `xTaskCreate*WithCaps` / `xQueueCreateWithCaps` 需 `#include "freertos/idf_additions.h"`。
- `-Werror` 严格:别写 `frame[idx++] = f(frame, idx)` 这类未定序表达式;组件 CMakeLists 的 REQUIRES 要把"公开头里 include 的组件"列为 public REQUIRES(如 wifi_manager 暴露 esp_wifi.h → REQUIRES esp_wifi)。
- 真 bug 待修(移植 BLE 时):`temp_code` 的 `nimble_app/ble_message.c:134` malloc 只分配一个指针大小却按 piid_count 写入 → 堆溢出。

## 连续性载体

- memory `project-state`(本工程 memory 目录)= 决策 + 进度,最新。
- `Architecture.md`(根)= 架构地图。
- 计划文件 `hazy-twirling-rain.md`(会话 plan 目录)= 原始方案(落点写的 firmware/,实际已改根目录,以本文件为准)。
