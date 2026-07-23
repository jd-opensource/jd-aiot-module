# 交接文档(HANDOFF)

给新会话接手用。**先读这份 + `Architecture.md` + memory `project-state`,不必回放旧对话。**

## 一句话

把旧固件 `temp_code/`(ESP32-S3 + US673 语音芯片,AI 对话 + 有声书)在本工程根做 clean-room 重写。架构与四大支柱见 `Architecture.md`。

## 三条已定死的决策

1. **落点**:`D:\Work\joyinside_demo\` 根目录**就是** ESP-IDF 工程(不建子目录)。`temp_code/` 是旧代码,**只作重写参照,已 gitignore,全部重写完后删除**——不要改它。
2. **里程碑**:分阶段推进,每阶段一道 `idf.py build` 编译门,始终保持绿。
3. **行为等价**:CIAS 播放仲裁 / US673 协议 / 半双工抑制等敏感区**逐条 1:1 保真**,其余干净重实现。**现已有真板**(此前"无板"已过时),验证终点仍是每阶段 `idf.py build` 绿 + 评审,但联网/AT/启动时序等已可上板实测(见"当前状态")。

## 语言规范(重要)

**所有文档、给用户的正文一律简体中文**;只有**代码注释、标识符、命令、专有名词**用英文。严禁日语。

## 编码规范

严格遵循 `temp_code/docs/rules/` 的乐鑫规范:`c-coding-style`(段序/对齐/switch/日志格式/120 列/赋值单空格)、`api-design-rules`(不透明句柄 / create-destroy 配对 / esp_err_t 统一 / 线程安全契约)、`c-code-review`(**`.c` 内禁函数注释**、错误路径必有一条 `ESP_LOGE/W`、`@return` 对齐)、`dev-guidelines`(SOLID / 无魔数 / 无可变全局 / 优先 IDF 原生件)。

## 架构铁律(写新代码必须守)

- 新代码统一 `esp_err_t` 返回;分配走 `app_mem_*`(内部/psram/dma 三档);建任务走 `app_task_create` + `app_task_prio.h` 命名常量。
- **服务之间绝不直接调用**,只经 `app_event`(多订阅者总线,topic = `app_event_id_t`)收发;回调内不得阻塞。
- **驱动只依赖 `app_core`**,不依赖服务/其它域——跨域行为用回调 config 注入(见 `drv_us673_config_t` / `drv_at_uart` 的 `async_cb` 范式)。
- 新域 = 一个 service(`init/start/stop/deinit`),在 `main/app_main.c` 注册。

## 当前状态:基线已提交,真板启动主干验证通过

git `master` 首个基线提交 **`28932ac`**(基线之后的改动**尚未 commit**,在工作区)。**真板已到位并验证**(此前文档写的"无板"已过时):启动→7 服务注册→US673 ready→WiFi+DHCP→状态机走到 `CLOUD_NOT_CONNECTED` 全部正常;**AT 命令链已真板端到端验证**——PC 经原生 USB(303A COM口)发 `41 54 00 01 01 01 00 00 98`(0x0101 READ_MAC)→ 固件执行 `handle_read_mac` → 回 `..81 01..MAC..`,round-trip 正确。USB-JTAG 镜像 install **成功**(log 有 `USB-JTAG command mirror up`),不用接 UART1 串口板。

**已建组件(编译绿、`-Wall -Werror` 净)**:app_core(app_event/app_service/app_task+app_task_prio.h/app_mem/app_err/app_runtime)、app_system、svc_dev_info、svc_wifi、svc_at_uart(+`at_commands` 命令表)、svc_audio、**svc_ai_cloud**(骨架 + ai_auth/ai_crypto/ai_ws_params/http_util)、**svc_iot_cloud**(骨架)、drv_us673、drv_at_uart(+USB-JTAG 命令镜像)、复用件{joyinside_util,joyinside_log,uthash,wifi_manager}。main/app_main.c 注册 7 服务。

**基线之后本轮新增(未 commit)**:
- **A 层 AT 命令表**(`svc_at_uart/src/at_commands.{c,h}`):MAC/时间/版本(esp_app_get_description)/状态/PID读写(BE 打包保真+失败回滚)/复位/音量(存KV+发 APP_EVT_VOLUME_CHANGED→svc_audio 下发US673)/音色(桩)。对话/音频/TTS 命令归 B;Factory/IoT-spec/US673透传更后。
- **B1 鉴权链**(`svc_ai_cloud/src/ai_auth.c`):HMAC签名→POST /auth/getToken→POST /device/register 拿 botid 存 KV。导出 `ai_auth_ensure_botid()`。
- **B2 地基**:`ai_crypto`(共享 HMAC-MD5 签名+MD5)+ `ai_ws_params`(WS 认证 URL 生成)。
- **B2 WS 连接主体**(`svc_ai_cloud/src/ai_ws_client.{c,h}` + `svc_ai_cloud.c` 接线):`esp_websocket_client`(1.6.0 托管件,`components/svc_ai_cloud/idf_component.yml` 声明)。`on_cloud_connect`(总线回调,不阻塞)起瞬时 `connect_task`→`ai_auth_ensure_botid()`(阻塞 HTTPS,故必须在任务里)→`ai_ws_client_connect()`(读 KV 凭据→`ai_ws_generate_auth_params` 拼签名 URL `wss://joyinside.jd.com/soulmate/voiceCall/v4`→set_uri→start)。ws_cfg 九字段逐条保真旧 joyinside.c:1025(prio5/stack6K/buffer16K/ping15s/pingpong60s/disable_pingpong_discon=false/**disable_auto_reconnect=true**/network_timeout5000/crt_bundle)。event handler 把链路状态 post 到总线:CONNECTED→`APP_EVT_AI_CLOUD_CONNECTED`;DISCONNECTED/CLOSED/FINISH(故意合流)→`AI_CLOUD_DISCONNECTED`;ERROR→`AI_CLOUD_ERROR`;DATA→B2b 桩。去重守卫 `ai_ws_client_is_active()`(start 成功→true,终态事件→false)∪ `s_connecting`(护前置窗口)无缝覆盖全程。**编译绿**;`APP_EVT_CLOUD_CONNECT` 由 app_system 在 NET_READY 后投递,故此链路可上板端到端实测(需设备已配 accessKey/vendorid/DID)。
- **USB-Serial-JTAG 命令镜像**(drv_at_uart):PC 经原生 USB(303A)发 AT 命令帧→与 UART1 共用解析+dispatch,回包镜像回 USB;免接 UART1 串口板。**真板已验证可用**(sdkconfig 是 UART0 主 console + USB-JTAG secondary,driver install 成功、RX 正常)。DTR/RTS 对原生 USB-JTAG 的 RX 无影响。

