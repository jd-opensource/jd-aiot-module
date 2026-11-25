# JOYINSIDE 连云模拟页完整重写规格

> 目标：供 `joytool_rs` 在不复用旧 Rust 的前提下，对照 Python 参照实现重写 JOYINSIDE 页。
>
> 事实源仅为：`tools/joytool/cloud_page.py`、`tools/joytool/joyinside/config.py`、`tools/joytool/joyinside/crypto.py`、`tools/joytool/joyinside/joyinside_client.py`。下文 `cloud_page.py`、`config.py`、`crypto.py`、`joyinside_client.py` 分别指这四个文件；所有引用均为 `文件:行号`。
>
> 本文记录源码的实际行为，包括反直觉行为和未做防护的分支，不把注释中的意图当作额外功能。界面文案、字段名、枚举值和日志格式逐字保留。`audio_record_controller.py` 没有被本页引用：播放由 `TtsPlayer` 直接使用 `pygame`，合成/有声书分别收 MP3 字节和下载 MP3（`cloud_page.py:191-299,867-933,1367-1427`），故本规格不引入录音控制器。

## 1. 页面职责、依赖与总体布局

### 1.1 职责边界

- 页面是嵌入主窗口的 `CloudPage(tk.Frame)`，模拟 ESP32 连接 JOYINSIDE AI 对话云；`deviceId` 使用设备 SN，空片场景可填 MAC；只连 JOYINSIDE，不连 XIOT（`cloud_page.py:3-8`；`config.py:3-10`）。
- 网络依赖为 `requests` 与 `websocket-client`；HTTP、WSS 和有声书下载均在后台线程执行，网络事件经 `queue.Queue` 回到 GUI 事件泵（`cloud_page.py:10-28,396-428,1070-1094,1365-1369`；`joyinside_client.py:15-23,53-81`）。
- PC 放音依赖 `pygame.mixer`；导入或初始化失败时记录错误并禁用对话/有声书播放，但文字对话和“合成保存文件”逻辑仍保留（`cloud_page.py:191-208,233-299,423-427,897-918`）。
- `JoyinsideClient` 延迟到第一次真正连云时才导入，避免启动页面时导入网络库；客户端持有的是 `self.cfg["joyinside"]` 同一个字典（`cloud_page.py:1106-1116`）。

### 1.2 页面结构与尺寸

页面从下到上/从上到下按以下结构组织（`cloud_page.py:433-464`）：

```text
CloudPage(tk.Frame)
├─ 底部状态条：StatusPill，初始“就绪”
└─ 垂直 Splitter（上控制区 / 下日志区）
   ├─ 上：_SurfaceScroll 滚动容器
   │  ├─ JOYINSIDE 凭据卡（默认折叠）
   │  ├─ 文字对话卡（唯一吃额外高度的卡）
   │  └─ TTS 合成卡
   └─ 下：日志卡（“对话”/“原始帧”两个常驻页面）
```

| 项 | 精确行为 | 证据 |
|---|---|---|
| 初始分栏比例 | `PAGE_SPLIT_RATIO = 0.58` | `cloud_page.py:35-41` |
| 控制区最小高度 | `CONTROLS_MIN_HEIGHT = 260` 像素 | `cloud_page.py:40` |
| 日志区最小高度 | `LOG_MIN_HEIGHT = 140` 像素 | `cloud_page.py:41` |
| 分栏外边距 | 水平 `SP_LG`，垂直 `(SP_LG, SP_SM)` | `cloud_page.py:449-453` |
| 底部状态条 | 先 `pack(side=BOTTOM, fill=X)`，避免窗口变矮时被挤掉；初值“就绪” | `cloud_page.py:441-447` |
| 控制区滚动 | 三张卡放在 `_SurfaceScroll.body`，卡片背景与页面背景分开；内容不足一屏时拉高 body，超出时滚动 | `cloud_page.py:314-393,455-460` |
| 对话卡伸展 | `fill=BOTH, expand=True`，额外高度只给对话卡 | `cloud_page.py:608-613` |
| 动态比例 | 分栏有效高度必须大于 `260 + 140 + HANDLE_SIZE`，且内容请求高度 `need > 1`；随后设为 `clamp(need/(total-HANDLE_SIZE), 0.50, 0.78)` | `cloud_page.py:466-491` |
| 子控件事件过滤 | 仅处理 `event.widget is self._page_split` 的 Configure | `cloud_page.py:480-481` |
| 折叠后的重排 | 凭据展开/折叠只 `pack`/`pack_forget`，不销毁输入框；随后 `update_idletasks()` 并重算 body 高度 | `cloud_page.py:367-375,554-563` |

`HANDLE_SIZE` 和 `SP_*` 的实际像素值定义在未纳入本次审计的 widget/theme 模块中；本页只引用，不在重写规格中臆造数值（`cloud_page.py:23-28,449-453,484-491`）。源码注释称用户手动拖动后 `Splitter` 会锁定比例，`set_ratio` 不再覆盖用户手感；该锁定机制位于未审计的 `Splitter` 内（`cloud_page.py:472-478`）。

### 1.3 初始化状态

| 状态 | 初值/含义 | 证据 |
|---|---|---|
| `cfg` | `config.load()` 的结果 | `cloud_page.py:396-402` |
| `event_q` | 无界 `queue.Queue()` | `cloud_page.py:402` |
| `joy` / `joy_connected` | `None` / `False` | `cloud_page.py:403-404` |
| `chat_ready` | `False`；仅收到 `SERVER_VOICE_CHAT_UPDATED` 后设真 | `cloud_page.py:405,1254-1256` |
| `_connecting` | `False`；一键连接防重入标志 | `cloud_page.py:406,1057-1068` |
| `_last_conn_key` | `None`；保存上次连接使用的 `(accessKeyID, appId, vendorId, sn)` | `cloud_page.py:407,1073-1082` |
| `_reply_inflight` | `False`；用于打断提示 | `cloud_page.py:408,1273-1303` |
| `_last_ai_text` | 空串；AGENT 与 TTS 字幕去重 | `cloud_page.py:409,1327-1333` |
| `_book` / `_book_pinging` | `None` / `False` | `cloud_page.py:410-411` |
| 合成状态 | `_synth_active=False`、队列空、缓冲空、文本空、序号 0、未收尾、最近帧时间 0、最后结果路径空 | `cloud_page.py:412-420` |
| MP3 目录 | `os.path.join(config.app_dir(), "mp3")` | `cloud_page.py:421` |
| 底部状态/链路状态 | 底部“就绪”；链路 `joy_state_var="🔴"`，pill“未连接” | `cloud_page.py:442-447,637-640` |
| 事件泵 | 构建 UI 和播放器后，50 ms 首次调度 `_pump_queue` | `cloud_page.py:423-428` |

播放器不可用时，构造完成后写“对话”日志：`TTS 播放不可用: %s (pip install pygame 后 AI 声音可播放)`，其中 `%s` 为导入/初始化异常文本（`cloud_page.py:194-208,423-427`）。

## 2. 全部控件与交互

### 2.1 “JOYINSIDE 凭据”卡

标题为 `JOYINSIDE 凭据`；标题旁标签初值为 `botId: 未获取`；右侧 Chip 文案为 `显示凭据`，初始未选中且凭据正文不显示（`cloud_page.py:493-520`）。即使文件里已有 botId，头部标签在构建时仍固定显示“botId: 未获取”，只有 token/clear 事件会更新它（`cloud_page.py:512-516,1199-1222`）。

七个输入框按下列顺序排列，初值取自 `self.cfg["joyinside"].get(key, "")` 并转成字符串；每个输入框 `width=36`（`cloud_page.py:302-311,522-536`）：

| 行 | key | 界面标签（逐字） |
|---:|---|---|
| 0 | `accessKeyID` | `accessKeyID` |
| 1 | `accessKeySecret` | `accessKeySecret` |
| 2 | `appId` | `appId` |
| 3 | `vendorId` | `vendorId` |
| 4 | `sn` | `sn (设备SN/MAC)` |
| 5 | `botId` | `botId (自动填)` |
| 6 | `deviceToken` | `deviceToken (纯JOYINSIDE无来源,留空)` |

操作按钮与提示（`cloud_page.py:537-552`）：

| 控件 | 文案 | 动作 |
|---|---|---|
| FlatButton，subtle | `保存凭据` | 收集七个输入框、保存文件；成功设底部状态，失败弹窗 |
| FlatButton，subtle | `重新加载` | 重新读文件并覆盖七个输入框 |
| FlatButton，danger | `清除 botId` | 清配置和输入框、更新头部标签、尝试保存 |
| Label | `换产品时需清除旧 botId 重新获取` | 静态提示 |

“显示凭据”Chip 在展开后仍保持同一文案，只切换 active 外观；再次点击折叠（`cloud_page.py:517-520,554-563`）。

### 2.2 “文字对话”卡

| 控件/区域 | 精确文案、默认值与交互 | 证据 |
|---|---|---|
| 标题 | `文字对话` | `cloud_page.py:614-619` |
| 标题右侧提示 | `回车发送，Shift+回车换行`（中文逗号） | `cloud_page.py:620-623` |
| 主按钮 | `连接`；成功后禁用并改为 `已连接`，断开后恢复 `连接` | `cloud_page.py:627-631,1185-1198` |
| 次按钮 | `断开` | `cloud_page.py:632-634` |
| 链路 pill | 初始 `未连接`；`joy_state_var=="🟢"` 时为 `已连接`/ok，否则为 `未连接`/idle | `cloud_page.py:635-640,670-680` |
| 文本输入 | `tk.Text`，高 3、按词换行；可编辑 | `cloud_page.py:642-650` |
| 主按钮 | `发送` | `cloud_page.py:657-661` |
| 次按钮 | `打断` | `cloud_page.py:662-664` |
| Return | 未按 Shift 时发送并返回 `"break"`，阻止默认换行 | `cloud_page.py:651-653,695-700` |
| Shift+Return | 返回 `None`，保留默认换行；事件状态位使用 `event.state & 0x1` | `cloud_page.py:651-653,695-700` |
| 输入框滚轮 | 每次只滚自身一行，向上 delta>0 为 -1、否则 +1；返回 `"break"` 阻止外层滚动 | `cloud_page.py:682-693` |

布局顺序为标题、连接行、输入框、底部“发送/打断”动作行；创建顺序也保证 Tab 顺序与视觉顺序一致（`cloud_page.py:625-668`）。

### 2.3 “TTS 合成”卡

标题 `TTS 合成`，标题右侧说明 `结果保存到 mp3/ 目录`（`cloud_page.py:711-723`）。

| 控件 | 文案/初值/可选项 | 证据 |
|---|---|---|
| 主按钮 | `合成`，调用 `_on_synth(False)` | `cloud_page.py:725-730` |
| 次按钮 | `批量合成`，调用 `_on_synth(True)` | `cloud_page.py:731-733` |
| 次按钮 | `试听` | `cloud_page.py:734-736` |
| 合成状态 Label | 初始空串，位于三个按钮右侧并拉伸 | `cloud_page.py:737-742` |
| 合成文本 | `tk.Text`，高 3、按词换行；滚轮只滚自身 | `cloud_page.py:744-755` |
| 批量说明 | `批量合成: 每行一条文本, 逐条合成保存` | `cloud_page.py:757-760,820-824` |
| 音色 | 可编辑 Combobox，宽 14；完整值见第 3.1 节；默认 `小犀 (40228)` | `cloud_page.py:781-788` |
| 音量 | 标签 `音量0.5-10`；输入框宽 6，默认 `5` | `cloud_page.py:789-792` |
| 语速 | 标签 `语速0.8-1.2`；输入框宽 6，默认 `1.0` | `cloud_page.py:793-796` |
| 采样率 | 标签 `采样率`；可编辑 Combobox，默认 `16000`，值 `8000/16000/24000/32000` | `cloud_page.py:797-801` |
| 音调 | 标签 `音调-5~5`；可编辑 Combobox，默认 `0`，值为字符串 `-5` 到 `5` | `cloud_page.py:178-181,803-808` |
| 情绪 | 标签 `情绪`；可编辑 Combobox，默认 `0`，显示 `中立 (0)` 等完整值见第 3.2 节 | `cloud_page.py:809-814` |
| 引擎说明 | `(音调/情绪为官方引擎参数, WS 协议未公开, 可能不生效)` | `cloud_page.py:815-818` |

