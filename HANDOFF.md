# HANDOFF —— joyinside-esp32s3-tk clean-room 重构单一入口

> **新窗口读这一份就够**。本文取代原 `Architecture.md` + `REFACTOR-TODO.md`(已合并删除)。
> 深层决策/逐批次历史在 memory `project-state`(不必回放旧对话);行为坑在知识库 `lessons.md`(按需查);结构事实(符号/调用/签名)走 codegraph。

---

## 0. 无缝启动(续跑三步)

1. 读本文(架构地图 + 进度总表 + 剩余工作)。
2. 需要某批次的深决策时,才读 memory `project-state`(含全部决策+日期);行为坑读知识库 `lessons.md` 顶部触发表按标签命中。
3. 从 **§3 剩余工作**的下一批接着做。工作方式(用户拍板):**主对话直接改 + 每批一道 `idf.py build` 编译门 + 末尾一个独立 `dev-critic` 评审**;遇【不可逆/架构级/无合理默认】岔路才停问,其余自主拍板写进记录。

**三条已定死的决策**:
1. **落点**:`D:\Work\joyinside_demo\` 根目录**就是** ESP-IDF 工程(不建子目录)。`temp_code/` 是旧代码,**只作重写参照,已 gitignore,全部重写完删除**——不要改它。
2. **里程碑**:每批一道 `idf.py build` 编译门,始终保持绿。
3. **行为等价**:CIAS 播放仲裁 / US673 协议 / 半双工抑制等敏感区**逐条 1:1 保真**,其余干净重实现。**已有真板**,但联网/对话全流程真板实测**攒着一起测**(用户择机安排);会话内验证终点 = `idf.py build` 绿 + dev-critic 评审。

**语言/编码规范**:文档与正文一律简体中文(代码注释/标识符/命令/专有名词用英文,严禁日语)。严格守 `temp_code/docs/rules/` 乐鑫规范:`.c` 内禁函数注释、错误路径必有 `ESP_LOGE/W`、`esp_err_t` 统一、120 列、不透明句柄 / create-destroy 配对 / 无可变全局 / 无魔数。

---

## 1. 这是什么

ESP32-S3 主控 + **US673 独立语音协处理芯片**的 AI 音箱 / 有声书固件。ESP32-S3 负责联网、云端对话(WebSocket+TLS)、有声书 MP3 拉流、xiot 物模型控制;US673 负责本地唤醒(KWS)、音频编解码、放音。两者经 **UART2@1Mbps 上的 CIAS 协议**通信;外部主控/模组经 **UART1 的 AT 帧协议**接入。目标:把旧固件 `temp_code/` 重写为可读、解耦、稳定的代码,建立**内存标杆**与**任务标准**,为后续低功耗打底。

ESP-IDF **v5.5.4**,target **esp32s3**。分支:`S3-2-Master`(激进主线)/ `S3-2.0.X`(稳定候选)。分区表随板型/分支不同,动分区前先确认当前分支。

---

## 2. 架构地图

### 分层
`components/` 下按依赖方向分 5 个物理子目录(顶层 `CMakeLists.txt` 的 `EXTRA_COMPONENT_DIRS` 声明搜索根;ESP-IDF 按组件名解析依赖,子目录仅作可读性分层,不影响 `REQUIRES`)。依赖方向自上而下,无反向依赖。
```
main/app_main.c              上电 + flash 挂载 + 注册服务 + 运行
      |
service/  app_system         系统状态机 + 启动编排(本身是一个 service)
          svc_dev_info · svc_wifi · svc_ble · svc_at_uart · svc_audio · svc_ai_cloud · svc_iot_cloud
      |
net/      wifi_manager · xcp_client (xiot 协议) · http_util · xmodem · nimble_app (BLE 栈+京东 GATT-over-TLS)
      |
driver/   drv_us673 (CIAS/UART2) · drv_at_uart (AT 控制面/UART1, 含 XMODEM 独占模式)
      |
core/     app_core (框架)     app_event · app_service · app_task · app_mem · app_err · app_runtime
lib/      joyinside_util · joyinside_log · joyinside_ota · uthash (共享基础库)
      |
