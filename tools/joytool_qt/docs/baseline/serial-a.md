# serial_page.py 功能基线碎片（第 1-1100 行）

| 编号 | 功能点 | Python 出处 | 操作路径/输入 | 验收方式 |
| --- | --- | --- | --- | --- |
| SER-A-001 | 本页全部配色在启动时按当前主题重新映射，默认主题为 dark | serial_page.py:146;serial_page.py:149-185;serial_page.py:486 | 页面初始化时调用配色映射函数，从 theme.colors()/theme.level_colors() 取 bg/text/muted/card/elevated/border/accent/select/panel/status_bg 等角色，覆盖本文件顶部的兜底颜色常量；默认主题名 `dark` | 截图对照：分别在深色/浅色主题下打开本页，底色、卡片、按钮、日志等级色随之变化；单测 test_load_palette：桩 theme.colors 后断言 LEVEL_COLOR 与 theme.level_colors() 相等、BG_COLOR 等于桩返回的 bg |
| SER-A-002 | 自动定位 ESP-IDF 工程根目录（最近一个同时有 CMakeLists.txt 与 main/ 的上级目录） | serial_page.py:186-199 | 启动时以 exe 所在目录（打包运行）或脚本所在目录（源码运行）为起点逐级向上；命中条件为同时存在 CMakeLists.txt 文件与 main 目录；直到盘根仍无命中时返回起点上两级 | 单测 test_default_project_root：在临时目录造 CMakeLists.txt+main/ 后断言返回该目录；全程无命中时断言返回起点上两级（疑似缺陷：找不到工程根时静默回退到上两级且不提示，用户看到的编译目录可能不是工程目录，证据 serial_page.py:194） |
| SER-A-003 | 编译/烧录按钮文字固定为「编译 / 烧录 / 编译+烧录」，构建前 dot-source 指定 ESP-IDF PowerShell 配置 | serial_page.py:201-202 | 监视页编译/烧录工具栏三个按钮；标签表 `build→编译`、`flash→烧录`、`buildflash→编译+烧录`；构建环境固定为 `C:\Espressif\tools\Microsoft.v5.5.4.PowerShell_profile.ps1`（dot-source 后设 IDF_PATH/venv/ninja 并提供 idf.py） | 截图对照三个按钮文字；真机点「编译」后构建成功输出 `Project build complete.`；把该 profile 路径改名后点「编译」，日志出现失败且不显示成功 |
| SER-A-004 | 日志与 commands.json 保存到程序所在目录（源码运行=脚本目录，打包运行=exe 目录） | serial_page.py:288-294 | 未打包时取本文件所在目录；PyInstaller 打包后取 sys.executable 所在目录，避开 onefile 临时解包目录；目录下另有 logs 子目录存日志 | 单测 test_app_dir：monkeypatch sys.frozen 与 sys.executable 后断言返回 exe 目录；源码模式下断言返回 D:\Work\joyinside-esp32s3-tk\tools\joytool |
| SER-A-005 | 启动时自动探测并选中 ESP32 原生 USB 串口（VID 0x303A） | serial_page.py:45;serial_page.py:304-309;serial_page.py:611 | 页面初始化调用刷新端口并带自动识别标志；探测逻辑取 comports() 中第一个 vid 等于 0x303A 的设备名，无匹配返回 None（此时不自动选中） | 单测 test_detect_esp32_port：桩 comports 返回 [VID 0x303A 的 COM7, VID 0x1A86 的 COM3] 断言 COM7；全部非 0x303A 断言 None |
| SER-A-006 | 串口下拉框列出本机全部串口设备名 | serial_page.py:312-313;serial_page.py:611 | 页面初始化刷新端口列表，元素取 comports() 的 device 字段，顺序即系统枚举顺序 | 单测 test_list_ports：桩 comports 返回 COM3/COM7 断言结果等于 ["COM3","COM7"]，且与下拉框候选一致 |
| SER-A-007 | 未手动选波特率时默认 115200 | serial_page.py:46;serial_page.py:494 | 页面初始化把波特率置为 DEFAULT_BAUD=115200；用户改选后以所选值为准 | 单测 test_default_baud：新页面实例断言 baud == 115200；截图对照波特率输入框初始值 115200 |
| SER-A-008 | 从日志行首标记解析等级，支持三种固件日志格式，识别不出归 RAW | serial_page.py:255-259;serial_page.py:316-327 | 每行入视图前解析：旧 joyinside `[I][…`、新 joyinside `I [07-28 01:54:26.338] tag:`、ESP_LOG `I (12345) tag:`；字母限大写的 V/D/I/W/E，其它一律 RAW | 单测 test_parse_level：`"[W][x"`→W、`"E [07-28 01:54:26.338] tag:"`→E、`"D (123) tag:"`→D、`"hello"`→RAW、`"i [x"`→RAW |
| SER-A-009 | 等级过滤复选框六项，初值只关 VERBOSE（VERBOSE/DEBUG/INFO/WARN/ERROR/RAW 六项） | serial_page.py:64-68;serial_page.py:582 | 复选框显示全称，内部用单字母 V/D/I/W/E/RAW；初值布尔为 `lv != "V"`，即 VERBOSE 未勾选、其余五项勾选 | 启动截图对照六项勾选状态；单测 test_level_vars_default：断言 level_vars["V"].get() is False 且 D/I/W/E/RAW 均为 True（待确认：缺 2201 行段是否重新设置 VERBOSE 复选框的证据，本段初值为未勾选，与 serial-c 碎片 SER-C-005「默认全选」不一致） |
| SER-A-010 | 搜索输入防抖 200ms，且「仅匹配」开关默认关闭 | serial_page.py:110;serial_page.py:585;serial_page.py:587;serial_page.py:589-590 | 搜索框键入后在停顿满 200ms 才应用过滤，期间不逐键重渲染；防抖句柄存在 `_search_after`；「仅匹配」初值 False，即默认只高亮命中行、不隐藏其它行 | 单测 test_search_debounce_200：连续键入 5 字符后立即断言未过滤，推进 200ms 后断言只应用一次；断言 only_match_var 初值 False |
| SER-A-011 | 日志视图刷新节拍：活跃 20ms、空闲 100ms、串口未打开 200ms，单帧最多消费 2000 行 | serial_page.py:49;serial_page.py:56-58;serial_page.py:612 | 页面初始化以 20ms 间隔自循环刷新；无新数据降到 100ms；串口未打开降到 200ms；单帧上限 MAX_PER_TICK=2000 行，超出部分留到下一帧 | 单测 test_drain_max_per_tick：一次入队 5000 行，调用一次刷新断言视图只新增 2000 行，连续三次后 5000 行全部到位 |
| SER-A-012 | 窗口缩放/最小化期间暂缓日志插入，最小化时暂停渲染 | serial_page.py:568-573;serial_page.py:613 | 绑定 `<Configure>`；最近一次缩放/拖动后的 200ms 内暂缓插入文本；最小化置可见标志为 False 暂停渲染；视口上滚离开底部后关闭自动跟随 | 真机按住窗口边框连续缩放：日志区不抖动，松手后新增行补入且行序不乱；单测 test_render_paused_when_hidden：置可见标志 False 后灌 100 行断言视图总行数不变 |
| SER-A-013 | 底部状态栏分段显示连接态、累计行数、日志文件大小与暂停标记，0.5s 刷新且各段未变不重绘 | serial_page.py:59;serial_page.py:502-505;serial_page.py:573-579 | 每 STATUS_INTERVAL_S=0.5s 刷新一次；四段文本各自与上次值比较，相同则跳过设置；日志文件大小做了缓存，不每帧查盘 | 单测 test_status_segments_dedup：把四段上次值置为当前文本后触发刷新，断言四段控件未发生 set（monkeypatch 计数为 0）；真机截图对照状态栏四段同时可见 |
| SER-A-014 | 已连接但超过 30s 无日志时提示「等待日志输出」，且只提示一次 | serial_page.py:60;serial_page.py:498 | 空闲判定阈值 IDLE_SEC=30.0 秒；触发后把 idle_notified 置位，避免每帧重复提示 | 真机连上空口（或设备静默）不发数据，30s±2s 内出现「等待日志输出」且 60s 内只出现一次；单测：把最后活动时间回拨 31s 后调一次轮询断言提示一次，再调一次断言不再提示 |
| SER-A-015 | 断线后按 1.0s 间隔反复重连，等待期间仍处于「已启动监视」状态 | serial_page.py:61;serial_page.py:495 | 重连间隔 RECONNECT_SEC=1.0；重连等待期间 active 保持 True，connected 为 False | 真机拔线后串口打开调用每 1.0s±0.3s 发生一次（可用桩串口计数：3s 内约 3 次），等待上线提示只出现一次；插回线不点按钮自动恢复显示日志 |
| SER-A-016 | 日志文件按单文件 20MB 轮转，另保留 10 个备份（合计约 220MB） | serial_page.py:47-48;serial_page.py:503-505 | 单文件上限 LOG_MAX_BYTES=20*1024*1024；备份份数 LOG_BACKUP=10；断开/重连时关闭当前文件句柄 | 真机连续写入超过 20MB 后程序目录 logs 下出现新文件且旧文件最多保留 10 个备份；单测：把上限调成 1KB、写入 5KB，断言备份文件数不超过 10 |
| SER-A-017 | 命令表每行五项数据：标签、是否 HEX、数据、延时毫秒、是否循环 | serial_page.py:593 | commands 列表每项结构 {label, hex, data, delay_ms, loop}，是命令表 Treeview 的数据源，索引即行号 | 单测 test_commands_shape：载入两项后断言每项含五个键，label/data 为字符串、hex/loop 为布尔、delay_ms 为数值 |
| SER-A-018 | 启动时从 commands.json 载入命令表，并按每条命令的 fmt 字段建立「回包命令字 → 名称+解码类型」对照表 | serial_page.py:594;serial_page.py:608;serial_page.py:290 | 文件为程序目录下的 commands.json；回包命令字等于请求命令字按位或 0x8000；fmt 取值 str/u8/u16/u32/status/audio_test/raw | 单测 test_load_commands_spec：放一份 fmt=u8、请求命令字 0x0401 的命令，断言对照表键为 0x8401 且值为该命令名称；再放 fmt=status 的一条断言对应键解出 OK |
| SER-A-019 | 命令表编辑区初始值：不循环、HEX 勾选、延时 1000ms、数据与标签为空、无选中行 | serial_page.py:602-607 | 编辑区四个变量的初值分别为 loop=False、hex=True、data=""、label=""、delay="1000"；当前编辑行标识初值 None（未选中任何行） | 单测 test_edit_defaults：断言四个变量初值与当前编辑行标识为 None；截图对照编辑区（编辑区控件在 1100 行外） |
| SER-A-020 | 自由发送默认 HEX 模式，且默认不追加回车换行 | serial_page.py:597-599 | HEX 选择初值 True；CRLF 选择初值 False（仅文本模式才追加）；自由发送输入框初值空串 | 单测 test_free_send_defaults：断言三个变量初值；真机在 HEX 模式输入 `41 54` 发送，日志 PC-TX 行显示两字节；切文本模式并勾 CRLF 后发送，PC-TX 行尾部多出 0D 0A |
| SER-A-021 | 页面分五个子标签：监视 / 产测 / 音频 / MCU 升级 / 升级，内容共用一区，首屏为监视 | serial_page.py:616-651;serial_page.py:684-685 | 打开串口助手页即见标签栏，文字与顺序固定；五个内容页对应键 debug/factory/audio/mcu/upgrade；初始化后显示 debug | 启动截图对照标签文字与顺序；单测 test_views_shape：断言内容页键集为五个且当前页为 debug |
| SER-A-022 | 点击子标签切换到对应页，仅目标页显示，选中标签高亮，非法键被忽略 | serial_page.py:686;serial_page.py:699-719 | 点标签触发切页；目标键不在页表时直接返回、不切；切换时目标页 pack 展开、其余页 pack_forget；随后只把目标标签置为选中态 | 单测 test_show_view：依次切到五个键断言只有对应页 winfo_ismapped 为真、其余为假且标签选中态跟随；调用未知键后断言当前页未变 |
| SER-A-023 | 标签栏右端「停止循环」按钮，只在循环发送运行期间出现，点击即停止循环 | serial_page.py:673-674;serial_page.py:691-692 | 按钮样式 danger、命令为循环发送开关；按注释约定仅在循环发送运行期间贴到标签栏右端，保证任何时刻都有显眼的停止入口 | 循环未运行时断言按钮未布局（winfo_manager 为空串）；启动循环后断言按钮出现；点击后断言循环标志被清除且按钮消失 |
| SER-A-024 | 所有 AT 交互统一组帧：41 54 00 01 + 命令字(2B 大端) + 负载长度(2B 大端) + 负载 + 校验和(sum&0xFF) | serial_page.py:731;serial_page.py:770-775 | 音量/增益/灵敏度/产测/录音等帧都经此函数；命令字与长度均为大端；校验和取全部前置字节累加的低 8 位 | 单测 test_at_frame：组帧(0x0402, b"\x32") 断言输出 `41 54 00 01 04 02 00 01 32 CF`；组帧(0x0401, b"") 断言长度为 00 00 且末尾为累加和低 8 位 |
| SER-A-025 | AT 回包按「请求命令字按位或 0x8000」与发送侧配对 | serial_page.py:330-342 | 只有 HEX 发送才解析；先去掉空白与逗号再转字节；字节数不足 8 或前四字节不是 41 54 00 01 时视为非 AT 帧并放弃配对；否则取字节 4-5 拼请求命令字 | 单测 test_req_aid_of：`"41 54 00 01 04 1E 00 02 00 19"` 且 HEX 断言 0x041E；同一串按文本模式断言 None；`"41 55 00 01 …"` 断言 None；`"41 54"` 断言 None |
| SER-A-026 | 回包负载按命令声明的类型解码为可读文本，未知类型走自动规则 | serial_page.py:345-388 | 类型 str→带双引号 ASCII；u8/u16/u32→无符号十进制（不足字节数则落到自动规则）；status→0x00=OK / 0xFF=FAIL / 0x01=BAD_ARG，其它显示 0xHH；audio_test→仅 8 字节时输出 `result=…, enabled=…, ws=IP:端口`（result 0=OK 1=BAD_ARG 2=BUSY 3=NO_NETWORK 4=START_FAIL 5=CLEANUP_FAIL）；raw→空格分隔大写十六进制；自动规则：全可打印→带引号文本，1/2/4 字节→`0xHEX (十进制)`，其它→空格分隔十六进制 | 单测 test_fmt_at_payload：b"\x00"+status→`OK`；b"\xff"+status→`FAIL`；b"\x00\x01\xc0\xa8\x01\x0a\x1f\x90"+audio_test→`result=OK, enabled=1, ws=192.168.1.10:8080`；b"\x01\x02"+未知→`0x0102 (258)`；b"abc"+未知→`"abc"` |
| SER-A-027 | 音频页为上下可拖动分栏（默认 58%），下半再左右分栏（52%），左栏为「音量曲线预览」卡并标注横轴音量 0~100、纵轴 dB | serial_page.py:787-816 | 进入「音频」标签可见；上半最小高 260、下半最小高 160；下半左最小宽 300、右最小宽 300；卡片标题「音量曲线预览」，右上说明「横轴音量 0~100 · 纵轴 dB」 | 截图逐字对照标题与说明；拖动中间分隔条断言上半高度不小于 260、下半不小于 160；拖动下半分隔条断言左右各不小于 300 |
| SER-A-028 | 音频页控制区支持鼠标滚轮滚动，指针停在任意控件上均可滚动，每格 3 个滚动单位且不重复滚动 | serial_page.py:846-872 | 递归给控制区所有控件绑定鼠标滚轮，控件已有滚轮绑定时不覆盖；滚动量为 -delta/120*3 个单位；回调返回 break 阻断外层容器再次滚动 | 单测 test_audio_wheel：伪造 delta=120 的滚轮事件断言画布滚动 -3 个 unit、返回值为 "break"；真机把指针放在滑动条/按钮上各滚一格，内容移动幅度一致 |
| SER-A-029 | 音量滑动条范围 0~100、初值 50，拖动只更新数值，松开鼠标才触发下发 | serial_page.py:913-928;serial_page.py:733-734 | 音频页「音量」卡；滑动条 from_=0 to=100，初值 50，左侧大号数值实时显示；拖动回调只把数值写回整数变量；`<ButtonRelease-1>` 触发下发音量（命令字 0x0402，回包 0x8402；读取音量命令 0x0401，回包 0x8401） | 单测 test_vol_slider：调用拖动回调("37.6") 后断言数值为 37 且未发送；触发 ButtonRelease-1 后断言恰好一次发送；截图对照初值 50 与「音量 0~100」说明 |
| SER-A-030 | MIC / AEC 增益卡标注「0~19, 4 = 0dB」，两路初值均为 4 | serial_page.py:930-940 | 音频页「MIC / AEC 增益」卡，卡内说明文字固定为 `0~19, 4 = 0dB`；MIC 与 AEC 两个整数变量初值 4；两路滑条由独立构建函数生成（滑条与松手下发在 serial-b 碎片登记） | 截图逐字对照说明文字与两路初值 4；单测 test_gain_defaults：断言两变量初值均为 4 |
| SER-A-031 | 唤醒/命令词灵敏度卡标题带协议命令字 0x041E，说明偏移 ±10、步进 0.1、叠加在 US673 默认阈值上，两路初值 0.0，状态初值「待下发」 | serial_page.py:742-747;serial_page.py:955-986 | 卡片标题 `唤醒 / 命令词灵敏度 (0x041E)`；说明 `偏移 ±10, 步进 0.1, 叠加在 US673 默认阈值上`；两路偏移变量初值 0.0；下发状态文本初值「待下发」；默认阈值常量唤醒词 -4.0、命令词 -4.0 | 截图逐字对照标题与说明；单测 test_sens_defaults：断言两路偏移 0.0、状态文本「待下发」、两个默认阈值常量为 -4.0 |
| SER-A-032 | 两路灵敏度偏移滑条范围 ±10.0，拖动只更新数值（保留一位小数）不下发 | serial_page.py:1008-1037 | 每路一行「名称 + 当前值 + 滑条」，名称分别为「唤醒词」「命令词」；滑条 from_=-10.0 to=10.0、初值 0.0；拖动回调把值四舍五入到 0.1 后回写该路变量，不发送任何帧 | 单测 test_sens_slider_changes_value_only：调用拖动回调("3.14159") 断言变量为 3.1 且无发送；截图对照两行名称与数值宽度 |
| SER-A-033 | 拖动任一路灵敏度后状态立即回到「待下发」并刷新实际阈值说明 | serial_page.py:1039-1052 | 拖动即触发（无需点按钮）；状态文本先置「待下发」，随后按当前两路偏移重算实际阈值行 | 单测 test_sens_slider_resets_state：把状态先改为「已下发」，拖动一次后断言文本回到「待下发」且实际阈值行文本随偏移变化 |
| SER-A-034 | 实际阈值说明行显示 US673 默认阈值与叠加偏移后的实际阈值（一位小数） | serial_page.py:1054-1067 | 文本格式：`US673 默认阈值: 唤醒词 -4 / 命令词 -4  ->  实际阈值: 唤醒词 X.X / 命令词 Y.Y`；实际值 = 默认阈值 + 该路偏移 | 单测 test_sens_actual_text：偏移置 +2.5 / +1.0，断言文本含 `实际阈值: 唤醒词 -1.5 / 命令词 -3.0`；偏移置 0 断言与默认阈值相同 |
| SER-A-035 | 点「下发」把两路偏移按 0.1 为单位转成两字节有符号数，用 0x041E 帧下发 | serial_page.py:1069-1088 | 音频页灵敏度卡「下发」按钮；换算 wakeup_01=round(偏移*10)、cmd_01 同；负载为两字节有符号大端数（唤醒词在前、命令词在后）；以 HEX 方式发送 | 单测 test_sens_apply_frame：偏移 +2.5 / -1.0 时断言发送串以 `41 54 00 01 04 1E 00 02 00 19 FF F6` 开头且末字节等于前 12 字节和 & 0xFF；偏移 -10.0 断言两字节为 0x9C |
| SER-A-036 | 下发前校验两路偏移都在 ±10 之间，越界弹窗提示并放弃下发 | serial_page.py:1081-1086 | 点「下发」时校验换算后整数是否落在 -100~100；任一越界弹出标题「灵敏度偏移超出范围」的警告框、正文含 `两路偏移都必须在 ±10 之间`，随后直接返回不发送 | 单测 test_sens_apply_rejects_out_of_range：把一路变量强设为 11.0 后点下发，断言弹窗被调用一次且无发送（疑似缺陷：滑条范围本身就是 ±10.0，正常拖动无法产生越界值，该告警分支不可达，证据 serial_page.py:1032;serial_page.py:1081） |
| SER-A-037 | 按钮文字可在运行中更新，并按新文字重新测量宽高 | serial_page.py:442-454 | 任务状态变化时调用改文字接口（等价 config(text=…)）；改完按文字重算画布宽高再重绘，保证文字不被裁切 | 单测 test_button_set_text：把文字改为「停止循环」后断言 btn["text"] 为新文字且画布宽度随之变大；截图对照按钮内文字完整无截断 |
| SER-A-038 | 按钮可置灰/恢复，并可按 btn["state"] 读回当前可用性；旧接口传入的外观参数一律丢弃 | serial_page.py:418-440;serial_page.py:456-469 | config(state="disabled") 使按钮不可点击，config(state="normal") 恢复；读 btn["state"] 返回 normal/disabled；旧代码传入的 bg/fg/activebackground/activeforeground/relief/bd/highlightthickness/width/height/padx/pady/anchor/cursor/selectcolor/font 全部忽略 | 单测 test_button_state：置 disabled 后断言 btn["state"]=="disabled" 且点击不回调用回调；置 normal 后断言回调可触发；传 width=200 后断言画布宽度不等于 200 |
| SER-A-039 | MCU XModem 接收日志框最多保留 1500 行，超出裁剪 | serial_page.py:50 | 上限 XMODEM_LOG_MAX_LINES=1500；大固件长传会刷上千行，超出后丢弃最早的行 | 单测 test_xmodem_log_trim：向 XModem 日志框追加 2000 行后断言行数为 1500 且保留的是最后 1500 行 |
| SER-A-040 | MCU XModem 接收在 120s 无数据后才判定传输中断 | serial_page.py:51-53 | 无数据容忍阈值 XMODEM_IDLE_TIMEOUT_S=120；短于该阈值不放弃（ESP32 端断点续传重连窗口最长 60s，本端必须更长） | 单测 test_xmodem_idle_timeout：把阈值临时改为 0.1s，模拟无数据超过阈值断言报传输中断；阈值保持 120s 时中断 60s 后恢复数据断言不报中断 |
| SER-A-041 | MCU 升级测试页提供六类接收故障注入开关：双 CAN 退出、持续丢数据 ACK、模拟 MCU 重启后发 PID 帧、下一次 EOT 回 NACK、持续丢 EOT ACK、下一包回 NACK | serial_page.py:560-566 | 六个开关各自对应一个线程事件，置位后接收流程在该环节注入对应故障；另有故障按钮列表容器承载这些开关（按钮布局在 1100 行外） | 单测 test_xmodem_fault_flags：断言页面存在六个事件对象且初始均未置位；真机逐一勾选后跑一次接收，确认该阶段出现对应异常分支日志，全部不勾选时同一流程正常完成 |