**串口工具**:`tools/serial_monitor/`(双击 `串口监视器.vbs` 或 `run.ps1`)。看 log + 发命令(带 checksum、预设 `commands.json`),PROJECT_ROOT 自动指向工程根,Build/Flash 按钮直接可用。**已加两项(2026-07-23,工作区未 commit)**:①RX 侧 AT 帧解复用——同一条 USB 流里文本 log 照旧、二进制 AT 回包按帧签名+校验和抽出来显示成 `DEV-RX>` 行(否则回包无换行会被行缓冲吞掉,看着像"发命令没回应");②回包解读数据驱动——`commands.json` 每条命令可加 `fmt` 字段(`str`/`u8`/`u16`/`u32`/`status`/`raw`,缺省 auto),回包字=请求字|0x8000,显示成命令名+解读值(如 `0x8102 获取时间 = 1784794319`)。**加新命令的回包格式只改 commands.json,不用改 py。** 改了 `.py`/`.json` 需重开工具;若用 `build_exe.bat` 打的 exe 则要重打。

## 构建 / 验证

```
. 'C:\Espressif\tools\Microsoft.v5.5.4.PowerShell_profile.ps1'; idf.py build
```
成功标志 `Project build complete.`,给 600000ms 超时。或 `/build` skill。主机单测跑不了(无 host toolchain),烧板需硬件(当前无板)。