ESP-IDF
```
> 说明:`net/`(通信/协议栈)与 `lib/`(共享基础库)是同层复用件,均只依赖 `core/`;`driver/` 只留真·硬件/协处理器 UART 驱动。`nimble_app` 归 `net/`(BLE 通信栈,非硬件寄存器驱动),`xmodem` 归 `net/`(串口传输协议),`joyinside_ota` 归 `lib/`(跨驱动共享框架)。
**铁律**:服务之间**绝不直接调用**,只经事件总线 `app_event` 通信;驱动只依赖 `app_core`,绝不依赖服务/其它域(跨域行为由拥有者经回调 config 注入,如 `drv_us673_config_t`、`drv_at_uart` 的 `async_cb`)。跨域二进制帧路由走**注册回调 DI 接缝**(如 svc_at_uart 的 `set_spec_handler`/`set_ota_handler`/`set_dialogue_handler`/`set_factory_ops`)——这是干净的依赖倒置(svc_at_uart 定义接口、云端服务反向注册),**已评估维持不改**:handler 多为阻塞网络发送/同步返回/传输状态耦合,改事件路由会违反总线"不得阻塞"契约或拆散同步语义(详见 memory `event-bus-no-payload-debt`)。

### 四大框架支柱(`components/core/app_core`)
- **app_mem** 内存标杆:三档命名分配器 `app_mem_alloc`(内部,小控制结构)/ `app_mem_alloc_psram`(大/JSON/媒体)/ `app_mem_alloc_dma`(DMA);`app_mem_free` 通用。纪律:一对象一档、一结构一 destroy、alloc/free 对称、大常驻缓冲 `app_mem_pool_register` 登记。
- **app_task** 任务标准:所有任务经 `app_task_create(spec)`;优先级/核绑定/栈大小集中在 `app_task_prio.h`。承重不变量:`BOOK(4) < WS_CLIENT(5)==BOOK_PING(5)`;CIAS RX/TX 绑 core 1。
- **app_event** 事件总线:自实现多订阅者;一个 FreeRTOS 队列喂主控制任务上的分发循环;topic=`app_event_id_t`;回调内**不得阻塞**(重活甩到服务自己的任务)。**混合 payload**:`app_event_post_data(id,data,len)` 拷贝调用者数据——`len≤128` 内联进队列元素,`128<len≤2048` 走总线自有 PSRAM 堆块、分发完自动 free;handler 用 `app_event_payload(evt)` 取,指针仅本次分发有效不得留存(见 memory `event-bus-no-payload-debt`、知识库 lessons #37)。旧 `joyinside_event` 死码已删,全工程只此一套。
- **app_service** 注册表 + 生命周期:每域 `init/start/stop/deinit`;`app_runtime` 按序拉起;`stop/deinit` 即低功耗/拆卸钩子。

### 驱动
- **drv_us673**(CIAS over UART2 @1Mbps):忠实移植 `cias_uart_codec.c`——单写者 TX 队列、两侧 bound-check 帧解析、统一播放状态机(提示音/云 TTS/有声书三生产者仲裁 + 持久代际所有权闩锁)、2MB PSRAM 播放 ring + US673 GET 拉取、半双工上行门、drain 看门狗、US673 电源(IO9)、OTA 帧路由接缝、产测放音(1kHz/静音/回环)、US673 本地烧录桥接(raw passthrough)。
- **drv_at_uart**(AT 帧 over UART1 @115200):忠实移植传输层——AT 分帧、环形重组、请求-应答匹配(超时也**恰好回调一次**,payload=NULL,见 memory `at-uart-rsp-timeout-ownership`)、TX 任务。命令语义经 `async_cb` 注入。含 USB-Serial-JTAG 命令镜像(PC 直连发命令)+ XMODEM 独占传输模式(两阶段 prepare/commit,mode 跃迁 xmodem_lock 序列化)+ US673 LOTA raw passthrough 接缝(`set_raw_passthrough`/`usj_write_raw`,USB-JTAG 裸字节转 US673)。

### 服务(一句话)
- **svc_dev_info** — NVS 身份 + 配网校验;`INFO_CHECK` 投递启动分支。KV 键集中在 `svc_dev_info.h`。
- **svc_wifi** — 封装 `wifi_manager`(已解耦);连上拿 IP 投 `NET_READY`。
- **svc_ble** — BLE 配网;广播 `JD.IoT.<mac>`,配网回调存 KV(ssid/psk/url/证书材料)→ `BLE_STOP`+`INFO_CHECK` 闭环。
- **svc_at_uart** — 拥有 `drv_at_uart`;`async_cb` 路由:本地 AT 命令表(at_commands)+ spec 物模型上行(0x0301-3)+ OTA(0x0802)。
- **svc_audio** — 拥有 `drv_us673`;唤醒转 `APP_EVT_WAKEUP`,spine 事件放提示音,音量下发。
- **svc_ai_cloud** — 云对话线;鉴权(getToken/register 拿 botid)→ WS+TLS → 会话状态机(TTS 下行/opus 上下行/唤醒 barge-in/心跳/重连)+ 有声书(`ai_book`,拉流/断点续传/双水位节流/唤醒续播)。会话态分布三任务(见 lessons #25)。
- **svc_iot_cloud** — xiot 物模型控制(xcp_client):证书激活 → 连接 → 属性上报 → spec 双向桥(`iot_spec`,cloud↔MCU host 属性/action)+ OTA 线(组合固件 US673 网络 OTA `iot_us673_ota` / XMODEM 模组桥接 `iot_xmodem_ota`)+ 设备定时器(`iot_timer`,25槽静态表+单worker墙钟扫描)。

### 启动主干
```
app_main: 上电 5V(IO8) -> flash 挂载(/v voice, /mcu) -> app_runtime_init(kv,event,timer) -> 注册服务 -> app_runtime_run
app_system.start 投 INFO_CHECK
  svc_dev_info 校验:
    缺 WiFi -> BLE_START -> svc_ble 配网;成功存 KV -> BLE_STOP -> INFO_CHECK(重查)
    已配网   -> WIFI_CONNECT_START -> svc_wifi 连接;svc_audio 放提示音
  svc_wifi 拿 IP -> NET_READY -> app_system -> CLOUD_CONNECT
    -> svc_ai_cloud 鉴权/WS/会话  +  svc_iot_cloud ensure_cert/xcp 连接/物模型