注意：音量、语速范围只写在标签中；页面没有范围校验。音色、采样率、音调、情绪 Combobox 均未设 `state="readonly"`，所以允许手动输入（`cloud_page.py:783-818,826-843`）。

### 2.4 “日志”卡与底部状态

- 标题 `日志`，右侧说明 `对话=收发摘要，原始帧=报文原文`（`cloud_page.py:949-960`）。
- 两个 Chip 页签为 `对话`、`原始帧`；默认显示“对话”。两页控件常驻，切换仅 `pack/pack_forget` 并同步 Chip active 状态（`cloud_page.py:962-1008,1010-1027`）。
- 每个日志页均为只读 `tk.Text`（写入时临时改为 NORMAL）、等宽字体、按词换行，右侧 `SlimScrollbar(width=8)`（`cloud_page.py:978-1006`）。
- 空状态文案：“对话”为 `未连接 · 连接后在这里显示收发记录`；“原始帧”为 `还没有收发报文`。首次写入对应页后永久移除该提示（`cloud_page.py:999-1006,1042-1052`）。
- “对话”日志 tag 颜色：`me=info`、`ai=ok`、`sys=muted`；主题变化时重设（`cloud_page.py:1029-1040`）。
- 底部 `StatusPill` 的 tone 映射：`ok→ok`、`busy→warn`、`err→danger`，其余为 `idle`；每次同时更新 `status_var` 和 pill（`cloud_page.py:1481-1492`）。
- 主题接口：`on_theme()` 重染本页、日志 tag 和直接子控件；`apply_theme()` 调用 `theme.retint(self)`（`cloud_page.py:1494-1512`）。

## 3. 音色、情绪与文件命名常量

### 3.1 内置音色表（完整）

来源注释写明音色来自 `vocal.jd.com/tts-tools-fszn` 正式环境音色列表（2026-08 抓取）；连接时还可由 `CFG_BOT_EVENT` 补充。该 URL 在页面中只是来源说明，不是本页发起的 HTTP 请求（`cloud_page.py:60-62`）。

| voiceId | 显示名 | 证据 |
|---|---|---|
| `40566` | 老年 | `cloud_page.py:63` |
| `40565` | 萌音女童-花花酱-fast | `cloud_page.py:64` |
| `40502` | 元萝卜专用-童声 | `cloud_page.py:65` |
| `40503` | 青年-甜美型 | `cloud_page.py:66` |
| `32010` | F09-Merge-Happy-ZH-EN | `cloud_page.py:67` |
| `40261` | 童趣机械 | `cloud_page.py:68` |
| `40491` | 张仲景 | `cloud_page.py:69` |
| `40490` | 猪小弟 | `cloud_page.py:70` |
| `40489` | 猪二哥 | `cloud_page.py:71` |
| `40488` | 猪大哥 | `cloud_page.py:72` |
| `40487` | 猪八戒-学而思专用 | `cloud_page.py:73` |
| `40486` | 唐僧 | `cloud_page.py:74` |
| `40485` | 孙悟空-学而思专用 | `cloud_page.py:75` |
| `40484` | 沙和尚 | `cloud_page.py:76` |
| `40483` | 哪吒-粗声-学而思专用 | `cloud_page.py:77` |
| `40482` | 哪吒-细声-学而思专用 | `cloud_page.py:78` |
| `40481` | 摩比豆-学而思专用 | `cloud_page.py:79` |
| `40480` | 白雪公主-学而思专用 | `cloud_page.py:80` |
| `40470` | 砹客慧销 | `cloud_page.py:81` |
| `40469` | 喜洋洋-阴暗版 | `cloud_page.py:82` |
| `40468` | F14 青年-温柔型 | `cloud_page.py:83` |
| `40245` | F25 青年-温情范 | `cloud_page.py:84` |
| `31076` | 天才男童-儿童音 | `cloud_page.py:85` |
| `40427` | 懒洋洋-0812 | `cloud_page.py:86` |
| `40246` | F45-青年-甜美女 | `cloud_page.py:87` |
| `40424` | 喜洋洋 | `cloud_page.py:88` |
| `40422` | 懒洋洋-兴奋 | `cloud_page.py:89` |
| `40421` | 懒洋洋-正常 | `cloud_page.py:90` |
| `40420` | xiaoting | `cloud_page.py:91` |
| `40418` | 兔子警官 | `cloud_page.py:92` |
| `7002` | 京小朵 | `cloud_page.py:93` |
| `40212` | 活泼少女 | `cloud_page.py:94` |
| `40210` | 元气少女 | `cloud_page.py:95` |
| `40309` | 俏皮甜美女生 | `cloud_page.py:96` |
| `31049` | DB-joydog-happy | `cloud_page.py:97` |
| `40229` | F06-少年-萝莉音 | `cloud_page.py:98` |
| `40366` | 爽朗男大 | `cloud_page.py:99` |
| `40198` | 清澈少年 | `cloud_page.py:100` |
| `31042` | DB-joydog-neutral | `cloud_page.py:101` |
| `30067` | 精品音色-自然童声-十八 | `cloud_page.py:102` |
| `40409` | F19-少女-淘气型 | `cloud_page.py:103` |
| `40407` | 上影哪吒-自然版 | `cloud_page.py:104` |
| `40027` | 自然童声-十八 | `cloud_page.py:105` |
| `40094` | 萌宠音-富贵 | `cloud_page.py:106` |
| `40030` | 萌音女童-花花酱 | `cloud_page.py:107` |
| `40033` | 清脆童声-奶芙 | `cloud_page.py:108` |
| `40408` | 上影哪吒-情感丰沛版 | `cloud_page.py:109` |
| `40252` | 纯真少女-TTT | `cloud_page.py:110` |
| `40351` | 可爱童声-TTT | `cloud_page.py:111` |
| `40280` | 儒雅上司 | `cloud_page.py:112` |
| `40283` | 美声-男声 | `cloud_page.py:113` |
| `40230` | F08 少年-淘气型 | `cloud_page.py:114` |
| `40001` | 自然对话风格F12 | `cloud_page.py:115` |
| `40318` | 撒贝宁 | `cloud_page.py:116` |
| `40169` | 中年磁性男 | `cloud_page.py:117` |
| `40186` | 男童声 | `cloud_page.py:118` |
| `40231` | F14-少年-萝莉可爱型 | `cloud_page.py:119` |
| `40228` | 小犀 | `cloud_page.py:120` |
| `40200` | 男性青年 | `cloud_page.py:121` |
| `40573` | 原神可莉 | `cloud_page.py:122` |
| `40574` | 懒洋洋 | `cloud_page.py:123` |
| `40575` | 洛天依 | `cloud_page.py:124` |
| `40576` | 冰雪奇缘-娜娜 | `cloud_page.py:125` |
| `40579` | 王建华老师 | `cloud_page.py:126` |
| `40594` | 赛赛猫3 | `cloud_page.py:127` |
| `40596` | 哪吒修复版 | `cloud_page.py:128` |
| `32052` | 04-podcast-nan | `cloud_page.py:129` |
| `32053` | 04-podcast-nv | `cloud_page.py:130` |
| `32075` | F09-Merge-Happy-ZH-EN-EMO | `cloud_page.py:131` |
| `40614` | 京造球球 | `cloud_page.py:132` |
| `40615` | 卢卡 | `cloud_page.py:133` |
| `40622` | 绒创音色复刻 | `cloud_page.py:134` |
| `40258` | 娇羞女友 | `cloud_page.py:135` |
| `32086` | 摩比-中英文音色 | `cloud_page.py:136` |
| `40578` | 傲娇女声 | `cloud_page.py:137` |
| `40577` | 天才儿童 | `cloud_page.py:138` |
| `40665` | F08 少年-淘气型-英文美式发音优化版 | `cloud_page.py:139` |
| `40666` | 奶凶男童声 | `cloud_page.py:140` |
| `40664` | 定制-丧气牛马 | `cloud_page.py:141` |
| `40673` | 床垫-女声-年轻 | `cloud_page.py:142` |
| `40674` | BABYGO | `cloud_page.py:143` |
| `32094` | liangyucheng-rmsil | `cloud_page.py:144` |
| `40678` | qsnd_english_teacher | `cloud_page.py:145` |
| `40680` | saisaimao_english_teacher | `cloud_page.py:146` |
| `40691` | 毛哥 | `cloud_page.py:147` |
| `40682` | xiaohaigui | `cloud_page.py:148` |
| `40683` | xiaohuli | `cloud_page.py:149` |
| `40684` | xiaotiane | `cloud_page.py:150` |
| `32105` | shulan | `cloud_page.py:151` |
| `40686` | xiaozhangyu | `cloud_page.py:152` |
| `32110` | xiongmao | `cloud_page.py:153` |
| `32099` | huahuajiang_prompt | `cloud_page.py:154` |
| `40693` | 定制-福尔摩斯 | `cloud_page.py:155` |
| `32103` | 上影哪吒-自然版-英式英语 | `cloud_page.py:156` |
| `32100` | 球球英文 | `cloud_page.py:157` |
| `32095` | 爽朗男大-VC东东英语 | `cloud_page.py:158` |
| `40726` | WAlulu | `cloud_page.py:159` |
| `40730` | hls | `cloud_page.py:160` |
| `40775` | 宇树R1 | `cloud_page.py:161` |
| `40779` | TCL复刻音色2.0 | `cloud_page.py:162` |
| `40795` | 上美影孙悟空私 | `cloud_page.py:163` |
| `40796` | 上美影黑猫警长私 | `cloud_page.py:164` |
| `40801` | TCL复刻音色3.0 | `cloud_page.py:165` |
| `40807` | TCL复刻音色4.0 | `cloud_page.py:166` |
| `40808` | zdeer女声 | `cloud_page.py:167` |
| `40809` | zdeer男声 | `cloud_page.py:168` |
| `32102` | 32102 | `cloud_page.py:169` |
| `32097` | F08-少年-淘气型 | `cloud_page.py:170` |
| `32116` | 京造娃娃-录制 | `cloud_page.py:171` |
| `40810` | 西高地小狗 | `cloud_page.py:172` |
| `32104` | xiaoxi_prompt | `cloud_page.py:173` |
| `40815` | 云朵兔测试 | `cloud_page.py:174` |
| `40819` | 贝乐虎-原声 | `cloud_page.py:175` |

下拉显示格式为 `显示名 (voiceId)`；服务端学习时若 name 为空则只显示 id（`cloud_page.py:184-188,784-788`）。

### 3.2 情绪、音调和引擎参数

| 值 | 显示名 | 证据 |
|---|---|---|
| `0` | 中立 | `cloud_page.py:178-180` |
| `1` | 高兴 | `cloud_page.py:178-180` |
| `2` | 恐惧 | `cloud_page.py:178-180` |
| `3` | 悲伤 | `cloud_page.py:178-180` |
| `4` | 愤怒 | `cloud_page.py:178-180` |
| `5` | 厌恶 | `cloud_page.py:178-180` |
| `6` | 惊讶 | `cloud_page.py:178-180` |