## 本段覆盖说明

### 覆盖的子面板/流程
- 页面骨架：五个子标签栏与共用内容容器（监视/产测/音频/MCU 升级/升级）、切页与高亮、标签栏右端的「停止循环」入口。
- 监视页状态与刷新：等级解析、等级复选框初值、刷新节拍与单帧上限、缩放/最小化时的渲染节流、状态栏四段刷新、空闲提示、断线重连间隔、日志文件上限与备份、暂停缓冲的行结构。
- 命令表数据层：每行五字段、commands.json 载入与回包解码对照表、编辑区默认值、自由发送默认值。
- AT 协议：统一组帧、回包命令字配对、负载按 fmt 解码。
- 音频页：上下/左右分栏与「音量曲线预览」卡、控制区滚轮、音量卡、MIC/AEC 增益卡、唤醒/命令词灵敏度卡（含两路滑条、待下发状态、实际阈值、下发帧、越界校验）。
- 通用控件：圆角按钮的文字更新、置灰与状态读回、旧外观参数丢弃。
- 路径与工具：工程根定位、程序目录规则、编译/烧录按钮文字与 ESP-IDF 配置路径。
- MCU XModem：日志框行数上限、空闲超时、六类故障注入事件位。

### 判为非功能的方法及理由
- `resource_path` (serial_page.py:297)：打包只读资源路径工具，仅服务图标加载，图标加载代码不在本段。
- `_ensure_view` (serial_page.py:653)：子页懒构建，只影响首次切换的构建时机，无独立用户可见结果。
- `_build_placeholder` (serial_page.py:721)：居中标题/副标题的纯布局搬运，无交互。
- `_audio_canvas_resize` (serial_page.py:818)：控制区宽度自适应，纯布局联动。
- `_audio_refresh_scroll` (serial_page.py:830)：滚动范围与滑块位置同步，行为已并入滚轮行 SER-A-028。
- `_bind_audio_wheel` (serial_page.py:846)：为滚轮绑定做递归遍历，行为归入 SER-A-028。
- `_build_audio_ctrl` (serial_page.py:874)：五张卡的装配函数；其中音量卡内容已单列（SER-A-029），增益卡、灵敏度卡各自成行，其余卡片在本段内只有调用点。
- `SerialPage.__init__` (serial_page.py:473)：只做状态初始化与定时器/事件挂载，其可见结果已拆到 SER-A-005/007/009/010/011/012 等行。
- `UiButton.__init__` (serial_page.py:404)：只转调父类并透传 command/kind，行为归入 SER-A-037/038。
- `_sens_scale_row` (serial_page.py:1008)：作为「两路滑条」行 SER-A-032 登记，不再单列。
- `_at_frame` 已单列为 SER-A-024。
- `_build_record_ctrl` (serial_page.py:1090)：def 落在本段末尾，卡片内控件在 1100 行外，交下一碎片登记。