```
开机/初始化/上云时序详图见知识库 `设备初始化流程.md`。

---

## 3. 进度总表 + 剩余工作(终点锚)

> 目标:把 `temp_code/main/` 剩余未重构代码一口气做完,做完一块回本表打勾,直到清空。
> 图例:`[x]` 已做 · `[ ]` 未做 · `[-]` 当前板型/决策不做。

### 已完成(深决策见 memory `project-state` 对应日期段)
- [x] **A 层**:AT 控制面 13 条自包含命令(MAC/TIME/VERSION/STATUS/PID/RESTART/FACTORY_RESET/SLEEP/VOLUME/TONE)。
- [x] **批次1(部分)** + 云对话线 **B1-B4 + BLE**:鉴权 → WS 会话状态机 → opus 上下行/barge-in → 有声书 → BLE 配网。
- [x] **批次2** xiot 物模型云:xcp_client 搬入 / 证书激活(iot_color+iot_provision)/ 连接主体(iot_cloud+iot_msg)/ 属性上报(iot_property)/ spec 双向桥(iot_spec 1151行)。
- [x] **批次3** OTA 线:A 组合固件网络 OTA(iot_us673_ota + iot_ota + drv_us673 帧路由)/ B XMODEM 模组桥接(drv_at_uart XMODEM 独占 + iot_xmodem_ota + iot_resource)。
- [x] **批次4** 定时器/调度:clean-room `iot_timer.{c,h}`(25槽静态表+单worker墙钟扫描,收敛掉参照的通用链表调度器)+ TIMER_SWITCH(0x0109)host notify + 工厂复位清表。lessons #31。
- [x] **会话增补**:恢复出厂清配网 KV(含 timer 表)+ BLE 广播京东小家扫不到修复(见 memory `kv-value-format`)。
- [x] **批次5** drv_us673 未移植 CIAS 分支 + Factory + 透传:产测放音 `drv_us673_factory_audio`(1kHz/静音/MIC-SPK回环/mode0断电重启恢复)+ US673 本地烧录桥接(`bridge_enter/active/forward` + 静音日志 + 双向裸转发 + 退出魔术字 + 30s空闲重启)+ at_factory 工厂命令 0x0F01-07/0F0B(WiFi产测方案1直调 wifi_manager + US673组经 `svc_at_uart_factory_ops` DI + drv_at_uart raw passthrough 接缝)。dev-critic verdict=pass(3 minor:桥接 int64 撕裂读见 lessons #32、at_factory 双RX任务无锁、注释已修)。**record 项已删**(对话 opus 上行 B3 已移完 + MIC→SPK 回环属 factory mode3,CIAS 无独立 record 分支)。**欠账**:事件总线无 payload 见 memory `event-bus-no-payload-debt`。
- [x] **批次6** SNTP + 对话/音频联动 + 主动 notify:①**块S** clean-room SNTP(svc_wifi 内联,GOT_IP start-once/reconnect restart,aliyun+TZ CST-8+1h+smooth,回调 settimeofday + post NTP_SYNCED);②**1A** 6 条对话命令经新 DI 接缝 `svc_at_uart_set_dialogue_handler` 路由到 `ai_dialogue`(0x0405状态/0406打断/0409 MIC_ENABLE/040a AUDIO_STOP/040b TTS_ENABLE/040E TEXT2SPEECH);③**1B** 主动 notify:系统类(0x0107 MODEL_STATUS/0x0106 TIME_SYNC/0x040D VOL/0x040c AUDIO_ENABLE)svc_at_uart 订阅事件后 raw_send、RESET_NOTIFY(0x010a)app_system inline、对话类(0x0407 START/OVER + 0x0408 TTS字幕 + 0x040F ASR字幕)svc_ai_cloud 发。audio_enable SoT=drv_us673 wake-enable 标志(新增 getter),模组写不推云(同 volume)、云写才确认+notify。dev-critic verdict=pass(1 CONFIRMED minor 已修:字幕分片 512→AT_UART_PAYLOAD_MAX 500 防 raw_send 静默丢帧,见 lessons #33)。**clean-room 剩余重构清空**。
- [x] **批次7** 日志体系统一(源于 `docs/code_review.md` D2+D8):joyinside_log 本体重写——`joyinside_log_printf_tag(level, tag, fmt, ...)` 桥接 `esp_log_writev`,格式化转到 ESP-IDF 自身缓冲,消除旧实现每次调用在调用者栈上开 512B buf 的隐患(D8);全部宏加 TAG 参数(`joyinside_log_info(TAG, fmt, ...)` 等,旧签名无 TAG,接口破坏性变更);新增 `joyinside_log_set_level_tag(tag, level)` 按 TAG 动态调级别、`set_level` 保留改走全局 `"*"`;删除死代码 `set_func`。旧层 15 文件 274 处补 TAG,新层 42 文件 505 处 `ESP_LOGx`→`joyinside_log_xxx`(部分由并行 subagent workflow 机械替换,14 个因环境 401 中断,已手动核对补完)。11 个组件 CMakeLists 补 `joyinside_log`/`log` 依赖。顺手修 P1(app_system.c 中文残留)/P4(iot_spec.c `result_code_parse`+`action_result_code_parse` 重复函数合并为 `result_code_lookup` 共享 + 两个 wrapper)/P7(`DEVICE NO FOUND`→`NOT FOUND`)/P10(`JOYINSIDE_EVENT_UNKONW`→`UNKNOWN`)/P2/P5(过时 skeleton 注释)。`idf.py build` 绿 + grep 验收(零 `ESP_LOG[IEWDV]` 残留、零无 TAG 调用、零 `set_func` 引用、零 512B buf)。**dev-critic 评审跑到一半因模型配额耗尽被打断,未出结论**——见下方「批次7 待复核」。

### 批次7 待复核(critic 中断,以下未经第二双眼核对,新窗口先做这个)

- [ ] **`joyinside_log.c` 的 `level_to_esp()` 映射**:确认 V/D/I/W/E → `ESP_LOG_VERBOSE/DEBUG/INFO/WARN/ERROR` 没有搞反(尤其 W/E 顺序)。
- [ ] **近 800 处机械替换的 TAG 正确性抽查**:抽几个文件核对传的 TAG 是不是本文件/本模块的 TAG(不是误传了别的变量、参数顺序没有错位成 `joyinside_log_info(fmt, TAG)`)。编译器已挡掉"参数个数不对"这类硬错误,但传错变量名编译器挡不住。
- [ ] **P4 合并**(`iot_spec.c` `result_code_lookup`):`xiot_prop_result_t`(status 在 offset 0)和 `xiot_action_result_t`(status 在 action 字段之后)字段布局不同,已通过 `int *status, const char **description` 传指针而非假设同偏移,理论上安全——但建议过一遍确认两个 wrapper 调用点(约 382/844/1017 行附近)行为跟合并前一致。
- [ ] **`drv_us673.c` 的 bridge 静音段**(`esp_log_level_set("*", ESP_LOG_NONE)` + `esp_log_set_vprintf`):这段是真实 ESP-IDF API 调用,不是 `joyinside_log_xxx` 宏,已确认改造时没被误改、`esp_log.h` 与 `joyinside_log.h` 同时保留。**未核对**:`bridge_enter` 全局静音期间若别处调了 `joyinside_log_set_level_tag`,两者是否会互相覆盖打架(桥接退出靠 `esp_restart()` 收场,理论上无累积状态问题,但没细究并发时序)。
- [ ] **CMakeLists 依赖遗漏排查**:已给 11 个组件手动加了 `joyinside_log`/`log` 依赖并验证编译通过,但没有反向扫一遍"是否还有用了 `joyinside_log_xxx` 却没显式 REQUIRES 的组件仅因为间接路径侥幸编译通过"——这类情况本次未触发编译错误,但换 ESP-IDF 版本/组件依赖图调整时可能暴露。
- [x] **已现场修复**:`joyinside_log_set_level(ERROR)` 曾在 `app_main` 里被设为默认(临时静默调试噪音),导致 `drv_us673.c` 的 `cias_log_frame`(INFO 级)等大量 INFO 日志被吞、看起来"没打印"。已改回 `joyinside_log_set_level(INFO)`。**新窗口提醒**:若又看到某处 log "打印不出来",先检查 `app_main.c` 开头的全局级别设置,而不是当模块 bug 查。


### 待定 · 当前板型不做(产品要求才纳入,需用户拍板)
- [-] `jwt.c` MCP/deviceToken(无消费者) · `base64.c`/`get_params.c`(已被 mbedtls/cJSON 替代) · `task_monitor.c`(诊断) · `botton.c`(VENDOR_DEFAULT 无按钮) · `lcd_nv3002b.c`(sdkconfig LCD 未开)

---

## 4. 构建 / 验证

工程根目录,每次 PowerShell 调用先 dot-source IDF 环境(shell 状态不持久),给 600000ms 超时:
```
. 'C:\Espressif\tools\Microsoft.v5.5.4.PowerShell_profile.ps1'; idf.py build
```
成功标志 `Project build complete.`。或用 `/build`、`/flash`、`/monitor` skill(flash/monitor 按 VID_303A 自动探测串口)。
- **主机单测跑不了**(esp-clang 仅 cross,无 host toolchain);会话内验证终点 = `idf.py build` 绿。**真板已到位**可上板实测。
- 跑 idf.py 前务必 `Set-Location 'D:\Work\joyinside_demo'`——cwd 漂移会误把子目录当 project dir 报 CMakeLists.txt not found。
- **最新编译绿**:批次6 收官 bin 0x1538e0 / 67% free。**改动全部未 commit,git 工作树保留,重开窗口安全**。批次2/3/4/5/6 无真京东云+无外部主控,大部分只保编译绿 + dev-critic 评审通过。

---

## 5. 已知坑 / 待处理小尾巴

- **待用户拍板**:`READ_VERSION`(0x0103)现回 IDF 默认 `"1"`(顶层 CMake 无 project VERSION);对齐旧 `2.0.3` 需 `project(joyinside VERSION x.y.z)`——**版本号是产品决策(ESP32/US673 须成对)**。iot_version.h 现硬编 FIRM"2.0.3"/HW"V2"/OEM"JD"。
- **复用件反向依赖**:`wifi_manager` 原依赖 state.h/joyinside_event/ntp_init 已改回调解耦;其它复用件若反向依赖 main/ 同法处理。
- **AT 回包"没反应"多半不是固件**:AT 回包是二进制帧不带换行,旧串口工具按行显示会吞掉。工具已修(RX 帧解复用);无 GUI 时用系统 Python(pyserial)直开 COM 口 write/read hex 验证最快。串口工具在 `tools/serial_monitor/`。
- **KEEPALIVE(0x0108)入站回显未实现**(批次6 有意延后,不在已批准范围):参照 `protocol_write_ping` 收到模组 0x0108 用 `raw_limit_send` 限速回显;clean-room drv_at_uart 无 rate-limit 原语,且 VENDOR_DEFAULT 无外部主控低值。当前 0x0108 到达会走 at_commands "Unhandled" 记 WARN。需要时补 drv_at_uart 限速发送 + at_commands 回显。
- **TEXT2SPEECH(0x040E)文本未做 JSON 转义**(与参照 `protocol_text_to_speech` 一致,非回归):payload 文本直接 `%s` 拼进 JSON,含 `"`/`\`/控制字符会拼出坏帧。输入来自模组固件(可控源),列为已知 latent。
- **真板实测清单**(攒一起测):AT 命令链 + WS 连接主体已真板过;云对话全流程(B2b/B3/B4)+ BLE 配网 + 物模型/OTA/定时器的真板验收项散见 memory `project-state` 各段"真板待验"。批次6 待验:模组发 0x0405/0406/0409/040a/040b/040E 各命令生效 + RSP;唤醒→0x0407 START、超时/退出→OVER;TTS_ENABLE 开后 TTS/ASR 字幕分片(>500B 分帧不丢)到模组;状态变→0x0107、NTP同步→settimeofday+0x0106、恢复出厂→0x010a、音量变→0x040D、云写 audio_enable→US673 停/开唤醒+0x040c+云 prop_change;SNTP 联网后 aliyun 校时。

