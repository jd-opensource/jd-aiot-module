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

## 当前状态:云对话线做到 B4 有声书 + BLE 配网线(编译绿),整对话流程真板实测待做

> **新会话看这里**:B1 鉴权 → B2 WS 连接主体(真板验证过)→ B2b 会话状态机/TTS下行/心跳/重连 → **B3 opus 上下行 + 唤醒开麦编排 + barge-in 代际闩锁** → **B4 有声书(拉流/断点续传/双水位节流/切章看门狗/唤醒续播断点/心跳)**(均编译绿、真板未测)。**下一步 = B5 xiot 物模型 + OTA/资源/定时器**,或用户择机安排整对话全流程真板实测。**测试策略:用户要求等整个对话全流程打通后再统一上板测**(B2/B2b/B3/B4/BLE 的真板验收项都后置)。工作区改动跨窗口由 git 保留,重开窗口安全。

git `master`:首个基线 `28932ac` → `a2efcd2`(B2b/B3)→ **`5e954e7`(最新,B4 有声书 + BLE 配网,含以下所有"本轮新增")**。**工作区已干净,全部已提交**。**真板已到位并验证**(此前文档写的"无板"已过时):启动→7 服务注册→US673 ready→WiFi+DHCP→状态机走到 `CLOUD_NOT_CONNECTED` 全部正常;**AT 命令链 + B2 WS 连接主体已真板端到端验证**(AT 0x0101 READ_MAC round-trip 正确;WS 连上 JD 云、证书验证、事件上报、重启后重连)。USB-JTAG 镜像 install **成功**,不用接 UART1 串口板。

## BLE 配网线(2026-07-24 完成,编译绿,真板待实测)—— 放弃 workflow,主对话手工实现 + dev-critic 独立评审

> **工作方式变更(用户拍板)**:dev-cell workflow 判定太低效(resume 失败/编排开销大),**M/L 档改为主对话直接上手改 + 末尾单独启一个 AI 评审 agent**兜底。见 memory `dev-workflow-preference`。本次 BLE 即按此走。