### 与相邻碎片的边界（本段不重复登记）
- 1101-2200 行段（serial-b 已登记）：录音/播放卡全部控件与命令、增益滑条的松手下发、音量松开下发、曲线类型下拉与对数/自定义参数、曲线校验与预览、画布重绘。
- 2201-3300 行段（serial-c 已登记）：等级过滤控件、搜索框与上下跳转、显示/隐藏发送面板、打开日志回放、清屏、暂停/继续、自动滚动开关、仅匹配开关、连接/断开、未选端口拦截、波特率非法回落、连接复位、掉电重连。本段只登记这些行为的默认值与常量（SER-A-009/010/012/015），不重复登记控件交互。
- 3301 行以后（待其他碎片）：命令表 Treeview 列名与列序、发送/循环执行、编译/烧录执行流程、产测页、透传升级页、MCU 升级页界面。

### 本段定义但功能界面在 1100 行外的常量（交对应碎片挂进其功能行的「操作路径/输入」列）
- 45-48：ESP32_VID=0x303A、DEFAULT_BAUD=115200、LOG_MAX_BYTES=20MB、LOG_BACKUP=10（本段已用）。
- 205-226：US673 透传升级——PT_ENTER_AID=0x0F0B、CIAS_MAGIC=0x5A5AA5A5、CIAS_VERSION=0x0001、帧头 16B、CIAS_OTA_START=0x0501、OTA_DATA=0x0502、OTA_SUCESS=0x0503、OTA_FAIL=0x050F、OTA_CHECKSUM_ERR=0x0513、OTA_DATA_OK=0x0514、OTA_DATA_FINISH=0x0515、PT_PKT_SIZE=1020、PT_RESP_TIMEOUT=5.0s、PT_FINISH_TIMEOUT=120.0s、PT_MAX_RETRY=100、PT_MAX_SIZE=2MB、退出魔术字 8 字节。
- 228-252：产测 AT——回包位 0x8000、恢复出厂 0x0203、进入产测 0x0F01、下发 WiFi 0x0F02、查版本 0x0F03、查 WiFi 状态 0x0F04、音频测试 0x0F06；WiFi 状态字 0=已连/1=断开/2=连接中/3=失败；音频测试 mode 0=停/3=回环；SSID 上限 31、密码上限 63、最低固件版本 V2.1.1、单条回包超时 3.0s、WiFi 轮询 1.0s、WiFi 总超时 30.0s、人工判定超时 120.0s。
- 733-740：音量设置 0x0402/回包 0x8402、音量读取 0x0401/回包 0x8401、语音参数 0x0204/回包 0x8204、灵敏度 0x041E/回包 0x841E。
- 742-768：灵敏度范围 ±10.0、步进 0.1、默认阈值 -4.0/-4.0；RMS 默认 类型 1 / 120900 / -168956 / 0；曲线类型 0=默认 1=对数 2=自定义、标签顺序「默认曲线/对数曲线/自定义曲线」、dB 上限 -100、11 个自定义采样点、对数默认 (-100,-3000,300)。（曲线与 RMS 已在 serial-b 的功能行引用。）
- 511-517、525-527、536-542、544-566：透传 OTA 运行状态与帧重组缓冲、产测 WiFi 输入变量与其载入调用、录音控制器与「录音动作运行中禁止冲突发送」标志、WAV 路径变量、MCU XModem 串口/代际/统计状态位（六类故障事件已单列 SER-A-041）。
- 63-143：颜色常量原始值全部在启动时被配色映射覆盖，仅作主题加载前的兜底。