---

## 6. 连续性载体(四载体分工)

- **codegraph** = 结构(符号位置/调用关系/签名)。`.codegraph/` 若未初始化先 `codegraph init -i`。
- **memory** = 原子 gotcha/因果 + `project-state`(决策+进度全量日志,最新)+ `kv-value-format` / `at-uart-rsp-timeout-ownership` / `build-toolchain`。
- **知识库** `D:\Work\knowledge-base\projects\joyinside-esp32s3-tk\` = 成体系文档:`overview.md`(模块地图心智)、`lessons.md`(顶部触发表按标签命中只读命中条)、`设备初始化流程.md`。**沉淀新经验写回这里**(lessons 并同步触发表),不写进本工程 `temp_code/ai_docs/`。
- **本文 HANDOFF.md** = 纪律 + 架构地图 + 进度锚 + 指路。

### 移植方法(敏感区照此做)
读 `temp_code` 对应源 → 保结构/状态机/锁序/时序/协议字节**逐条保真** → 只重做命名/内存/任务/日志/头文件契约 → 跨域 extern 换回调。参照源:CIAS `uart_protocol/cias_uart_codec.{c,h}`;AT 控制面 `uart_protocol/{uart_handler,protocol,spec_protocol}.c`;云 `joyinside_ai_cloud/`、`xiot_cloud/`;有声书 `joyinside_ai_cloud/joyinside_book.c`;定时器 `scheduler/`。