- 音调候选为字符串 `-5,-4,-3,-2,-1,0,1,2,3,4,5`（`cloud_page.py:181`）。
- 音色解析：对输入搜索第一个 `\((\d+)\)`，成功取括号内数字；否则使用整个去除首尾空白的输入；若结果为空则回退 `40228`（`cloud_page.py:826-832`）。
- 情绪解析：搜索第一个 `\((\d)\)`；否则仅当整个输入为数字时保留，其他情况回退 `0`（`cloud_page.py:832-835`）。
- 其余默认：音量空串回退 `5`，音调空串回退 `0`，语速空串回退 `1.0`；采样率直接读取（`cloud_page.py:836-843`）。
- `pitch` 在发送时转 `float`；`emotion` 以字符串发送。它们是扩展字段，源码明确注明 WS 协议未公开、服务端可能忽略（`cloud_page.py:886-888`；`joyinside_client.py:372-387`）。

### 3.3 合成文件名算法

1. 把文本中 `[<>:"/\\|?*\x00-\x1f]` 的每个字符替换为 `_`，再 `strip()` 并去掉末尾空格和点；空结果使用 `tts`（`cloud_page.py:44-47`）。
2. 若名字以大小写不敏感的 `.mp3` 结尾，先去掉最后 4 个字符，随后统一添加 `.mp3`（`cloud_page.py:47-48`）。
3. 输出位于 `<app_dir>/mp3/`；若目标已存在，依次尝试 `<stem>_2.mp3`、`<stem>_3.mp3`……直到不存在（`cloud_page.py:48-53,905-916`）。
4. 这是保存前的存在性检查，没有原子创建/跨线程锁；参照实现不提供并发同名合成（`cloud_page.py:44-53,845-918`）。

## 4. 凭据存取与连接前处理

### 4.1 文件位置与默认值

- 源码运行：`app_dir()` 为 `tools/joytool/` 根目录；打包 frozen 运行：为 `sys.executable` 所在目录。这样凭据和 mp3 不会写入临时解压目录（`config.py:18-24`）。
- 文件为 `<app_dir>/credentials.json`，路径在模块导入时计算（`config.py:27`）。
- 默认配置如下，页面启动若文件不存在/读取失败即使用它的深拷贝（`config.py:29-47,66-67`）：

```json
{
  "joyinside": {
    "accessKeyID": "bfffdef5c2ea4f05aa175cfd",
    "accessKeySecret": "a509b775092643eab6a4fb7a791214a7",
    "appId": "11669",
    "vendorId": "100294",
    "sn": "010203040506",
    "botId": "",
    "deviceToken": ""
  }
}
```

`sn` 默认不是空串；注释说明用户可填设备 MAC，register 时作为 deviceId 主体。`deviceToken` 在纯 JOYINSIDE 场景没有来源，空值走 audio-only 会话（`config.py:29-40`）。

### 4.2 load/save 精确语义

| 操作 | 行为 | 异常处理 | 证据 |
|---|---|---|---|
| 文件不存在 | 返回默认配置副本 | 不写文件 | `config.py:44-47` |
| 读取 | UTF-8 文本 + `json.load` | `JSONDecodeError` 或 `OSError` 时返回默认副本 | `config.py:48-52` |
| 合并 | 先复制 DEFAULTS；若 `saved["joyinside"]` 是 dict，则把其中所有键值逐项覆盖，包括未知键 | 其他类型不合并 | `config.py:53-57` |
| 保存 | UTF-8，`ensure_ascii=False, indent=2` 写整个 cfg | `config.save` 自身不捕获异常 | `config.py:60-63` |
| 深拷贝 | 仅复制一层命名空间下的 dict | 无额外 schema 校验 | `config.py:66-67` |

`load()` 在 JSON 根不是对象时会在 `saved.get` 处失败，源码没有对该类型做防护；重写若增加兼容处理属于行为扩展，而非原逻辑（`config.py:48-56`）。

### 4.3 页面按钮行为

- 收集凭据：七个 key 都从输入框读取并 `.strip()`，写回当前 `self.cfg["joyinside"]`（`cloud_page.py:565-567`）。
- “保存凭据”：先收集再 `save`；成功状态为 `凭据已保存`；任何异常弹错误框，标题 `保存失败`、正文 `str(e)`（`cloud_page.py:569-575`）。
- “重新加载”：调用 `load()` 替换 `self.cfg`，再把文件值覆盖到七个输入框，状态 `凭据已重新加载`；不在这里捕获读取异常，也不更新 botId 头部标签（`cloud_page.py:577-581`）。
- “清除 botId”：清 cfg 与输入框，头部设 `botId: 未获取`；尝试保存但吞掉所有异常；最后状态 `botId 已清除, 下次连接自动重新获取`（`cloud_page.py:583-592`）。

### 4.4 一键连接时的凭据规则

1. `_connecting=True` 或当前 `joy.connected=True` 时直接返回，不弹提示（`cloud_page.py:1057-1061`）。
2. 先收集七个输入框；若 `sn` 为空，弹警告：标题 `提示`，正文 `请先填 sn (在「显示凭据」里填设备 SN/MAC)`，不启动线程（`cloud_page.py:1062-1065`）。
3. 防重入标志置真、连接按钮禁用，状态 `连接中 ...`，启动 daemon worker（`cloud_page.py:1066-1070`）。
4. 指纹仅含 `(accessKeyID, appId, vendorId, sn)`，不含 `accessKeySecret` 和 `deviceToken`。仅当 `_last_conn_key` 非空且与本次不同，清 cfg 的 botId，写日志 `检测到凭证变更, 清除旧 botId 重新获取 ...`，投递 `token_clear`；随后更新指纹（`cloud_page.py:1072-1082`）。第一次连接不会因为有旧文件 botId 而按指纹清除。
5. `token_clear` 在 GUI 线程清 botId 输入框与头部标签并尝试保存，保存异常吞掉（`cloud_page.py:1199-1206`）。
6. cfg 无 botId 时，日志 `无 botId, 先获取 Token ...`，同步执行 `fetch_token()`，并将返回 botId 再写回 cfg；已有 botId 时跳过 getToken/register（`cloud_page.py:1083-1088`）。
7. `fetch_token` 发出的 `token` 事件中，GUI 只把“32 位且全部为 lowercase hex”的 botId 写入 cfg、输入框、头部并保存；不合法值仅日志 `botId 异常 (%r), 不保存`。两种值都会继续记录 `获取 botId 成功: %s`（`cloud_page.py:1207-1222`）。该校验不阻止 worker 已把非空字符串交给 WSS 建连（`cloud_page.py:1083-1089`；`joyinside_client.py:148-155`）。
8. accessToken 不保存到 credentials.json；`token` 事件虽带 accessToken，但 GUI 只读取 botId（`joyinside_client.py:152-155`；`cloud_page.py:1207-1222`）。

## 5. 加解密、签名与 JWT

本页没有自定义业务数据加密算法；实际密码学操作是 HMAC-MD5 签名、MD5 deviceId 后缀、可选 HS256 JWT，传输安全由 HTTPS/WSS 提供（`crypto.py:1-8,16-82`；`joyinside_client.py:25-28,111-143,173-178`）。

### 5.1 JOYINSIDE HMAC-MD5 签名

输入为 `access_key_id`、`access_key_secret`、毫秒时间戳字符串、nonce 字符串、可选 `bot_id`（`crypto.py:25-29`）。待签名字典为：

```text
accessVersion   = "V2"
accessTimestamp = timestamp
accessNonce     = nonce
accessKeyId     = access_key_id
botId           = bot_id       # 仅 bot_id is not None 时加入
```

证据：`crypto.py:30-38`。

算法步骤（`crypto.py:19-47`）：

1. 固定键表为 `[accessVersion, accessTimestamp, accessNonce, accessKeyId, botId]`，按实际字典长度截取；`bot_id=None` 为四键，否则五键，空字符串也会被加入。
2. 按键名小写形式做字典序排序，实际顺序为：
   - 四键：`accesskeyid`, `accessnonce`, `accesstimestamp`, `accessversion`。
   - 五键：上述四项后追加 `botid`。
3. 每段格式为 `<小写键名>=<原值>`，以 `&` 连接；不做 URL 编码、不转义值中的 `&`/`=`。
4. `HMAC-MD5(key=UTF8(accessKeySecret), msg=UTF8(joint))`，输出 32 字符小写 hex。

四键拼接模板：

```text
accesskeyid=<AK>&accessnonce=<nonce>&accesstimestamp=<ms>&accessversion=V2
```

五键拼接模板：

```text
accesskeyid=<AK>&accessnonce=<nonce>&accesstimestamp=<ms>&accessversion=V2&botid=<botId>
```

### 5.2 deviceId MD5

`md5_hex(s)` 对字符串先 UTF-8 编码，bytes 则直接使用，输出 MD5 的 32 字符小写 hex；register 的 `deviceId` 为 `<sn>#<md5(sn)>`（`crypto.py:50-54`；`joyinside_client.py:125-136`）。

### 5.3 HS256 JWT（可选 features.mcp）

仅当 `sn`、`botId`、`deviceToken` 三者都非空时生成；任一为空则完全没有 `features` 字段（`joyinside_client.py:291-305`）。算法（`crypto.py:57-82`）：

- header 是固定原始字符串 `{"typ":"JWT","alg":"HS256"}`，键顺序和紧凑空格均固定。
- payload 原始格式为 `{"did":"<did>","timestamp": <sec>}`；`timestamp` 冒号后有一个空格，值为 `int(time.time())` 秒级整数；`did` 直接插值。
- 密钥为 UTF-8 `deviceToken`。
- `base64url(header).base64url(payload)` 作为签名输入，HMAC-SHA256 输出原始 digest 后再 base64url。
- 三段 base64url 都去掉末尾所有 `=`；最终为 `<header>.<payload>.<signature>`。
- 会话字段 `features.mcp.serverInfo.properties.deviceToken` 的值为 `Bearer <JWT>`，不是原始 deviceToken（`joyinside_client.py:296-303`）。
- JWT 生成异常被捕获，日志 `JWT 生成失败, 走 audio-only: %s`，并发送不带 features 的会话消息（`joyinside_client.py:297-305`）。

## 6. getToken 与 device/register

### 6.1 URL、公共值和超时

| 项 | 值 | 证据 |
|---|---|---|
| getToken | `https://joyinside.jd.com/auth/getToken` | `joyinside_client.py:25` |
| register | `https://joyinside.jd.com/device/register` | `joyinside_client.py:26` |
| accessVersion | `V2` | `joyinside_client.py:28,102-109` |
| 时间戳 | `str(int(time.time()*1000))`，十进制毫秒字符串 | `joyinside_client.py:36-38,99` |
| nonce | `secrets.token_hex(16)`，即 16 随机字节、32 个小写 hex 字符 | `joyinside_client.py:41-44,100` |
| 两次 HTTP timeout | 均为标量 `10` 秒 | `joyinside_client.py:111-113,142-143` |

实现事实：`_random_nonce(n=16)` 总是 `token_hex(n)`；getToken 和 WSS 都传 16，因此二者实际都是 32 字符。函数 docstring 中“WSS 用 16 字符”的描述与实际实现不一致，以 `token_hex(16)` 和两个调用点为准（`joyinside_client.py:41-44,99-101,166-168`）。

### 6.2 前置校验与 getToken 请求