- **搬入 `components/nimble_app/`**(按原样,含京东私有 GATT-over-TLS 握手 gatt_tls/{hkdf_sha256,jd_gatt_tls,lower_tls,upper_tls}),**排除死代码 `ble_message.{c,h}`**(不在旧 CMake SRCS + ble_gatt_tls.c 零引用;那个 `ble_message.c:134` malloc 堆溢出随之不带入,不必再修)。唯一改动:nimble_app.c 原调旧 main.c 的 `print_mem` → 换成组件内 static 堆打印桩(消除对旧上帝文件的隐藏依赖)。sdkconfig BT/NimBLE 已全开、未动。
- **新建 `components/svc_ble/`**(clean-room):`svc_ble_init` 订阅 `APP_EVT_BLE_START`(esp_read_mac + dev_info_get 取 did/pid/model_id → nimble_app_start,设备名 `JD.IoT.<mac>`)+ `APP_EVT_BLE_STOP`(nimble_app_stop)。配网回调 `on_ble_config` 存 KV_SSID/KV_PSK/KV_CONFIG_REQUEST_URL(顺序 ssid→psk→url,url 幂等最后写、失败不回滚)+ settimeofday + `config_connecting.mp3` 提示音 + **先 post BLE_STOP 再 INFO_CHECK** 闭环(svc_wifi 随后 dev_info_get(KV_SSID) 无缝接上)。app_main 注册 svc_ble_service() + main CMake REQUIRES。
- **决策**:cert_token 不存(clean-room 鉴权用 accessKeyID/Secret+register 拿 botid,全项目无 cert_token 消费者)。
- **dev-critic 独立评审 verdict=pass 无 severe**:1 major(on_ble_config 跑在 nimble host 任务深栈同步写 NVS——评审判**当前可接受**,唯一 must-fix 触发=上板测 host 任务栈余量 <1KB,已加注释 + 列 pending,详见 lessons #26)、3 minor 全修(落盘顺序对称/model_id 窄化 clamp+warn/DID 缺失补 ESP_LOGW)。risk(BLE_STOP→INFO_CHECK)评审确认**无竞态**(单派发任务 FIFO + nimble_app_stop 同步阻塞至 teardown,见 lessons #27)。
- **真板待验**(和 B3/B4 一起上板):手机连 `JD.IoT.<mac>` → 下发 ssid/psk → 存 KV → 停 BLE → 重查 → 连 WiFi 全链路;`uxTaskGetStackHighWaterMark(nimble host task)` 余量(定 on_ble_config 是否需甩 app_task)。

git `master` 基线 `28932ac` 之后的改动(含本次 BLE)**已提交于 `5e954e7`**。

## B4 有声书(2026-07-24 完成,编译绿,真板待实测)—— 主对话手工实现 + dev-critic 独立评审 pass

> clean-room 移植 `temp_code/main/joyinside_ai_cloud/joyinside_book.c`。ESP32 经 HTTPS 拉章节 MP3 → 分块喂 US673 单播放通道的 book 生产者路径(`drv_us673_play_feed_book`,与云 TTS 同下游)。**编译门绿**(joyinside.bin 0x12ead0,70% 余量)。

- **新增 `ai_book.{c,h}`(822/99 行)**:一条常驻 book 任务(start 信号量唤醒跑播放周期)+ 私有 esp_timer + 专用 worker 扛 ≤2s `AUDIO_BOOK_PING` 心跳。控制态(state/pending/stop_req/stop_by_wake/resume_*)被 **4 任务**触碰(WS/session 任务 set_params/play/stop/resume、事件泵 on_wake、esp_timer worker ping、book 任务自身),每次迁移在 `_b.lock` 内、热路径 volatile 无锁读。HTTP 用 `esp_http_client`(crt_bundle 校验、要求 Content-Length、续传强制 206 Range)。
- **下行**(`ai_session.c`):`d_book_func` → `book_process_table`(AUDIO_BOOK_PLAY/STOP/PANG)→ `ai_book_set_params/play/stop`,跑在 WS 任务(ai_book 期望的上下文)。对话轮结束 `e_complete` → `ai_book_resume()`。
- **上行**(`ai_outbound.{c,h}`):`ai_outbound_book_play/stop/ping`,带协议必需时间戳 `t`(epoch ms)。**用当前对话会话 `s_mid`——与参照源 1:1 保真**(参照源 `_b.msg = _g_joyinside->msg` 就是对话全局会话 msg,ping 注释亦明写"用当前会话 mid";clean-room 让 book 不持 msg 句柄、读 ai_outbound 的 s_mid,barge-in 轮转时一致跟随)。
- **唤醒 barge-in**(`svc_ai_cloud.c` on_wakeup):`ai_book_on_wake()` 是**首条语句**,严格早于 `drv_us673_play_reset`(lesson #19),断点 `dl_pos - drv_us673_pending_bytes()` 在锁内、ring 清空前现算;被新 play/stop 抢占则 resume no-op。
- **drv_us673**:导出流式生产者水位单一事实源(`drv_us673_pending_bytes()`),供 book 派生 high-water。
- **dev-critic 独立对抗评审 verdict=pass 无 severe/major**;3 条 minor **全部核实无需改**:①上行 s_mid 经核参照源确认为 1:1 保真(非分歧);②派发循环有符号 int vs size_t 与既有 content_process_table 同风格(手术式一致);③会话拆卸未 ai_book_stop 兜底,已由 ping_task `!pending && !active` 自终止守卫(s_active 在 `esp_websocket_client_start()` 返回即置真,覆盖 in-flight connect 窗口)+ CDN 独立性覆盖,判非必需。逐条通过核对:4 任务锁序、pending-slot 原子取消/supersede、EOF 走 drain(lesson #2)、零字节不报 finish(lesson #11)、双水位 burst + stall-abort 门控(lesson #20)、prebuffer hold 700ms(lesson #18)、心跳私有 timer+worker 不挂共享链表(lesson #12/#15)。
- **真板待验**(和 B3/BLE 一起上板):云下发 AUDIO_BOOK_PLAY → 拉流出声;播放中唤醒 barge-in → 断点快照 → 对话轮结束 `ai_book_resume` 从断点续播不带 lead-in TTS;切章 supersede;心跳 ≤2s 不断、失败连续 N 次自终止;停播进度上报。

**已建组件(编译绿、`-Wall -Werror` 净)**:app_core(app_event/app_service/app_task+app_task_prio.h/app_mem/app_err/app_runtime)、app_system、svc_dev_info、svc_wifi、svc_at_uart(+`at_commands` 命令表)、svc_audio、**svc_ai_cloud**(骨架 + ai_auth/ai_crypto/ai_ws_params/http_util)、**svc_iot_cloud**(骨架)、drv_us673、drv_at_uart(+USB-JTAG 命令镜像)、复用件{joyinside_util,joyinside_log,uthash,wifi_manager}。main/app_main.c 注册 7 服务。

**基线 `28932ac` 之后各轮新增(已全部提交,最新 `5e954e7`)**:
- **A 层 AT 命令表**(`svc_at_uart/src/at_commands.{c,h}`):MAC/时间/版本(esp_app_get_description)/状态/PID读写(BE 打包保真+失败回滚)/复位/音量(存KV+发 APP_EVT_VOLUME_CHANGED→svc_audio 下发US673)/音色(桩)。对话/音频/TTS 命令归 B;Factory/IoT-spec/US673透传更后。
- **B1 鉴权链**(`svc_ai_cloud/src/ai_auth.c`):HMAC签名→POST /auth/getToken→POST /device/register 拿 botid 存 KV。导出 `ai_auth_ensure_botid()`。
- **B2 地基**:`ai_crypto`(共享 HMAC-MD5 签名+MD5)+ `ai_ws_params`(WS 认证 URL 生成)。
- **B2 WS 连接主体**(`svc_ai_cloud/src/ai_ws_client.{c,h}` + `svc_ai_cloud.c` 接线):`esp_websocket_client`(1.6.0 托管件,`components/svc_ai_cloud/idf_component.yml` 声明)。`on_cloud_connect`(总线回调,不阻塞)起瞬时 `connect_task`→`ai_auth_ensure_botid()`(阻塞 HTTPS,故必须在任务里)→`ai_ws_client_connect()`(读 KV 凭据→`ai_ws_generate_auth_params` 拼签名 URL `wss://joyinside.jd.com/soulmate/voiceCall/v4`→set_uri→start)。ws_cfg 九字段逐条保真旧 joyinside.c:1025(prio5/stack6K/buffer16K/ping15s/pingpong60s/disable_pingpong_discon=false/**disable_auto_reconnect=true**/network_timeout5000/crt_bundle)。event handler 把链路状态 post 到总线:CONNECTED→`APP_EVT_AI_CLOUD_CONNECTED`;DISCONNECTED/CLOSED/FINISH(故意合流)→`AI_CLOUD_DISCONNECTED`;ERROR→`AI_CLOUD_ERROR`;DATA→B2b 桩。去重守卫 `ai_ws_client_is_active()`(start 成功→true,终态事件→false)∪ `s_connecting`(护前置窗口)无缝覆盖全程。**编译绿 + 真板端到端验证通过**(WS 连上 JD 云、证书验证、事件上报、重启后重连)。

- **B2b 会话状态机 + TTS 下行 + 心跳 + 重连**(dev-cell L 档跑完,编译绿,真板待实测):
  - `ai_session.{c,h}`:`ai_ws_client` 的 DATA 桩换成 `ai_session_on_ws_data`(仅 WS 单任务跑、免锁)。TEXT 累积进 psram frame buffer(app_mem_pool_register)+ cJSON 多 JSON 循环解析 → `content_process_table`(7 项:event/tts/asr/agent/activity/pong/book)→ `d_event_func` → `event_process_table`(11 个 `e_*_func`)。`chat_ready` 门控:收 `SERVER_VOICE_CHAT_UPDATED` 才置真。BINARY 帧按 `DRV_US673_FEED_MAX_LEN` 分片 `drv_us673_play_feed` + `ai_chat_timer_tick`。d_asr/d_tts 显示文本转发、d_book(B4)、上行 kick 均留桩。
  - `ai_chat_timer.{c,h}`:15s 静默窗口 = private esp_timer,回调只 `xTaskNotifyGive` 唤醒专用 worker(prio3);worker 判 `drv_us673_is_playing()` 真则重排等播完(不切尾音)、连续 ~30s 判死会话 force-end(lessons #4/#15 已守)。
  - `ai_reconnect.{c,h}`:订阅 AI_CLOUD_DISCONNECTED/ERROR/CONNECTED,退避 2s→…→60s post `CLOUD_CONNECT`,`ai_ws_client_is_active()` 去重。**已修 finding:ERROR+DISCONNECTED 一次掉线共发→用 `esp_timer_is_active` 按 down-cycle 去重防退避翻倍两次**(见 lessons #23)。
  - 关键事实:**drv_us673 云 TTS 生产者路径早已完整实现**(`play_feed`/`reply_all_sent`=cias_cloud_tts_done 语义/`play_end` 带 owner 守卫/`reset_owner`/`uplink_block`/PLAY_CLOUD 仲裁/drain 看门狗/0x020d→on_reply_finished),B2b 只是消费它 + 补 `DRV_US673_FEED_MAX_LEN` 常量 + `drv_us673_set_chat_active` setter。
  - 接线(WO-05):新增 `APP_EVT_AI_REPLY_FINISHED`;`svc_audio` 的 drv_us673_config 填 on_reply_finished;`svc_ai_cloud_init` 串起 ai_session_init/ai_chat_timer_init(on_chat_timeout)/ai_reconnect_init + 订阅 REPLY_FINISHED。
  - **已知坑(留 B3 barge-in 切片)**:`drv_us673_play_reset`(drv_us673.c:567)无 is-cloud-owner 守卫(play_end 有),当前唯一调用点 e_interrupt 在 WS 任务同步先于新 BINARY 故不触发;真加守卫须按 lesson #1 用持久所有权闩锁(非简单 owner 检查),B3 唤醒打断落地时做。`ai_reconnect_suppress()` 已实现但**零调用**(deinit=NULL、工厂复位走 app_system esp_restart,本片无 deliberate-close 触发点),留 deinit/低功耗钩子接。

- **B3 opus 上下行 + 唤醒开麦编排 + barge-in 代际闩锁完成(手工按已批准 dev-cell L 契约实现,编译绿,真板待实测)**:
  - **WO-01 `drv_us673`**:①`play_reset` 加**持久代际所有权闩锁**(lesson #1):`s_g.owner_gen`(reset_owner 在 play_mutex 内自增)+ `s_g.round_gen`(新云轮次 play_started 转真时快照=owner_gen);play_reset 仅当 `play==PLAY_CLOUD && round_gen==owner_gen` 才清 ring,否则 no-op——唤醒 barge-in bump 代际后,过期 play_reset 不再清掉新轮次 ring。②新增 `drv_us673_mic_stop()`(发 CIAS EXIT_WAKE_UP 源头停录,lesson #6);③新增 `drv_us673_is_multi_dialogue()`(把 cb_multi_dialogue 暴露给 session 层做单/多轮判据,单一事实源)。
  - **WO-02 `ai_ws_client`**:新增 `ai_ws_client_send_bin`/`send_text`(内部 while 发满 len,发前 is_connected 判活,**无应用层发送锁**——esp_websocket_client 内部 transport 互斥已串行化,头注释写明)。
  - **WO-03 `ai_outbound`(新)**:`session_begin`(esp_random 生成 32-hex mid + 发**最小** CLIENT_VOICE_CHAT_UPDATE:input opus/16k、output mp3/16k/frameSizeMs20/enableOpusCbr;**不含 MCP/deviceToken JWT**——决策#2)/`send_interrupt`(CLIENT_INTERRUPT,共用 mid)。
  - **WO-04 `ai_uplink`(新)**:AI_SEND 上行任务,**优先级保留 9**(决策#1,高于 WS_CLIENT=5;~16kbps opus 上行,lesson #5 flooding 机理不适用)。循环 `recv_encode(100ms)→is_connected && ai_session_is_chat_ready()→send_bin`,opus scratch PSRAM 256B,发失败丢帧不堆积。
  - **WO-05 `ai_session`**:新增 `ai_session_is_chat_ready()`(volatile 单字节读)+ `ai_session_clear_ready()`;`d_asr_func` IS_FINAL:单轮(`!is_multi_dialogue`)且 `asr_is_wakeword_only`(移植唤醒词判定,默认"你好东东")→`send_interrupt`+return(去重),否则 `uplink_block_begin`;`e_chat_exit_func` 非阻塞拆卸(chat_ready=false+set_chat_active(false)+mic_stop()+**chat_timer_stop**,决策#4)。
  - **WO-06 `app_system`**:订阅 AI_CLOUD_CONNECTED→`CLOUD_CONNECTED`(state 5);DISCONNECTED/ERROR→回落 WIFI_READY(**仅当 state>WIFI_READY 才回落,不向上误抬**)。
  - **WO-INT 编排(`svc_ai_cloud.c`)**:`on_wakeup`(事件泵)按 temp_code main.c wake_up_process **顺序 1:1**:encode_reset→play_reset→reset_owner→uplink_block_clear;判 wifi+cloud 未就绪→wifi_connect_failed 提示音+set_chat_active(false)+return;就绪→set_chat_active(true),`s_in_chat` 真→send_interrupt+I_here2,否则→session_begin+s_in_chat=true+I_comeon;末 chat_timer_tick。`on_ai_cloud_connected`:clear_ready(重连重握手)+s_in_chat 真则补发 session_begin(冷连接首句)。`on_chat_timeout`:set_chat_active(false)+mic_stop()+clear_ready+send_interrupt+s_in_chat=false+encode_reset+play_reset。`svc_audio.on_wakeup` 无条件 I_comeon **已移除**(连订阅一并删,提示音选择移交编排器)。CMake 加 ai_outbound.c/ai_uplink.c + app_system 依赖。
  - **评审**:dev-critic 独立对抗评审 **verdict=pass 无 severe**;4 个 minor,已修 3 个(exit 未 stop 定时器→补 chat_timer_stop;on_ai_cloud_down 无条件抬 state→改仅从高态回落;chat_ready 断连不复位→on_ai_cloud_connected/on_chat_timeout 清 ready);1 个记录不改(s_mid 跨任务读多字节,有界无越界,云端可容忍)。沉淀 lessons #24/#25。
- **USB-Serial-JTAG 命令镜像**(drv_at_uart):PC 经原生 USB(303A)发 AT 命令帧→与 UART1 共用解析+dispatch,回包镜像回 USB;免接 UART1 串口板。**真板已验证可用**(sdkconfig 是 UART0 主 console + USB-JTAG secondary,driver install 成功、RX 正常)。DTR/RTS 对原生 USB-JTAG 的 RX 无影响。

**串口工具**:`tools/serial_monitor/`(双击 `串口监视器.vbs` 或 `run.ps1`)。看 log + 发命令(带 checksum、预设 `commands.json`),PROJECT_ROOT 自动指向工程根,Build/Flash 按钮直接可用。**已加两项(2026-07-23,已提交)**:①RX 侧 AT 帧解复用——同一条 USB 流里文本 log 照旧、二进制 AT 回包按帧签名+校验和抽出来显示成 `DEV-RX>` 行(否则回包无换行会被行缓冲吞掉,看着像"发命令没回应");②回包解读数据驱动——`commands.json` 每条命令可加 `fmt` 字段(`str`/`u8`/`u16`/`u32`/`status`/`raw`,缺省 auto),回包字=请求字|0x8000,显示成命令名+解读值(如 `0x8102 获取时间 = 1784794319`)。**加新命令的回包格式只改 commands.json,不用改 py。** 改了 `.py`/`.json` 需重开工具;若用 `build_exe.bat` 打的 exe 则要重打。

## 构建 / 验证

```
. 'C:\Espressif\tools\Microsoft.v5.5.4.PowerShell_profile.ps1'; idf.py build
```
成功标志 `Project build complete.`,给 600000ms 超时。或 `/build` skill。主机单测跑不了(无 host toolchain);**真板已到位**,可 `/flash` + `/monitor`(按 VID_303A 自动探测串口)。**B4 已打通,整对话全流程(B2b/B3/B4/BLE)的真板验收攒着一起测——用户择机安排,验收项散见各段"真板待验"。**

## 未移植 / 下一步 roadmap

**下一步 = B5 xiot 物模型 + OTA/资源/定时器**(`temp_code/main/xiot_cloud/` cloud.c 656 行 + property_notify + object_model,基于 xcp_client)。B4 有声书**已完成**(2026-07-24,编译绿、dev-critic pass,真板待实测,详见上文"B4 有声书"段)。

**B4 有声书接手记录(已完成)**:已按上述 L 档流程走完——参照 `joyinside_book.c` 全文 + `audio_message.c` book 上行,守 lessons #2/#3/#9/#10/#11/#12/#18/#19/#20,消费 drv_us673 已就绪 book 生产者路径(`play_feed_book`/`set_book`/`arm_book_followup`/`pending_bytes` + prebuffer/underrun/drain 看门狗),HTTP 用 `esp_http_client`,心跳私有 esp_timer+worker。编译门绿 → dev-critic pass → 已沉淀 → 见上文"B4 有声书"段。

**其后**:B5 xiot 物模型 + OTA/资源/定时器。

**B3 已完成(编译绿,已提交,真板待实测)** —— 见"基线之后各轮新增"。B3 真板验收项(打通 B4 后一起测):发话→`SERVER_VOICE_CHAT_UPDATED`→chat_ready 日志→opus 上行;唤醒 barge-in→CLIENT_INTERRUPT+I_here2 不吞首句;单轮 ASR-final 抑制上行至答复播完;会话超时/VOICE_CHAT_EXIT 停录音(mic_stop);断 WiFi 退避重连、重连不抢发 opus;app_system 打印 `State: x -> 5`(CLOUD_CONNECTED)、断开回落 WIFI_READY。

**更后(各驱动/命令的跳过项)**:drv_us673 factory 放音/US673 LOTA 桥接/OTA 帧转发;drv_at_uart XMODEM;AT 命令表的 Factory(0x0Fxx)/IoT spec(0x03xx)/US673 透传(0x0F0B);OTA(`cias_ota.c`)。**BLE 配网已完成**(2026-07-24,见上文"BLE 配网线"段;`nimble_app` 按原样搬、`svc_ble` clean-room 新建)。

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
- ~~真 bug 待修(移植 BLE 时):`nimble_app/ble_message.c:134` malloc 堆溢出~~ —— **已了结**:BLE 移植时 `ble_message.{c,h}` 被判死代码排除(不在旧 SRCS + 零引用),bug 未带入,无需修。
- **AT 回包"没反应"多半不是固件**:AT 回包是二进制帧、不带换行,旧版串口工具按行显示会把它吞掉,看着像没执行——已在工具侧修(RX 帧解复用)。要确认固件是否真执行,看回包 hex 或 log,别只看工具行显示。无 GUI 时最快的验证途径:用系统 Python(监视器所用 Python313,带 pyserial)直接开 COM 口 `write(bytes.fromhex(...))` + 读回包。
- **构建**:用 PowerShell 工具跑 `idf.py build` 前务必 `Set-Location 'D:\Work\joyinside_demo'`——cwd 会漂移,不在工程根会误把子目录当 project dir 报 "CMakeLists.txt not found"。
- **待处理小尾巴**:①`READ_VERSION`(0x0103)现回 IDF 默认 `"1"`(顶层 CMakeLists 无 project VERSION),要对齐旧 `2.0.3` 需 `project(joyinside VERSION x.y.z)`——**版本号是产品决策(且 ESP32/US673 须成对),等用户定**。②真板 log 报 `wifi_connecting.mp3` not found,但文件在 `voice/default_mp3/d/` 存在→疑 voice SPIFFS 路径映射(`CONFIG_VOICE_PATH` vs 目录名 `default_mp3`)问题,待查。

## 连续性载体

- memory `project-state`(本工程 memory 目录)= 决策 + 进度,最新。
- `Architecture.md`(根)= 架构地图。
- 计划文件 `hazy-twirling-rain.md`(会话 plan 目录)= 原始方案(落点写的 firmware/,实际已改根目录,以本文件为准)。