## 未移植 / 下一步 roadmap

**下一步 = B2b 会话状态机 + 重连消费者**(承接已建的 WS 连接主体):
- **闭合重连悬空点(优先)**:WS 连接主体 `disable_auto_reconnect=true`(忠实旧码,旧重连由 main.c `schedule_reconnect` 管),event handler 已把 `APP_EVT_AI_CLOUD_DISCONNECTED` 投上总线,但 **clean-room 侧目前无任何模块订阅它** → 现状=掉线后链路静默不复活(正是 lessons #7『挂机久播像死机』的成因链)。B2b/重连切片必须订阅 DISCONNECTED 并接一个重连调度(退避有据),否则真板一旦掉线就再不上云。去重守卫已就绪(`ai_ws_client_is_active()`),重连派发者反复 post `CLOUD_CONNECT` 不会重复 spawn。
- **会话状态机**(joyinside.c ~1099 行):`joyinside_ws_data_process`(现为 `ai_ws_client.c` 的 DATA 桩)解析服务端事件,ASR/TTS/打断/退出/chat_ready 门控。**命中 lessons #4/5/6/7/15 时序坑,逐条对照**。参照源 `temp_code/main/joyinside_ai_cloud/joyinside.c`。

**其后**:B3 opus 音频上下行 + record 上行管道(接 drv_us673 `recv_encode`+`on_uplink_ready`;send task/audio_message 属此片)、B4 有声书(`joyinside_book.c`)、B5 xiot 物模型(`xiot_cloud/`,基于 xcp_client)+ OTA/资源/定时器。

**更后(各驱动/命令的跳过项)**:drv_us673 factory 放音/US673 LOTA 桥接/OTA 帧转发;drv_at_uart XMODEM;AT 命令表的 Factory(0x0Fxx)/IoT spec(0x03xx)/US673 透传(0x0F0B);OTA(`cias_ota.c`)、BLE 配网(`nimble_app`,**注意 `ble_message.c:134` malloc 堆溢出真 bug**)。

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
- **AT 回包"没反应"多半不是固件**:AT 回包是二进制帧、不带换行,旧版串口工具按行显示会把它吞掉,看着像没执行——已在工具侧修(RX 帧解复用)。要确认固件是否真执行,看回包 hex 或 log,别只看工具行显示。无 GUI 时最快的验证途径:用系统 Python(监视器所用 Python313,带 pyserial)直接开 COM 口 `write(bytes.fromhex(...))` + 读回包。
- **构建**:用 PowerShell 工具跑 `idf.py build` 前务必 `Set-Location 'D:\Work\joyinside_demo'`——cwd 会漂移,不在工程根会误把子目录当 project dir 报 "CMakeLists.txt not found"。
- **待处理小尾巴**:①`READ_VERSION`(0x0103)现回 IDF 默认 `"1"`(顶层 CMakeLists 无 project VERSION),要对齐旧 `2.0.3` 需 `project(joyinside VERSION x.y.z)`——**版本号是产品决策(且 ESP32/US673 须成对),等用户定**。②真板 log 报 `wifi_connecting.mp3` not found,但文件在 `voice/default_mp3/d/` 存在→疑 voice SPIFFS 路径映射(`CONFIG_VOICE_PATH` vs 目录名 `default_mp3`)问题,待查。

## 连续性载体

- memory `project-state`(本工程 memory 目录)= 决策 + 进度,最新。
- `Architecture.md`(根)= 架构地图。
- 计划文件 `hazy-twirling-rain.md`(会话 plan 目录)= 原始方案(落点写的 firmware/,实际已改根目录,以本文件为准)。