读取 `accessKeyID/accessKeySecret/vendorId/appId/sn`；AK ID 或 Secret 为空时抛 `ValueError("accessKeyID/Secret 未填")`（`joyinside_client.py:87-97`）。

发送前原始帧日志区收到 `POST getToken ...`（客户端 I 日志），请求为（`joyinside_client.py:98-114`）：

```http
POST https://joyinside.jd.com/auth/getToken
Content-Type: application/json
```

```json
{
  "accessVersion": "V2",
  "accessTimestamp": "<毫秒时间戳字符串>",
  "accessNonce": "<32 hex>",
  "accessKeyId": "<accessKeyID>",
  "accessSign": "<四键HMAC-MD5>",
  "vendorId": "<vendorId>"
}
```

请求体没有 `appId`、`sn`、`botId`。响应先记录 `getToken HTTP %d`，再直接 `r.json()`；没有 `raise_for_status()`，因此 HTTP 非 2xx 仍继续解析 JSON（`joyinside_client.py:110-118`）。

### 6.3 getToken 响应判定

- 仅当数值 `code == 0` 为成功；字符串 `"0"` 不等于成功（`joyinside_client.py:115-120`）。
- 非 0：抛 `RuntimeError("getToken code=%s msg=%s")`，字段为 `code`、`msg`。
- `accessToken` 缺失或空：抛 `RuntimeError("getToken 缺 accessToken")`（`joyinside_client.py:121-123`）。
- 注释列出响应还可能有 `expireIn`、`refreshToken` 等，但实现不读取、不保存它们（`joyinside_client.py:115-123,152-155`）。
- 网络异常、JSON 解析异常不在客户端内转换，直接向上抛给连接 worker（`joyinside_client.py:111-123`；`cloud_page.py:1090-1093`）。

### 6.4 register 请求与响应

getToken 成功后，若 sn 为空抛 `ValueError("sn 未填, 无法 register")`；正常页面已在点击连接时先拦截空 sn（`joyinside_client.py:125-127`；`cloud_page.py:1062-1065`）。

请求（`joyinside_client.py:128-143`）：

```http
POST https://joyinside.jd.com/device/register
Authorization: Bearer <accessToken>
Content-Type: application/json; charset=utf-8
```

```json
{
  "appId": "<appId>",
  "deviceId": "<sn>#<md5(sn)小写hex>",
  "type": "PHYSICAL_ROBOT",
  "vendorId": "<vendorId>",
  "name": "JD_AIoT",
  "resourceAuthedList": ["WANG_YI_CLOUD"]
}
```

发送前记录 `POST device/register ...`，响应记录 `register HTTP %d`；同样直接 `r2.json()`，不调用 `raise_for_status()`（`joyinside_client.py:141-147`）。

成功判定与字段（`joyinside_client.py:145-155`）：

- `state` 必须严格等于字符串 `SUCCESS`，否则抛 `RuntimeError("register state=%s")`。
- `data` 必须是非空字符串，即 botId；否则抛 `RuntimeError("register 缺 botId")`。
- 成功后立即 `self.creds["botId"] = bot_id`，投递 `{type:"token", accessToken, botId}`，记录 `botId=%s`，返回 `(accessToken, botId)`。
- 此处只校验“非空字符串”；32 位小写 hex 校验是在 GUI 的 token 事件落盘前进行，不在 register 客户端中（`joyinside_client.py:148-155`；`cloud_page.py:1207-1222`）。

## 7. WSS URL、鉴权与连接线程

### 7.1 URL 与协议常量

| 项 | 精确值 | 证据 |
|---|---|---|
| Base URI | `wss://joyinside.jd.com/soulmate/voiceCall/v4` | `joyinside_client.py:27` |
| `WS_VERSION` | `V2` | `joyinside_client.py:28` |
| ping interval | 15 秒 | `joyinside_client.py:30-32,224-227` |
| ping/pong timeout | 10 秒，满足 websocket-client 的 interval > timeout | `joyinside_client.py:30-33,224-227` |
| `WS_CONNECT_TIMEOUT_MS` | 定义值 5000，但 `run_forever` 没有使用它；实际没有在该调用处设置 5 秒建连超时 | `joyinside_client.py:33,217-227` |
| requestId | `str(uuid.uuid4())`，标准带连字符 UUID | `joyinside_client.py:170` |
| sessionId | `<requestId>-<毫秒时间戳>` | `joyinside_client.py:171` |
| nonce | `secrets.token_hex(16)`，32 hex | `joyinside_client.py:41-44,166` |
| accessTimestamp | 十进制毫秒字符串 | `joyinside_client.py:36-38,167` |

AK ID、Secret 或 botId 任一为空，抛 `ValueError("WS 凭据不全 (accessKey/botId)")`（`joyinside_client.py:158-164`）。签名使用带 botId 的五键 HMAC-MD5（`joyinside_client.py:166-168`）。

最终 URL 为 Base URI 加以下查询串，参数顺序固定，值直接 `%` 格式化，没有额外 URL 编码（`joyinside_client.py:173-178`）：

```text
?interruptCleanAsrBuf=true
&feature=AUDIO_BOOK_V2
&botId=<botId>
&sessionId=<uuid4>-<timestampMs>
&requestId=<uuid4>
&accessKeyId=<accessKeyID>
&accessTimestamp=<timestampMs>
&accessNonce=<32hex>
&accessVersion=V2
&accessSign=<五键HMAC-MD5>
```

上面为可读换行，实际 URL 中不含换行。

### 7.2 connect/_run 生命周期

- `connect()` 若 `_thread` 存在且仍存活，直接返回；否则创建名为 `joyinside-ws` 的 daemon 线程执行 `_run`（`joyinside_client.py:180-185`）。
- `_run` 先构造签名 URL；构造失败仅记录 `建连失败: %s` 并返回。此早期 return 位于外层 try/finally 之前，不会再补发 `state connected=False`（`joyinside_client.py:209-215,230-232`）。
- 随后记录 `WSS connecting ...`，创建 `WebSocketApp(uri, on_open, on_message, on_error, on_close)`，调用 `run_forever(ping_interval=15, ping_timeout=10)`（`joyinside_client.py:215-227`）。
- 没有自动重连、退避、重试次数或额外 connect timeout 参数（`joyinside_client.py:180-232`）。
- `run_forever` 自身异常记录 `WSS 异常: %s`；`finally` 总是将 `_connected=False` 并尝试投递 `{type:"state",connected:False}`（`joyinside_client.py:224-232`）。
- `_on_error` 只记录 `WebSocket error: %s`，不直接修改 `_connected`（`joyinside_client.py:247-248`）。
- `_on_close` 设 `_connected=False`、投递 state false，并记录 `WebSocket closed code=%s reason=%s`；加上 `_run.finally`，一次关闭可能产生重复 state false 事件（`joyinside_client.py:230-245`）。

### 7.3 on_open 顺序

WSS 打开时严格按以下顺序（`joyinside_client.py:235-240`）：

1. `_connected=True`。
2. 投递 `{type:"state",connected:True}`。
3. 记录 `WebSocket connected`。
4. 同步调用 `session_begin()`，发送 `CLIENT_VOICE_CHAT_UPDATE`。

GUI 收到 state true 后：设置 `joy_connected=True`、状态点 `🟢`、连接按钮禁用且文案 `已连接`，底部状态 `🟢 已连接 JOYINSIDE, 等待会话就绪 ...`，对话日志 `JOYINSIDE 已连接`，原始帧日志 `state: connected=True`（`cloud_page.py:1185-1198`）。此时仍不是 `chat_ready`；后者要等 `SERVER_VOICE_CHAT_UPDATED`（`cloud_page.py:1254-1256`）。

### 7.4 disconnect 的精确语义

`JoyinsideClient.disconnect()` 不阻塞调用线程（`joyinside_client.py:187-207`）：

1. 立即 `_connected=False`，使 connected guard 不再阻止后续操作。
2. 立即 `_on_event=None`，旧线程此后所有事件（包括 close/state false）都不再投递。
3. 取 `_ws` 后立即把 `self._ws=None`；若本来没有 ws，直接返回。
4. 另起 daemon 线程，先尝试 `ws.keep_running=False`，再 `ws.close()`；两步各自吞掉所有异常。

页面“断开”按钮随后还会：丢弃整个 client（`self.joy=None`）、`chat_ready=False`、停止 pygame、启用连接按钮并改文案 `连接`、底部状态 `已断开`/idle（`cloud_page.py:1096-1104`）。它**没有**直接设置 `joy_connected=False` 或 `joy_state_var="🔴"`，而旧 client 的后续 state 又被屏蔽，因此手动断开后链路 pill 可能仍保留此前“已连接”外观，直到其他已排队 state 事件改变它；事件队列本身也不清空（`cloud_page.py:1096-1104,1185-1198`；`joyinside_client.py:187-207`）。

## 8. 上行 WSS 消息全集

### 8.1 `_send_json` 公共规则

- 仅当 `_ws` 非空且 `_connected=True` 才发送；否则记录 `未连接, 丢弃发送` 并返回 `False`（`joyinside_client.py:272-275`）。
- 使用 `json.dumps(obj, ensure_ascii=False)` 生成 TEXT，未自定义 separators；发送由一把 `threading.Lock` 串行化（`joyinside_client.py:70,276-280`）。
- send 异常记录 `send 失败: %s` 并返回 `False`；不投递 TX frame（`joyinside_client.py:277-282`）。
- 成功后投递 TX frame：`contentType=obj.contentType`，`summary=obj.content.eventType`（缺失为空），`raw` 为 `ensure_ascii=False, indent=2` 的 pretty JSON；返回 `True`（`joyinside_client.py:283-286,446-447`）。因此 TEXT 对话等无 eventType 的消息 summary 为空。
- `session mid` 由 `secrets.token_hex(16)` 生成，32 个小写 hex 字符（`joyinside_client.py:47-50,291`）。文字对话和 TTS 合成会为单条消息生成新的 mid，但不更新 `self._mid`（`joyinside_client.py:333-342,372-387`）。

### 8.2 建立/更新会话：CLIENT_VOICE_CHAT_UPDATE

`session_begin()` 每次都更新 `self._mid` 为新随机 32 hex，然后发送（`joyinside_client.py:288-313`）：

```json
{
  "mid": "<新session mid>",
  "contentType": "EVENT",
  "content": {
    "eventType": "CLIENT_VOICE_CHAT_UPDATE",
    "eventData": {
      "audio": {
        "binary": true,
        "output": {
          "codec": "mp3",
          "frameSizeMs": "20",
          "sampleRate": "16000",
          "enableOpusCbr": true
        },
        "input": {
          "codec": "opus",
          "sampleRate": "16000"
        }
      }
    }
  }
}
```

字段类型注意：`binary`、`enableOpusCbr` 是 JSON boolean；`frameSizeMs` 和两个 `sampleRate` 都是字符串（`joyinside_client.py:307-312`）。

当 sn/botId/deviceToken 齐全时，在 `eventData` 内与 `audio` 平级追加（`joyinside_client.py:291-312`）：

```json
"features": {
  "mcp": {
    "serverInfo": {
      "label": "jd-iot",
      "properties": {
        "did": "<sn>",
        "botId": "<botId>",
        "deviceToken": "Bearer <HS256 JWT>"
      }
    }
  }
}
```

`update_voice_config()` 使用当前 `self._mid`，无 mid 时记录 `无 session mid, 先开始会话` 并返回 `False`（`joyinside_client.py:344-351`）。基础消息为（`joyinside_client.py:352-370`）：

```json
{
  "mid": "<当前session mid>",
  "contentType": "EVENT",
  "content": {
    "eventType": "CLIENT_VOICE_CHAT_UPDATE",
    "eventData": {
      "audio": {
        "output": {
          "codec": "mp3",
          "sampleRate": "<字符串；可省略>"
        },
        "timbre": {
          "voiceSpeed": 1.0,
          "voiceVolume": 5.0,
          "voiceId": "<字符串>"
        }
      }
    }
  }
}
```

- `audio.output.codec` 永远先写 `mp3`；`sampleRate` 仅参数 truthy 时加入并转字符串（`joyinside_client.py:352-354`）。
- `voiceSpeed`、`voiceVolume` 仅 truthy 时加入并转 `float`；`voiceId` 仅 truthy 时加入并转字符串；timbre 没有任何字段时省略整个 `timbre`（`joyinside_client.py:355-363`）。float 转换异常不在该方法内捕获。
- 可选 `role_code` truthy 时，在 eventData 加 `"chat":{"roleCode":"<字符串>"}`（`joyinside_client.py:364-369`）。本页 TTS UI 不传 roleCode（`cloud_page.py:880-888`）。

### 8.3 打断：CLIENT_AUDIO_FINISH + CLIENT_INTERRUPT

`send_interrupt()` 依次发送两条消息，mid 都为当前 `self._mid`，均无 `eventData`（`joyinside_client.py:315-320`）：

```json
{"mid":"<mid>","contentType":"EVENT","content":{"eventType":"CLIENT_AUDIO_FINISH"}}
```

```json
{"mid":"<mid>","contentType":"EVENT","content":{"eventType":"CLIENT_INTERRUPT"}}
```

第一条返回值被忽略，方法返回第二条的布尔结果；即使第一条发送失败也继续尝试第二条（`joyinside_client.py:315-320`）。

### 8.4 真正文字对话：contentType=TEXT

`send_text_chat(text)` 要求当前 session mid 已存在，否则记录 `无 session mid, 先开始会话` 并返回 `False`（`joyinside_client.py:333-339`）。每个请求使用一个新的消息 mid，但不覆盖 session mid（`joyinside_client.py:340-342`）：

```json
{
  "mid": "<本请求新mid>",
  "contentType": "TEXT",
  "content": {
    "input": "<用户文本>"
  }
}
```

该通道才会触发智能体对话；`CLIENT_INPUT_TEXT_TO_SPEECH` 只是朗读文本，不触发智能体（`joyinside_client.py:322-342`）。

### 8.5 纯 TTS 请求

客户端保留两个入口：

1. `send_text_to_speech(text)`：使用当前 session mid，发送 `CLIENT_INPUT_TEXT_TO_SPEECH`，eventData 只有 `text`；无 mid 时告警并返回 False（`joyinside_client.py:322-331`）。
2. `send_tts_synthesis(text,pitch,emotion)`：页面实际使用；每次新请求 mid，不更新 session mid，eventData 如下（`cloud_page.py:886-888`；`joyinside_client.py:372-387`）：

```json
{
  "mid": "<本请求新mid>",
  "contentType": "EVENT",
  "content": {
    "eventType": "CLIENT_INPUT_TEXT_TO_SPEECH",
    "eventData": {
      "text": "<合成文本>",
      "pitch": 0.0,
      "emotion": "0"
    }
  }
}
```

`pitch` 仅在 `is not None` 时加入并转 float；`emotion` 仅在 truthy 时加入且转字符串。页面传字符串 `"0"`，其 truthy，所以默认情绪也会发送（`joyinside_client.py:379-386`；`cloud_page.py:886-888`）。两个入口均无 mid 时使用同一告警 `无 session mid, 先开始会话`（`joyinside_client.py:325-327,376-378`）。

### 8.6 有声书上行

三条消息均为 `contentType:"AUDIO_BOOK"`，含当前 `self._mid` 和额外毫秒时间戳字符串字段 `t`（`joyinside_client.py:389-415`）：

**AUDIO_BOOK_PLAY**（无 session mid 时告警并返回 False）：

```json
{
  "mid": "<session mid>",
  "t": "<毫秒时间戳字符串>",
  "contentType": "AUDIO_BOOK",
  "content": {
    "eventType": "AUDIO_BOOK_PLAY",
    "eventData": {
      "bookId": "<bookId>",
      "chapterId": "<chapterId>"
    }
  }
}
```

证据：`joyinside_client.py:389-399`。

**AUDIO_BOOK_STOP**：

```json
{
  "mid": "<session mid>",
  "t": "<毫秒时间戳字符串>",
  "contentType": "AUDIO_BOOK",
  "content": {
    "eventType": "AUDIO_BOOK_STOP",
    "eventData": {
      "bookId": "<bookId>",
      "chapterId": "<chapterId>",
      "progress": 0,
      "finish": false
    }
  }
}
```

`progress`、`finish` 是参数原值；默认 0/False。自然播完时页面传 `finish=True`，云端停止时传 False（`joyinside_client.py:401-409`；`cloud_page.py:1418-1420,1437-1440`）。该方法没有单独的无 mid guard，最终仍受 `_send_json` 的 connected guard 限制（`joyinside_client.py:272-275,401-409`）。

**AUDIO_BOOK_PING**：`eventData` 固定为空对象（`joyinside_client.py:411-415`）。

```json
{
  "mid": "<session mid>",
  "t": "<毫秒时间戳字符串>",
  "contentType": "AUDIO_BOOK",
  "content": {
    "eventType": "AUDIO_BOOK_PING",
    "eventData": {}
  }
}
```

## 9. 下行帧、原始帧摘要与事件分派

### 9.1 网络层收帧

| 帧/情况 | 行为 | 证据 |
|---|---|---|
| bytes/bytearray BINARY | 投递 RX frame：`contentType="BINARY"`、`summary="TTS mp3 %d bytes"`、`raw="<binary %d bytes>"`，并附原始 bytes `data` | `joyinside_client.py:250-258` |
| TEXT JSON 解析失败 | 记录 `JSON 解析失败: %s`，不投递 frame | `joyinside_client.py:259-263` |
| TEXT JSON 成功 | 读取 `code`（之后未使用）、`contentType`、`content`，生成摘要并投递 pretty raw | `joyinside_client.py:264-269` |
| 回调投递 | `_on_event=None` 时丢弃；回调自身异常被吞掉 | `joyinside_client.py:74-81` |

`_summarize_rx` 的规则（`joyinside_client.py:423-443`）：

| contentType | summary |
|---|---|
| 非 dict content | 空串 |
| `EVENT` | `content.eventType` |
| `ASR` | `<textType> <eventType>: <text>` |
| `AUDIO_BOOK` + `AUDIO_BOOK_PLAY` | `PLAY book=<bookId> chapter=<chapterId>` |
| 其他 `AUDIO_BOOK` | `eventType` |
| `TTS` | `audioBase64 len=<字符串长度>` |
| 其他 | contentType 原值 |

JSON `TTS.audioBase64` 只用于计算摘要长度，页面没有 base64 解码/播放分支；实际 MP3 播放路径是 BINARY 帧（`joyinside_client.py:250-258,441-443`；`cloud_page.py:1229-1244`）。

### 9.2 页面统一入口

- `_on_frame` 首先把 TX/RX 都写入“原始帧”，随后 TX 直接返回，不做业务处理（`cloud_page.py:1229-1233`）。
- RX BINARY 要求 data 是 bytes/bytearray；合成激活时追加到 `_synth_buf` 并更新最近音频时间，否则 `player.feed()`；处理后返回（`cloud_page.py:1234-1244`）。
- RX TEXT 再从 pretty raw 做一次 `json.loads`；失败静默返回。读取 `contentType/content/eventType/eventData`，随后按下列表格分派（`cloud_page.py:1245-1252`）。

### 9.3 EVENT 与其他 contentType 全表

| 判定 | 页面行为与精确文案 | 证据 |
|---|---|---|
| `EVENT / SERVER_VOICE_CHAT_UPDATED` | `chat_ready=True`；底部 `🟢 会话就绪, 可以发文字了`/ok | `cloud_page.py:1254-1256` |
| `EVENT / CFG_BOT_EVENT` | 从 `eventData.timbre.voiceId/voiceName` 学习音色；两者均非空才加入，label 不重复；若当前音色输入为空则选中它 | `cloud_page.py:1257-1270` |
| `EVENT / CALL_AGENT_START_EVENT` | 对话日志 `AI 开始处理 ...` | `cloud_page.py:1271-1272` |
| `EVENT / TTS_SENTENCE_START` | `_reply_inflight=True`；把 `eventData.text` 交给 AI 文本去重入口 | `cloud_page.py:1273-1275` |
| `EVENT / TTS_COMPLETE`，合成中 | 当前条保存并进入下一条 | `cloud_page.py:1276-1279` |
| `EVENT / TTS_COMPLETE`，非合成 | `_reply_inflight=False`；`player.play()` 为真记录 `(TTS 音频播放中 ... %d KB)`，否则记录 `(本轮无 TTS 音频, 跳过播放)`；底部均设 `AI 回复播放中 ...`/ok；若有等待前导 TTS 的书则开始下载 | `cloud_page.py:1279-1288` |
| `EVENT / COMPLETE`，合成中 | 直接返回；合成只由 TTS_COMPLETE 或 5 秒超时收尾 | `cloud_page.py:1289-1291` |
| `EVENT / COMPLETE`，非合成 | `_reply_inflight=False`；再次尝试 `player.play()`，为真记录 `(TTS 音频播放中 ...)`；底部 `🟢 会话就绪, 可以发文字了`/ok | `cloud_page.py:1292-1296` |
| `EVENT / CALL_AGENT_INTERRUPTED` | 对话日志 `-- AI 回复被打断 (服务端) --` | `cloud_page.py:1297-1298` |
| `EVENT / INTERRUPT` | 只有 `_reply_inflight=True` 才记录 `-- 打断上轮回复 --`；随后清该标志 | `cloud_page.py:1299-1303` |
| `EVENT / VOICE_CHAT_EXIT_EVENT` | `chat_ready=False`、停播放器、日志 `-- 对话结束 --`、底部 `已连接, 会话已结束`/ok | `cloud_page.py:1304-1308` |
| `EVENT / EMPTY_CONTENT` | 对话日志 `(空回复, 无内容)` | `cloud_page.py:1309-1310` |
| `EXCEPTION` | 对话日志 `服务端异常: code=%s %s`，取根 `code`、`msg` | `cloud_page.py:1311-1313` |
| `ASR` | `content.text` 非空时写 `[RX] AI(ASR): %s`，不做 AI 文本去重 | `cloud_page.py:1314-1317` |
| `AGENT` 且有 eventType | 对话日志 `AGENT: %s` | `cloud_page.py:1318-1322` |
| `AGENT` 且无 eventType | 把 `content.content` 交给 AI 文本去重入口 | `cloud_page.py:1319-1323` |
| `AUDIO_BOOK` | 进入第 12 节有声书分派 | `cloud_page.py:1324-1325` |
| 其他 | 原始帧仍有记录，对话页无额外处理 | `cloud_page.py:1229-1325` |

AI 文本去重只比较 `_last_ai_text`：空串忽略；与上一次显示文本完全相同则忽略，不同则记录 `[RX] AI: %s` 并更新。该值在新一轮对话开始时不清空，所以跨轮与上一条完全相同的文本也会被抑制（`cloud_page.py:409,1121-1137,1327-1333`）。

`chat_ready` 只是状态记录；发送、打断和合成的前置检查只看 `joy.connected`，不检查 `chat_ready`（`cloud_page.py:1148-1152,1254-1256`）。

## 10. 文字对话、打断与流式 MP3 播放

### 10.1 发送文字的实际顺序

点击“发送”或在输入框按 Return（非 Shift）后（`cloud_page.py:695-700,1121-1137`）：

1. `_require_connected()`：无 client 或 `joy.connected=False` 时弹警告，标题 `提示`，正文 `未连接, 请先点「连接」`，然后返回（`cloud_page.py:1148-1152`）。
2. 读取整个 Text 并 `.strip()`；空文本静默返回，不清空、不弹窗（`cloud_page.py:1124-1126`）。
3. 先 `send_interrupt()`，即上行 CLIENT_AUDIO_FINISH、CLIENT_INTERRUPT（`cloud_page.py:1127-1128`）。
4. 再 `session_begin()`，生成新 session mid 并重新建立会话配置（`cloud_page.py:1129-1131`）。
5. 再 `send_text_chat(text)`，发送真正 TEXT 对话（`cloud_page.py:1132`）。
6. 三步发送的布尔返回值都不检查；随后清空输入框、`_reply_inflight=False`、`player.begin()` 重置本轮音频收集（`cloud_page.py:1133-1135`）。
7. 对话日志 `[TX] 我: %s`，底部 `已发送, 等待 AI 回复 ...`/busy（`cloud_page.py:1136-1137`）。

### 10.2 手动打断

前置检查同发送。随后调用 `send_interrupt()`、`player.stop()`、清 `_reply_inflight`，对话日志 `-- 已打断 --`，底部 `已打断`/idle；不检查上行返回值，也不单独停止有声书状态机（`cloud_page.py:1139-1146`）。由于书和 TTS 共用 pygame music，stop 会停止当前 music；书线程后续如何上报取决于第 12 节条件（`cloud_page.py:1391-1421`）。

### 10.3 TtsPlayer 初始化与临时文件

- 初始化尝试 `import pygame` 和 `pygame.mixer.init()`；成功设 enabled，失败保存 `str(e)`，不向外抛（`cloud_page.py:191-208`）。
- `begin()` 清内存 buffer、`_started=False`，但不主动 stop 当前 music，也不重置 `_tts_played`；这样有声书播放中收到文字不会立即停书，后续 TTS 达到播放条件时才通过 load 顶替（`cloud_page.py:200-201,210-216,294-299`）。
- enabled 时临时文件首选 `<tempdir>/joyinside_tts_tmp.mp3` 并立即以 wb 截断；若旧文件被占用导致 OSError，换 `<tempdir>/joyinside_tts_<epoch_ms>.mp3`。第二次创建异常也吞掉（`cloud_page.py:217-231`）。
- `feed()` 在播放器不可用时直接返回，不累积对话播放 buffer；若 `_tmp=None` 会先 begin。随后数据同时追加到内存和 MP3 文件，文件异常吞掉（`cloud_page.py:233-246`）。

### 10.4 起播阈值与兜底

| 操作 | 精确行为 | 证据 |
|---|---|---|
| 预缓冲 | `TTS_START_THRESHOLD=8192` 字节；源码注释估计约 2.5 秒 MP3，实际判定只比较字节数 | `cloud_page.py:56-58,247` |
| 首次起播 | 未 started 且 buffer≥8192 时 load(tmp)+play；成功设 `_started=True`、`_tts_played=True`；异常吞掉 | `cloud_page.py:247-254` |
| 播放中继续收帧 | 只追加，不重启，避免 EOF 后重复开头 | `cloud_page.py:233-258` |
| complete 兜底 | disabled 或 tmp=None 返回 False；mixer busy 返回 True；已 started 或无 buffer 返回 False；否则 load+play、设两个标志并返回 True | `cloud_page.py:256-273` |
| 兜底异常 | 保存 `_error="play: %s"`，返回 False | `cloud_page.py:271-273` |
| stop | 仅调用 `pygame.mixer.music.stop()`，异常吞掉，不清 buffer/flags | `cloud_page.py:275-280` |
| 诊断大小 | `len(_buf)//1024` KB | `cloud_page.py:290-292` |

`play()` 在 mixer 正忙时直接返回 True，不区分忙的是当前 TTS、有声书还是试听；调用方因此可能记录“TTS 音频播放中”（`cloud_page.py:261-265,1276-1285`）。

## 11. TTS 单条、批量合成、保存与试听

### 11.1 启动条件与文本拆分

- 若 `_synth_active=True`，先弹信息框：标题 `提示`，正文 `合成进行中, 请等待完成`，并返回；该判断先于连接检查（`cloud_page.py:845-850`）。
- 未连接弹 `未连接, 请先点「连接」`；文本 `.strip()` 后为空时弹 `请输入要合成的文本`（`cloud_page.py:849-854,1148-1152`）。
- 批量：按行拆分，每行 strip，丢弃空行；若结果为空弹 `批量合成: 每行一条文本`；否则队列保存所有行，日志 `批量合成 %d 条 ...`（`cloud_page.py:855-861`）。
- 单条：整个文本作为一个队列元素，把所有换行符替换为中文逗号 `，`（`cloud_page.py:862-863`）。
- 序号归零后立即 `_synth_next()`；没有单独的取消按钮（`cloud_page.py:864-865`）。

### 11.2 每条合成流程

`_synth_next()`（`cloud_page.py:867-890`）：

1. 队列空则 `_synth_active=False`、状态 `完成`，日志 `合成完成, 文件目录: %s`，返回。
2. 弹出队首文本，序号加一；设 active=True、completed=False、清空当前音频 buffer、最近音频时间为当前 `time.time()`。
3. 读取参数，先调用 `update_voice_config(sample_rate, voice_speed, voice_volume, voice_id)`。
4. 再调用 `send_tts_synthesis(text, pitch=pitch or None, emotion=emotion or None)`。
5. 两个发送返回值都不检查；记录 `合成[%d]: %s`，日志文本最多前 24 个字符；状态 `合成中 %d: %s ...`，状态文本最多前 18 个字符。
6. 数值 float 转换异常、客户端调用异常没有在 `_on_synth/_synth_next` 局部捕获（`cloud_page.py:845-890`；`joyinside_client.py:344-387`）。

### 11.3 BINARY 收集与 5 秒超时

- 合成激活时，所有 RX BINARY 都无条件追加到当前条，不按 mid 过滤，也不送播放器；每帧把 `_synth_last_ts` 更新为当前时间（`cloud_page.py:1234-1243`）。
- 每次事件泵循环在调度下一拍之前检查：active 且 `time.time()-_synth_last_ts > 5`，记录 `合成[%d] 超时(5s 无音频), 结束本条` 并收尾当前条（`cloud_page.py:1157-1178`）。
- 计时从每条请求发起前开始；不是网络请求 timeout，而是“最近一帧距现在超过 5 秒”（`cloud_page.py:873-880,1170-1173`）。
- `TTS_COMPLETE` 收尾；`COMPLETE` 在合成中明确忽略。每个当前条由 `_synth_completed` 防重复收尾（`cloud_page.py:892-896,1276-1291`）。

### 11.4 保存和队列推进

`_synth_finish_current()`（`cloud_page.py:892-918`）：

1. 非 active 或已 completed 时直接返回；否则先置 completed。
2. 当前 buffer 为空：日志 `合成[%d] 无音频返回 (检查参数/服务端)`，不更新最后结果路径，直接下一条。
3. `os.makedirs(mp3_dir, exist_ok=True)` 的所有异常吞掉，随后仍尝试打开输出文件。
4. 按第 3.3 节算法选择不冲突路径，以 wb 写入整个 buffer。
5. 写文件异常：日志 `保存失败: %s`，直接下一条。
6. 成功：更新 `_last_synth_path`，日志 `合成[%d] 已保存: %s (%d KB)`（KB 为字节数整除 1024），状态格式 `已保存: %s`（此处 `%s=basename`），随后下一条。
7. 队列耗尽后状态会被 `_synth_next()` 改为 `完成`，但最后成功路径保留供试听（`cloud_page.py:867-872,914-920`）。

### 11.5 试听

- 没有最后成功路径或文件已不存在：信息框 `还没有合成结果, 先点「合成」`（`cloud_page.py:920-923`）。
- pygame 不可用：信息框 `pygame 不可用, 无法试听`（`cloud_page.py:924-928`）。
- 可用时直接对同一 `mixer.music` load 最后结果并 play，日志 `试听: %s`；load/play 异常只记 `试听失败: %s`（`cloud_page.py:929-933`）。没有停止/暂停/进度控件，也不避开正在播放的对话或有声书。

## 12. 有声书下载、播放、keepalive 与停止

### 12.1 触发入口和下行字段

页面没有独立的有声书选择/搜索控件；有声书由云端在对话过程中下发 `contentType=AUDIO_BOOK` 事件触发（`cloud_page.py:1324-1325,1335-1354`）。

**AUDIO_BOOK_PLAY**：从 `eventData` 读取（`cloud_page.py:1337-1349`）：

| 字段 | 默认值/用途 |
|---|---|
| `bookId` | 缺省空串 |
| `chapterId` | 缺省空串 |
| `audioURL` | 缺省空串，是实际 HTTP 下载 URL |
| `includeTTS` | 缺省 `True`；是否等待前导 TTS |

先记录 `云端下发播书: book=%s chapter=%s includeTTS=%s`，再以 `started=False` 保存为当前 `_book`。新 PLAY 会直接覆盖此前 `_book`，没有“已有书在下载/播放”的拒绝或停止旧 worker 分支（`cloud_page.py:1335-1346`）。`includeTTS` 为 falsy 时立即 `_start_book()`；truthy 时等待非合成路径的 `TTS_COMPLETE` 再开始（`cloud_page.py:1286-1288,1342-1349`）。`COMPLETE` 不会启动书；等待前导 TTS 没有独立超时（`cloud_page.py:1289-1296,1356-1365`）。

**AUDIO_BOOK_STOP**：记录 `云端下发停止播书` 并调用 `_stop_book()`（`cloud_page.py:1350-1352`）。

**AUDIO_BOOK_PANG**：是精确拼写 `PANG`，作为 keepalive ack 直接忽略；不是 `PONG`（`cloud_page.py:1353-1354`）。

### 12.2 开始条件与上行

`_start_book()` 在以下任一情况直接返回：无 `_book`、URL 为空、已经 started（`cloud_page.py:1356-1360`）。否则先把 `started=True`，记录 `开始播书: 上行 AUDIO_BOOK_PLAY, 下载章节音频 ...`，有 client 时发送 `book_play(bookId,chapterId)`，再启动 daemon 下载线程（`cloud_page.py:1361-1365`）。URL 为空时不会下载，且没有错误弹窗/日志或重试（`cloud_page.py:1356-1365`）。

### 12.3 下载与起播

后台 worker 精确流程（`cloud_page.py:1367-1390`）：

1. 临时路径固定为 `<tempdir>/joyinside_book_tmp.mp3`。
2. `requests.get(audioURL, stream=True, timeout=30)`，标量 30 秒；调用 `raise_for_status()`，与 getToken/register 不同。
3. 以 wb 写整个临时文件，`iter_content(chunk_size=16384)`，空 chunk 跳过。虽然下载采用 stream，页面是**完整下载后才起播**，不是边下边播。
4. pygame 不可用则日志 `pygame 不可用, 无法播放有声书` 并 return，finally 清理书状态。
5. 起播前等待当前 music 不 busy：最多 150 次，每次 sleep 0.1 秒，即最多约 15 秒；超时后仍继续 load 书并替换当前 music（`cloud_page.py:1383-1389`）。
6. load(tmp)+play，记录 `🎵 有声书开始播放`，随后 `_book_pinging=True` 进入 keepalive/完成检测循环。

### 12.4 播放中 PING 与 TTS 顶替恢复

循环条件为 `_book_pinging=True` 且 `self.joy` 非空且 `joy.connected=True`（`cloud_page.py:1391-1394`）：

1. 每轮先尝试 `book_ping()`，异常吞掉；再 sleep 1 秒。因此目标节奏约为 1 秒一次，与源码注释的固件 `BOOK_PING_INTERVAL_MS=1000` 对齐（`cloud_page.py:1367-1369,1393-1398`）。
2. sleep 后 music 仍 busy 就继续下一轮。
3. music 不 busy 且 `player.tts_was_playing()` 为真，认为书被 TTS 顶替：清 tts 标志，等待 TTS 不 busy，最多 600×0.1 秒≈60 秒；若仍在 ping 且 `self._book is b`，重新 load 同一个临时文件并 play，异常吞掉；随后继续循环。GUI 从头恢复，源码注释明确这不是设备的断点恢复（`cloud_page.py:1401-1416`）。
4. music 不 busy 且没有 tts 顶替标志则跳出循环（`cloud_page.py:1399-1417`）。
5. 退出循环后，只要 `self.joy` 非空、仍 connected 且 `self._book is b`，就发送 `book_stop(..., progress=0, finish=True)`；随后记录 `有声书播放结束`（`cloud_page.py:1418-1421`）。该判断本身不另设“自然 EOF”标志。
6. 任何下载/播放外层异常都投递原始帧日志事件：`播书失败: %s`、level E（`cloud_page.py:1422-1423`）。
7. finally 总是 `_book_pinging=False`；若当前 `_book is b`，清 `_book=None`（`cloud_page.py:1424-1427`）。

`_tts_played` 只在 TTS 真正起播时置真，在书顶替恢复时清零；`TtsPlayer.begin()` 不清它，重写时需保留这一参照行为或显式记录差异（`cloud_page.py:210-216,247-253,266-270,294-299,1404-1406`）。

### 12.5 云端停止

`_stop_book()` 顺序为（`cloud_page.py:1429-1441`）：

1. `_book_pinging=False`。
2. 若 pygame 可用，music.stop；异常吞掉。
3. 取出 `_book` 后立即把 `_book=None`，防止下载线程把它误判为自然播完再发 finish=True。
4. 若此前有书且 client 仍 connected，发送 `book_stop(bookId,chapterId,progress=0,finish=False)`。
5. 无论是否有书，都记录 `有声书已停止`。

正在执行的 HTTP 下载没有取消句柄；停止标志作用于播放/ping 循环，worker 是 daemon 线程（`cloud_page.py:1365-1378,1424-1440`）。若 STOP 到达时仍在下载，worker 在下载结束后不会重新检查 `_book is b` 或 `_book_pinging`，仍会 load/play、记录开始播放并重新把 `_book_pinging=True`；后续顶替恢复、finish 上报和 finally 清 `_book` 才带 `self._book is b` 检查（`cloud_page.py:1373-1393,1404-1427,1437-1439`）。因此“停止”不等于取消尚未完成的下载或阻止其随后起播。

## 13. 对话日志、原始帧日志与状态文案

### 13.1 普通日志格式

时间戳为本机当前时间 `HH:MM:SS.mmm`，通过 `strftime("%H:%M:%S.%f")[:-3]` 生成（`cloud_page.py:1446-1452`）。

| 类别 | level 值 | 每行格式 | 颜色 tag |
|---|---|---|---|
| 用户 | `me` | `[HH:MM:SS.mmm] <msg>\n` | me/info |
| AI | `ai` | `[HH:MM:SS.mmm] <msg>\n` | ai/ok |
| 系统 | `sys` | `[HH:MM:SS.mmm] <msg>\n` | sys/muted |
| 客户端/错误 | I/W/E/D 或其他 | `[HH:MM:SS.mmm] <prefix> <msg>\n`；未知 level 归 I | 无上述 tag |

证据：`cloud_page.py:1035-1040,1446-1459`。写入后禁用编辑并 `see(END)` 自动滚到底（`cloud_page.py:1460-1463`）。

### 13.2 原始帧格式

每帧格式为（`cloud_page.py:1465-1475`）：

```text
[HH:MM:SS.mmm] ↑ TX [<contentType>] <summary>
<pretty raw>
------------------------------------------------------------
```

RX 方向为 `↓ RX`；分隔线是 60 个 `-`。raw 后保留换行，再追加分隔线换行。BINARY raw 是 `<binary N bytes>`，不是 hex dump；TX TEXT 消息 raw 是 indent=2 JSON（`joyinside_client.py:250-269,283-286,446-447`；`cloud_page.py:1465-1475`）。

客户端 `type="log"` 的 I/W/E 信息全部进入“原始帧”页，不进入“对话”页；事件处理异常也写原始帧（`cloud_page.py:1161-1167,1180-1184`）。

### 13.3 截断策略

两种日志使用同一常量：超过 `LOG_MAX_LINES=8000` 行时，从开头删除到 `当前行数-MAX_VIEW_LINES` 行，`MAX_VIEW_LINES=6000`，随后禁用编辑并滚到底；不是每次固定只删一行（`cloud_page.py:30-33,1460-1463,1476-1479`）。

### 13.4 状态与提示文案汇总

| 时机 | 文案 | 证据 |
|---|---|---|
| 初始/底部 | `就绪` | `cloud_page.py:442-447` |
| 保存成功 | `凭据已保存` | `cloud_page.py:569-575` |
| 重载成功 | `凭据已重新加载` | `cloud_page.py:577-581` |
| 清 botId | `botId 已清除, 下次连接自动重新获取` | `cloud_page.py:583-592` |
| 点击连接 | `连接中 ...` | `cloud_page.py:1066-1069` |
| WSS 线程已启动 | `WSS 连接中, 等待会话就绪 ...` | `cloud_page.py:1088-1089` |
| state connected | `🟢 已连接 JOYINSIDE, 等待会话就绪 ...` | `cloud_page.py:1188-1192` |
| 会话就绪 | `🟢 会话就绪, 可以发文字了` | `cloud_page.py:1254-1256,1292-1296` |
| 发送文字后 | `已发送, 等待 AI 回复 ...` | `cloud_page.py:1136-1137` |
| TTS_COMPLETE | `AI 回复播放中 ...` | `cloud_page.py:1280-1285` |
| 手动打断 | `已打断` | `cloud_page.py:1139-1146` |
| 会话退出 | `已连接, 会话已结束` | `cloud_page.py:1304-1308` |
| state false/手动断开 | `已断开` | `cloud_page.py:1096-1104,1193-1198` |
| 批量完成 | `完成` | `cloud_page.py:867-872` |

## 14. 事件泵、线程、重连与关闭

### 14.1 GUI 事件队列

客户端事件形态包括 `log/state/token/frame`，页面另有 `token_clear/connect_done`（`joyinside_client.py:56-65`；`cloud_page.py:1078-1093,1180-1227`）。

| type | 关键字段 | 页面处理 |
|---|---|---|
| `log` | level,msg | 写原始帧日志 |
| `state` | connected | 更新链路、按钮、底部状态；false 时清 chat_ready |
| `token` | accessToken,botId | 校验 botId、更新凭据并保存；accessToken 不使用 |
| `token_clear` | 无 | 清 UI botId 并尝试保存 |
| `connect_done` | 无 | `_connecting=False`，重新启用连接按钮 |
| `frame` | dir,contentType,summary,raw，可选 data | 原始帧全量 + RX 业务分派 |

证据：`cloud_page.py:1180-1227`。

### 14.2 泵节拍与异常隔离

- 常量：`REFRESH_MS=50`，`IDLE_REFRESH_MS=200`（`cloud_page.py:30-31`）。
- 每拍持续 `get_nowait()` 直到 queue.Empty；单个 `_handle_event` 异常会 `traceback.print_exc()`，并写原始帧 `事件处理异常: %s`，不会杀死整个泵（`cloud_page.py:1157-1169`）。
- 排空后执行合成 5 秒超时检查（`cloud_page.py:1170-1173`）。
- busy 条件为 `joy_connected or _connecting or _synth_active or _book_pinging or not event_q.empty()`；busy 下一拍 50 ms，否则 200 ms（`cloud_page.py:1174-1178`）。
- 网络回调都在 worker 线程触发，客户端约定通过 callback 投递；页面队列是 GUI 分派边界（`joyinside_client.py:53-81`）。连接 worker 在 `joy.connect()` 后直接调用一次 `_set_status("WSS 连接中...")`，源码没有为这一调用再排队（`cloud_page.py:1070-1094`）。

### 14.3 连接失败与 `_connecting` 的参照行为

- `_on_connect.worker` 内同步异常（包括 getToken/register）会投递原始帧 `连接失败: %s`（level E），再投 `connect_done`；GUI 将 `_connecting=False` 并启用按钮（`cloud_page.py:1090-1094,1223-1225`）。该失败分支不调用 `_set_status`，所以底部状态不会在此被改成 err/失败文案（`cloud_page.py:1066-1069,1089-1094,1223-1225`）。
- 成功路径在 `joy.connect()` 和设置 WSS 状态后结束，**没有投递 `connect_done`**（`cloud_page.py:1070-1094`）。state connected/disconnected 的处理也不清 `_connecting`（`cloud_page.py:1185-1198`）。
- 因而一次成功发起连接后 `_connecting` 会保持 True；手动“断开”也不清它（`cloud_page.py:1096-1104`）。下一次点击连接会在首个 guard 直接返回（`cloud_page.py:1057-1061`）。这是参照实现的实际手动重连限制，不是自动重连机制。
- 异步 WSS 建连/签名错误发生在 client 自己的 `_run` 线程，不会抛回上述 worker，因此也不会由该 worker 补发 `connect_done`（`joyinside_client.py:209-232`；`cloud_page.py:1070-1094`）。
- 客户端层本身允许旧 `_thread` 已结束时再次 `connect()`，但页面层的 `_connecting` guard 如上限制了一键按钮；没有后台自动调用 connect（`joyinside_client.py:180-185`；`cloud_page.py:1057-1094`）。

### 14.4 state false 与手动断开的差异

收到 client state false 时，页面会清 `joy_connected/chat_ready`、红点、启用按钮、设 `连接` 和 `已断开`，并写 `state: connected=False` 原始帧日志；不会丢弃 `self.joy`、停播放器或停止书（`cloud_page.py:1185-1198`）。

手动“断开”则丢弃 client、停播放器、清 chat_ready，但通过 `_on_event=None` 阻止旧线程后续事件，且不按 state false 路径更新红点；也没有显式 `_book_pinging=False`、清 `_synth_active` 或清事件队列（`cloud_page.py:1096-1104`；`joyinside_client.py:187-207`）。书循环会因 `self.joy=None` 在下一轮退出，finally 清自己的书状态；正在下载的 requests 调用不因此立即取消（`cloud_page.py:1367-1378,1391-1427`）。

### 14.5 主窗口 shutdown

`shutdown()` 的实际步骤（`cloud_page.py:1514-1526`）：

1. `_book_pinging=False`。
2. 若有 joy，尝试 disconnect，所有异常吞掉，然后 `self.joy=None`。
3. 尝试 player.stop，异常吞掉。

没有 join 网络/下载线程、没有取消 `after` 事件泵、没有显式停止合成、没有删除 TTS/有声书临时文件；daemon 线程随进程退出（`cloud_page.py:1070-1094,1365-1369,1514-1526`；`joyinside_client.py:180-207`）。docstring 虽写“停掉有声书下载线程”，代码实际只清 ping 标志，并未提供下载取消操作，以代码行为为准（`cloud_page.py:1514-1526`）。

## 15. 异常处理对照表

| 位置 | 捕获/传播行为 | 证据 |
|---|---|---|
| 配置读取 | 文件不存在、JSON 解码错误、OSError 回默认值；根类型错误未防护 | `config.py:44-57` |
| 配置保存按钮 | 所有异常弹 `保存失败` | `cloud_page.py:569-575` |
| 清 botId/token_clear/token 保存 | 保存异常全部吞掉 | `cloud_page.py:583-591,1199-1221` |
| pygame 初始化 | 所有异常转为 unavailable 和错误文本 | `cloud_page.py:202-208` |
| TTS 临时文件/写帧/起播/stop | 多数异常吞掉；`play()` 异常记录到 player.error | `cloud_page.py:217-280` |
| 试听 | 所有异常写 `试听失败: %s` | `cloud_page.py:920-933` |
| 合成 mkdir | 异常吞掉，继续尝试写文件 | `cloud_page.py:901-910` |
| 合成写文件 | 异常写 `保存失败: %s`，继续队列 | `cloud_page.py:907-913` |
| 合成参数转换/客户端调用 | 页面局部没有 try；数值转换异常可向上传播 | `cloud_page.py:867-890`；`joyinside_client.py:344-387` |
| getToken/register | 业务失败抛 ValueError/RuntimeError；requests/JSON 异常直接传播；HTTP 状态不主动 raise | `joyinside_client.py:87-155` |
| 一键连接 worker | 同步异常写 `连接失败: %s` 并发 connect_done | `cloud_page.py:1070-1094` |
| WSS 签名 URL | 异常仅写 `建连失败: %s` 并返回 | `joyinside_client.py:209-214` |
| WSS run_forever | 异常写 `WSS 异常: %s`，finally 发 state false | `joyinside_client.py:224-232` |
| WSS JSON | loads 异常写 `JSON 解析失败: %s`；其后按 dict 使用 root | `joyinside_client.py:259-269` |
| WSS send | 异常写 `send 失败: %s` 并返回 False | `joyinside_client.py:272-286` |
| disconnect | close 各步异常吞掉，事件回调立即失效 | `joyinside_client.py:187-207` |
| 页面事件分派 | 每事件异常打印 traceback 并写 `事件处理异常: %s`，泵继续 | `cloud_page.py:1157-1169` |
| 页面对 raw 再解析 | 异常静默返回 | `cloud_page.py:1245-1248` |
| 有声书 worker | 外层异常写 `播书失败: %s`，finally 清状态；Ping/恢复 load 等局部异常吞掉 | `cloud_page.py:1367-1427` |
| 有声书停止/shutdown | music/disconnect 异常吞掉 | `cloud_page.py:1429-1441,1514-1526` |

## 16. 协议与超时常量速查

| 类别 | 常量/值 | 证据 |
|---|---|---|
| HTTP | getToken/register timeout=10 秒 | `joyinside_client.py:111-113,142-143` |
| 有声书下载 | timeout=30 秒，chunk=16384 字节 | `cloud_page.py:1370-1378` |
| WSS 心跳 | ping_interval=15 秒，ping_timeout=10 秒 | `joyinside_client.py:30-33,224-227` |
| WSS 建连 | 常量 5000 ms 仅定义未使用 | `joyinside_client.py:33,217-227` |
| 合成空闲收尾 | 最近 BINARY 超过 5 秒 | `cloud_page.py:1170-1173` |
| 事件泵 | 50 ms / 200 ms | `cloud_page.py:30-31,1174-1178` |
| TTS 对话起播 | 8192 字节 | `cloud_page.py:56-58,247-254` |
| 书 keepalive | 每轮 PING 后 sleep 1 秒 | `cloud_page.py:1367-1369,1391-1398` |
| 书等待前导音频 | 150×0.1 秒≈15 秒上限 | `cloud_page.py:1383-1387` |
| 书等待顶替 TTS | 600×0.1 秒≈60 秒上限 | `cloud_page.py:1404-1409` |
| 日志 | >8000 行时裁到约 6000 行 | `cloud_page.py:30-33,1460-1461,1476-1477` |
| 会话音频输出 | codec=mp3，frameSizeMs=`20`，sampleRate=`16000`，enableOpusCbr=true，binary=true | `joyinside_client.py:307-312` |
| 会话音频输入 | codec=opus，sampleRate=`16000` | `joyinside_client.py:307-312` |
| WSS feature | `interruptCleanAsrBuf=true`、`feature=AUDIO_BOOK_V2` | `joyinside_client.py:173-177` |
| 设备注册 | type=`PHYSICAL_ROBOT`、name=`JD_AIoT`、resourceAuthedList=`[WANG_YI_CLOUD]` | `joyinside_client.py:129-136` |
| MCP | label=`jd-iot`，deviceToken=`Bearer <JWT>` | `joyinside_client.py:296-303` |
| 有声书服务回执 | `AUDIO_BOOK_PANG` | `cloud_page.py:1353-1354` |

## 17. 功能验收清单

### 17.1 页面与控件

- [ ] 上控制区/下日志区可拖动分栏，底部状态条始终占位，初值和最小尺寸符合第 1 节（`cloud_page.py:433-491`）。
- [ ] 凭据卡默认折叠，7 个字段、3 个按钮、botId 标签和全部提示逐字一致（`cloud_page.py:493-592`）。
- [ ] 文字对话卡含连接/断开、链路 pill、文本框、发送/打断；Return 与 Shift+Return、滚轮行为一致（`cloud_page.py:599-700`）。
- [ ] TTS 卡含单条/批量/试听、状态、文本、6 组参数和说明，默认值/候选值一致（`cloud_page.py:702-843`）。
- [ ] 完整内置音色表、默认小犀、情绪与音调表一致，CFG_BOT_EVENT 可去重补项（`cloud_page.py:60-181,1257-1270`）。
- [ ] 对话/原始帧两个日志页、空状态、滚动条、主题色和底部 pill 状态映射一致（`cloud_page.py:935-1052,1481-1512`）。

### 17.2 凭据与鉴权

- [ ] credentials.json 路径、默认值、缺省合并、UTF-8 读写和异常回退一致（`config.py:18-67`）。
- [ ] 保存/重载/清 botId、输入 trim、连接指纹和 32 位小写 hex 落盘校验一致（`cloud_page.py:565-592,1072-1087,1199-1222`）。
- [ ] 四键/五键小写排序 HMAC-MD5 拼接与输出逐位一致（`crypto.py:19-47`）。
- [ ] deviceId 的 `sn#md5(sn)`、可选 HS256 JWT 的原始 JSON/base64url/签名格式一致（`crypto.py:50-82`；`joyinside_client.py:128-136,296-303`）。
- [ ] getToken/register URL、Header、JSON 字段、10 秒 timeout、成功判定和错误文本一致（`joyinside_client.py:25-26,87-155`）。
- [ ] accessToken 只用于 Bearer 和事件，不写入凭据文件；botId 自动保存（`joyinside_client.py:137-155`；`cloud_page.py:1207-1222`）。

### 17.3 WSS 与会话

- [ ] WSS URL 的 10 个查询参数及顺序、UUID/sessionId、五键签名一致（`joyinside_client.py:158-178`）。
- [ ] daemon 网络线程、15/10 秒心跳、on_open 先发 state 再 session_begin 一致（`joyinside_client.py:180-240`）。
- [ ] audio-only 与 features.mcp 两种 CLIENT_VOICE_CHAT_UPDATE JSON 逐字段一致（`joyinside_client.py:288-313`）。
- [ ] update_voice_config 的字段类型、可选项、roleCode 扩展和无 mid 行为一致（`joyinside_client.py:344-370`）。
- [ ] `_send_json` 的连接 guard、锁、TEXT JSON、TX 原始帧和 send 失败行为一致（`joyinside_client.py:272-286,446-447`）。
- [ ] chat_ready 等会话事件、状态和文案一致，且发送 guard 不误加 chat_ready 限制（`cloud_page.py:1148-1152,1254-1325`）。

### 17.4 文字对话、打断与播放

- [ ] 发送前依次 INTERRUPT、session_begin、TEXT chat，文本 trim、输入清空和日志状态一致（`cloud_page.py:1121-1137`）。
- [ ] TEXT chat 每请求新 mid 但不覆盖 session mid，event 结构无多余字段（`joyinside_client.py:333-342`）。
- [ ] 打断严格发送 AUDIO_FINISH 后 INTERRUPT，停本地 music、清在途标志并记录文案（`cloud_page.py:1139-1146`；`joyinside_client.py:315-320`）。
- [ ] AGENT/TTS 字幕去重、ASR/EXCEPTION/EMPTY_CONTENT 等全部下行分支一致（`cloud_page.py:1245-1333`）。
- [ ] pygame 不可用降级、临时文件、8192 字节起播、complete 兜底、不重启防重复等一致（`cloud_page.py:191-299`）。

### 17.5 TTS 合成与试听

- [ ] 单条换行转中文逗号、批量逐行 trim 去空、防重入与空文本提示一致（`cloud_page.py:845-865`）。
- [ ] 每条先更新 voice config 再发合成；pitch float、emotion 字符串、请求新 mid 一致（`cloud_page.py:867-890`；`joyinside_client.py:344-387`）。
- [ ] 合成 BINARY 独立收集、TTS_COMPLETE 收尾、COMPLETE 忽略、5 秒无帧超时一致（`cloud_page.py:1170-1173,1234-1244,1276-1291`）。
- [ ] 文件名清洗、冲突序号、mp3 目录、无音频/保存失败继续队列和最后路径一致（`cloud_page.py:44-53,892-918`）。
- [ ] 试听所有前置提示、load/play、日志和异常处理一致（`cloud_page.py:920-933`）。

### 17.6 有声书

- [ ] AUDIO_BOOK_PLAY 四字段、includeTTS 默认/等待规则、PANG 忽略和云端 STOP 一致（`cloud_page.py:1335-1354`）。
- [ ] 开始前去重、上行 PLAY、30 秒流式下载、16 KiB chunk、完整写临时 MP3 后播放一致（`cloud_page.py:1356-1390`）。
- [ ] 前导等待 15 秒上限、1 秒 PING、TTS 顶替后最多等 60 秒并从头恢复一致（`cloud_page.py:1383-1417`）。
- [ ] 循环退出后的 finish=True 条件、云端停止 finish=False、_book=None 防误报一致（`cloud_page.py:1418-1441`）。
- [ ] 下载/播放异常、pygame 缺失和 finally 清状态行为一致（`cloud_page.py:1379-1382,1422-1427`）。

### 17.7 日志、事件与关闭

- [ ] 对话/原始帧格式、毫秒时间戳、方向符号、60 连字符、颜色与自动滚动一致（`cloud_page.py:1446-1479`）。
- [ ] 8000/6000 行截断、客户端日志只进原始帧、BINARY 占位摘要一致（`cloud_page.py:30-33,1180-1184,1460-1479`；`joyinside_client.py:250-269`）。
- [ ] 50/200 ms 自适应事件泵、单事件异常隔离、队列事件类型处理一致（`cloud_page.py:1157-1227`）。
- [ ] 无自动重连；成功路径 connect_done 缺失导致的 `_connecting` 参照行为被明确记录/验收（`cloud_page.py:1057-1094,1223-1225`）。
- [ ] state false、手动断开、旧回调失效和潜在重复 state false 的语义一致（`cloud_page.py:1096-1104,1185-1198`；`joyinside_client.py:187-245`）。
- [ ] shutdown 仅清书 ping、断开、丢弃 client、停 music；不虚构 join、下载取消或临时文件清理（`cloud_page.py:1514-1526`）。
