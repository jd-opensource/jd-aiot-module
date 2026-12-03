# tools/joytool/serial_page.py 功能基线碎片（行 3301-4020）

出处列统一写 `文件名:行号`。段内未出现的默认值与常量取自行段外的定义处（597-606、206-226、691），仅用于在“操作路径/输入”里写清取值，未登记为功能行。

| 编号 | 功能点 | Python 出处 | 操作路径/输入 | 验收方式 |
| --- | --- | --- | --- | --- |
| SER-D-001 | 自由发送：点「发送」按钮把输入框内容写入串口 | serial_page.py:3311; serial_page.py:3900 | 串口发送区右侧「发送」（primary）→ 输入框填内容 → 点「发送」；HEX 默认勾选、加\r\n 默认不勾选（serial_page.py:597; serial_page.py:598），按对应编码发送 | 单测 test_send_free_click：stub _tx，断言收到 (输入串, True, False) 恰好 1 次；真机：输入 41 点发送，串口收到 0x41，监视页 TX 行 +1 |
| SER-D-002 | 自由发送：输入框回车等同点「发送」 | serial_page.py:3322 | 输入框获得焦点 → 按回车；其余输入与编码同 SER-D-001 | 单测 test_send_free_enter：对输入框 event_generate("<Return>") 后 _tx 被调用 1 次且参数同点击路径；真机按回车收到同字节 |
| SER-D-003 | 自由发送「加\r\n」勾选：文本发送时末尾追加 CRLF | serial_page.py:3312; serial_page.py:3900 | 点「加\r\n」chip 切换布尔项（默认未勾选）→ 文本模式发送时追加 0D 0A，不勾选则不追加 | 单测参数化：crlf=False 发 "AT" 收到 0x41 0x54；crlf=True 发 "AT" 收到 0x41 0x54 0x0D 0x0A（待确认：缺 _tx 中 HEX 模式下是否也追加 CRLF，_tx 实现在本行段外） |
| SER-D-004 | 自由发送「HEX」勾选：按十六进制串发送 | serial_page.py:3314; serial_page.py:3900 | 点「HEX」chip 切换（默认勾选）→ 输入 "41 42" 按字节解释；取消勾选后同样输入按文本字符发送 | 单测两用例断言 _tx 的 hex 实参为 True/False；真机：勾选发 "41" 收到 0x41，取消勾选发 "41" 收到 0x34 0x31 |
| SER-D-005 | 自由发送在录音控制期间被禁止 | serial_page.py:3897; serial_page.py:3899 | 录音已建立连接或后台录音动作执行中 → 点「发送」或回车 → 监视页打印 "!! 录音控制进行中，无法手动发送 AT"，不写串口 | 单测 test_send_free_blocked_by_record：_record_controller.connected=True 时 _tx 未被调用且 monitor 含该串；真机：录音控制连接后点发送，串口无 TX |
| SER-D-006 | 「循环发送」按钮启动/停止命令表循环 | serial_page.py:3330; serial_page.py:3925 | 命令表底部右侧点「循环发送」→ 启动后按钮文字变「停止循环」；再点一次停止并恢复「循环发送」 | 单测 test_toggle_loop_text：点后 loop_btn.cget("text")=="停止循环"，再点回「循环发送」；真机：启动后命令表按行延时循环发送 |
| SER-D-007 | 循环运行时显示全局「停止循环」按钮 | serial_page.py:3927; serial_page.py:3930 | 循环运行中 → 全局停止按钮以 side=RIGHT 显示；停止后 pack_forget 隐藏（按钮本体在监视页工具条创建，serial_page.py:691） | 单测：运行后 _loop_global_btn.winfo_manager() 非空，停止后为空串；截图对照：运行时工具条多出红色「停止循环」 |
| SER-D-008 | 循环发送在产测进行中禁止 | serial_page.py:3940; serial_page.py:3941 | 产测运行中 → 点「循环发送」→ 监视页打印 "!! 产测进行中, 无法启动循环发送"，不进循环 | 单测：_factory_running=True 时 loop_flag 未被 set、按钮文字不变（疑似缺陷：产测检查位于停止分支之前，循环已在运行时点同一按钮不会停止而是只打印该提示，证据 serial_page.py:3940） |
| SER-D-009 | 循环发送在录音控制期间禁止 | serial_page.py:3948; serial_page.py:3949 | 录音已连接或后台录音执行中 → 点「循环发送」→ 监视页打印 "!! 录音控制进行中，无法启动循环发送" | 单测：record connected 时 loop_flag 未 set；停止分支不受此限制（录音中再点可停止），用例各一条 |
| SER-D-010 | 循环发送在未连接时禁止 | serial_page.py:3952; serial_page.py:3953 | 未连接（无 ser 或 connected 为假）→ 点「循环发送」→ 监视页打印 "!! 未连接, 无法循环发送" | 单测：loop_flag 未 set、按钮文字仍为「循环发送」 |
| SER-D-011 | 循环发送逐行发送与行间延时 | serial_page.py:3963; serial_page.py:3969; serial_page.py:3970 | 只发「循环」列勾选且数据非空的行，按表格顺序；每行发完等该行延时（缺省 1000ms，负数按 0），等待期间每 20ms 检查停止标志 | 单测：两行延时 100/200，记录 _tx 时间戳，相邻间隔 ≥100ms/≥200ms 且顺序与表格一致；真机：串口按备注顺序循环收到 |
| SER-D-012 | 未勾选任何循环行时自动停止 | serial_page.py:3974; serial_page.py:3975 | 启动后一轮遍历无可用行 → 监视页打印 "!! 无勾选'循环'的命令, 已停止"，循环标志清除，按钮复位 | 单测：无勾选启动后 loop_flag 为 False、monitor 含该串、主线程收到 ("LOOPSTOP", None) |
| SER-D-013 | 「＋添加」新增一条命令 | serial_page.py:3337; serial_page.py:3872 | 命令表底部左侧点「＋添加」→ 追加默认行（备注空、HEX 勾选、数据空、延时 1000、循环未勾选）→ 表格选中该行并滚动可见、编辑区载入该行 | 单测：commands 长度 +1 且末项等于 {"label":"","hex":True,"data":"","delay_ms":1000,"loop":False}；末行被选中且编辑区延时显示 "1000" |
| SER-D-014 | 「保存」把命令表写入文件 | serial_page.py:3339 | 命令表底部点「保存」→ 调用保存流程（落盘文件名、路径、格式由 _save_commands 决定，其实现不在本行段） | 单测 test_save_click：点「保存」后 _save_commands 被调用 1 次；落盘内容与格式（待确认：缺 _save_commands 实现，无法登记保存路径与文件格式） |
| SER-D-015 | 「导入 ini」选择 sscom ini 文件 | serial_page.py:3341; serial_page.py:3981 | 点「导入 ini」→ 文件对话框标题「选择 sscom ini」，过滤器 ini(*.ini)、all(*.*)；取消则命令表不变 | 单测：mock askopenfilename 返回 "" → commands 不变、monitor 无导入文案；真机：对话框标题与过滤器与文案一致 |
| SER-D-016 | sscom ini 解析规则与导入成行 | serial_page.py:3990; serial_page.py:3994; serial_page.py:3999; serial_page.py:4001; serial_page.py:4009 | 选 .ini 后按 GBK 解码（坏字节替换）；逐行匹配 `^N(\d+)=(.*)$`；N≤100 为数据行「H/T,数据」（H 表示 HEX）；N>100 为备注延时行「序号,备注,延时ms」，与 100 之后的编号对应配对；两侧都存在才导入；数据为空跳过；延时非纯数字按 1000；导入项「循环」一律勾选 | 单测：构造 N1=H,41 与 N101=1,备注,500 → 追加 {hex True,data "41",label "备注",delay_ms 500,loop True}；N2=T,（空数据）不导入；N=0 时不重建表格 |
| SER-D-017 | 导入结果提示与失败提示 | serial_page.py:4013; serial_page.py:4015 | 导入完成 → 监视页打印 "从 ini 导入 N 条命令 (记得点'保存')"；解析抛异常 → "!! 导入 ini 失败: <异常>" | 单测：合法片段断言 N 与实际追加数一致且文案匹配；喂非 ini 内容触发异常路径断言失败文案 |
| SER-D-018 | 「发送本行」发送当前选中命令行 | serial_page.py:3358; serial_page.py:3914; serial_page.py:3920 | 选中表格一行 → 点「发送本行」（primary）→ 先把编辑区当前值写回该行，再按该行 HEX 标志发送其数据 | 单测：选中 hex=True 行数据 "41"，_tx 收到 ("41", True) 且 _apply_edit 先于发送；真机收到对应字节 |
| SER-D-019 | 未选中行时「发送本行」提示 | serial_page.py:3916; serial_page.py:3917 | 表格无选中 → 点「发送本行」→ 监视页打印 "!! 未选中要发送的命令行"，不写串口 | 单测：_tx 未被调用、monitor 含该串 |
| SER-D-020 | 「发送本行」在录音控制期间被禁止 | serial_page.py:3911; serial_page.py:3912 | 录音已连接或后台录音执行中 → 点「发送本行」→ 监视页打印 "!! 录音控制进行中，无法手动发送 AT"，不写串口 | 单测：record connected 时 _tx 未被调用 |
| SER-D-021 | 编辑区「循环」勾选即时写回表格 | serial_page.py:3360; serial_page.py:3361 | 编辑区点「循环」chip（回调 _apply_edit）→ commands[当前编辑行].loop 取反值写入并刷新该行勾选列 | 单测：点后 commands[i]["loop"] 翻转、表格第 i 行循环列在 ""/"✓" 间切换 |
| SER-D-022 | 编辑区「HEX」勾选即时写回表格 | serial_page.py:3362; serial_page.py:3363 | 编辑区点「HEX」chip（默认勾选）→ commands[当前编辑行].hex 写入并刷新该行 HEX 列；载入行时取该行 hex，缺省按 True | 单测：点后 hex 翻转且表格同步；载入缺 hex 键的行时编辑区为勾选 |
| SER-D-023 | 编辑区数据/备注/延时输入失焦或回车写回 | serial_page.py:3366; serial_page.py:3373; serial_page.py:3378; serial_page.py:3796; serial_page.py:3797 | 三个输入框（数据、备注、延时）任一 → 失去焦点或按回车 → 写回当前编辑行并刷新该行显示 | 单测：三个 Entry 各一条用例，置值后 event_generate("<FocusOut>") 与 "<Return>" 各断言 commands[i] 对应字段更新且表格同步 |
| SER-D-024 | 编辑区延时非法输入回退 1000 | serial_page.py:3837; serial_page.py:3839 | 延时框输入非整数（如 "abc"、""、"1.5"）→ 失焦 → 写回 1000ms | 单测参数化：["abc","","1.5"] → delay_ms==1000；"500" → 500 |
| SER-D-025 | 编辑区数据去首尾空白后写回 | serial_page.py:3843 | 数据框输入 " 41 " → 失焦 → 写回 "41" | 单测：commands[i]["data"]=="41"、表格数据列显示 "41" |
| SER-D-026 | 「✕ 删除」删除选中命令行 | serial_page.py:3369; serial_page.py:3884 | 选中表格一行 → 点「✕ 删除」（danger）→ 从 commands 删除该项并按新顺序重建表格 | 单测：3 行删中间后剩 2 行、顺序保持、表格行数为 2；真机删行后点「发送本行」发的是新选中行 |
| SER-D-027 | 未选中时删除提示 | serial_page.py:3881; serial_page.py:3882 | 表格无选中 → 点「✕ 删除」→ 监视页打印 "!! 未选中要删除的命令行"，commands 不变 | 单测：commands 长度不变、monitor 含该串 |
| SER-D-028 | 删除后编辑区清空并恢复默认 | serial_page.py:3885; serial_page.py:3821; serial_page.py:3825 | 删除成功 → 编辑区数据/备注清空、延时 "1000"、循环取消勾选、HEX 勾选，当前编辑行置空（此后失焦不再写回） | 单测：断言四个变量值；再触发 _apply_edit 不修改任何行 |
| SER-D-029 | 选中表格行载入编辑区 | serial_page.py:3404; serial_page.py:3853 | 单击表格任意单元格（非循环/HEX 列）→ 该行备注、HEX、数据、延时载入编辑区，缺省延时 1000、HEX True | 单测：选中第 2 行后四个变量与 commands[1] 一致；切换选中到第 1 行后变量随之变化 |
| SER-D-030 | 命令表列名与列序 | serial_page.py:3384; serial_page.py:3387; serial_page.py:3394; serial_page.py:3396 | 表头依次为「循环」「HEX」「数据」「备注」「延时ms」；列宽 44/44/280/90/56，数据列最小 240（再窄出横向滚动），选中模式 browse（单选） | 单测：tree["columns"]==("loop","hex","data","label","delay")、column("data","minwidth")==240；截图对照表头文案与列序 |
| SER-D-031 | 命令表横纵滚动条 | serial_page.py:3398; serial_page.py:3399 | 表格右侧纵向滚动条、底部横向滚动条，与可视区联动 | 截图对照：行数超出可视高度时右侧滚动条出现并可拖到底；窗口变窄到数据列下限时底部滚动条出现 |
| SER-D-032 | 点击「循环」/「HEX」列单元格直接切换该行勾选 | serial_page.py:3405; serial_page.py:3865; serial_page.py:3868 | 点表格第 1 列（循环）或第 2 列（HEX）单元格 → 该行 loop/hex 取反并刷新该行；若该行正在编辑区，编辑区对应复选同步 | 单测：构造命中 #1 列的点击 → commands[i]["loop"] 翻转且编辑区变量同步；命中 #3 列不翻转；点击表头区域不翻转 |
| SER-D-033 | 命令表全量重建 | serial_page.py:3408; serial_page.py:3805; serial_page.py:3807 | 页面首次构建、增行、删行、导入 ini 后按 commands 顺序重建全部行，行 iid 为行索引字符串 | 单测：commands 3 项 → get_children()==("0","1","2")；导入 2 条后行数为原行数+2 |
| SER-D-034 | 表格行内容与延时缺省 1000 | serial_page.py:3799; serial_page.py:3801 | 行显示：勾选显示「✓」、未勾选为空；数据、备注原样；延时取 delay_ms，缺省显示 1000 | 单测：命令 dict 无 delay_ms 时第 5 列等于 "1000"；loop 缺省时第 1 列为 "" |
| SER-D-035 | 升级页上下分栏比例与最小高度 | serial_page.py:3418; serial_page.py:3419 | 升级页整体为垂直 Splitter：上栏比例 12%、最小 72px（工具导航），下栏最小 260px（工具详情）；窗口压到最小时导航与详情首行仍可见 | 单测：min_first==72、min_second==260；截图对照：窗口高度缩到分隔条极限，导航 chip 与「US673 固件升级」标题都完整可见 |
| SER-D-036 | 升级工具导航与详情页切换 | serial_page.py:3451; serial_page.py:3452; serial_page.py:3480 | 升级页上栏点「US673 固件升级」chip → 下栏显示对应详情页并高亮该 chip；传入未知 key 直接返回、页面不变 | 单测：_show_upgrade_tool("us673") 后该页 winfo_manager() 非空、chip active；_show_upgrade_tool("none") 后当前页仍为 us673 |
| SER-D-037 | 升级页标题、前置条件与完成提示文案 | serial_page.py:3509; serial_page.py:3513; serial_page.py:3518; serial_page.py:3562 | 标题「US673 固件升级」；右侧 warn 色提示「需先在『监视』页连接 ESP32」；说明「选 *_ota.bin，经 ESP32 原生USB 透传直连 US673 烧录 (CIAS OTA)」；底部「完成后 US673 自动重启；若 30 秒内未重启，请断电重连后再核对版本号。」 | 截图对照：四处文案逐字一致；提示文字前景色等于主题 warn 角色取值 |
| SER-D-038 | 「选择固件」选择 OTA 固件文件 | serial_page.py:3531; serial_page.py:3630; serial_page.py:3635 | 点「选择固件」→ 对话框标题「选择 US673 固件 (*_ota.bin)」，过滤器 *_ota.bin / *.bin / *.*；选中后标签显示文件名（不含目录）且前景恢复正常色；取消则保持「(未选择 *_ota.bin)」 | 单测：mock 返回 D:/x/fw_ota.bin → 标签 text 为 "fw_ota.bin" 且 fg==FG_COLOR；返回 "" → 标签与 _lota_file 不变 |
| SER-D-039 | 「开始升级」启动 US673 OTA | serial_page.py:3536; serial_page.py:3652; serial_page.py:3659 | 四项前置校验通过后点「开始升级」：开始按钮禁用、取消按钮启用、编译/烧录工具按钮与监视页连接按钮禁用、进度归零、后台线程执行升级 | 单测：点击后断言三个按钮 state、bar["value"]==0、线程存活；真机：进度条随传输递增且升级期间无法再点开始 |
| SER-D-040 | 开始升级前置：编译/烧录任务运行中拒绝 | serial_page.py:3640; serial_page.py:3641 | _tool_running 为真 → 点「开始升级」→ 状态行「!! 有编译/烧录任务在运行, 请稍候」，不启动 | 单测：_lota_running 仍为 False、status 文本完全一致、无线程启动 |
| SER-D-041 | 开始升级前置：产测进行中拒绝 | serial_page.py:3643; serial_page.py:3644 | _factory_running 为真 → 点「开始升级」→ 状态行「!! 产测进行中, 请稍候」 | 单测：_lota_running 仍为 False、status 文案一致 |
| SER-D-042 | 开始升级前置：未连接拒绝 | serial_page.py:3646; serial_page.py:3647 | 未连接（无 ser 或 connected 为假）→ 点「开始升级」→ 状态行「!! 未连接, 无法升级 US673」 | 单测：status 文案一致、无 CIAS 帧写出 |
| SER-D-043 | 开始升级前置：未选固件或文件不存在拒绝 | serial_page.py:3649; serial_page.py:3650 | 未选文件、或已选文件随后被删除/改名 → 点「开始升级」→ 状态行「!! 请先选择 US673 固件 (*_ota.bin)」 | 单测两用例：_lota_file 为 None；_lota_file 指向已删除路径 → 同一文案、无线程启动 |
| SER-D-044 | 「取消」请求中止升级 | serial_page.py:3532; serial_page.py:3663; serial_page.py:3664 | 取消按钮初始禁用、升级中启用；点击置取消标志并监视页打印「=== 请求取消 US673 升级 ==="；升级结束后恢复禁用 | 单测：_lota_cancel.is_set() 为真、monitor 含该串、按钮状态切换；真机：传输中点取消后状态行出现「已取消」 |
| SER-D-045 | 升级进度条 PC→US673 百分比 | serial_page.py:3549; serial_page.py:3617; serial_page.py:3780 | 进度条最大值 100，左侧标签「PC→US673」；每确认一帧按 min(seq*1020, size)*100/size 更新为整数；成功后置 100 | 单测：size 2040 且 seq 到 1 时 value==50，成功用例结束 value==100；真机：进度从 0 单调增到 100 |
| SER-D-046 | 升级状态行与监视页日志镜像 | serial_page.py:3554; serial_page.py:3619; serial_page.py:3620 | 面板状态行初值「就绪」；worker 每条状态既写状态行又写监视页「>> US673: <状态>」 | 单测：_on_lota_ui(("status","X")) → 状态行文本 "X" 且 monitor 含 ">> US673: X"；初值断言「就绪」 |
| SER-D-047 | 升级结束恢复控件并写结束日志 | serial_page.py:3622; serial_page.py:3626; serial_page.py:3627 | 收到结束事件：运行标志清除、开始按钮恢复正常、取消按钮禁用、工具按钮与连接按钮恢复；监视页打印「=== US673 串口透传升级结束 (成功/失败/中止) ===" | 单测：done True → 日志含「(成功)」且按钮恢复；done False → 日志含「(失败/中止)」 |
| SER-D-048 | 固件读取失败提示 | serial_page.py:3704; serial_page.py:3705 | 选中的固件不可读（权限/被占用/路径失效）→ 状态行「读文件失败: <异常>」并结束为失败，不发桥接帧 | 单测：mock open 抛 OSError → status 前缀为「读文件失败:」、done False、无 AT 帧写出 |
| SER-D-049 | 空固件拒绝 | serial_page.py:3708; serial_page.py:3709 | 固件 0 字节 → 状态行「固件为空」，不进入桥接 | 单测：0 字节临时文件 → 文案一致且未写任何帧 |
| SER-D-050 | 固件超 2 MiB 拒绝 | serial_page.py:3711; serial_page.py:3712 | 固件大于 2097152 字节 → 状态行「固件 <size>B 超上限 2097152B」 | 单测：2097153 字节文件 → 文案为「固件 2097153B 超上限 2097152B」且未写帧；2097152 字节通过该检查 |
| SER-D-051 | 进入 US673 透传桥接 | serial_page.py:3716; serial_page.py:3718; serial_page.py:3726 | 发 AT 帧 `41 54 00 01 0F 0B 00 00 <sum&0xFF>`（aid=0x0F0B、无载荷）；清空响应队列与接收缓冲，置透传态后等 0.3 秒再发 OTA；状态行「进入 US673 透传桥接…」 | 单测：断言写出字节序列等于期望 9 字节、_passthru_active 为 True；真机：ESP32 停止日志输出并转发 US673 数据 |
| SER-D-052 | 进入桥接写失败提示 | serial_page.py:3719; serial_page.py:3720 | 写串口抛异常 → 状态行「进入桥接失败: <异常>」并结束为失败 | 单测：ser.write 抛异常 → 文案前缀匹配、done False |
| SER-D-053 | OTA_START 握手（size 4 字节小端，最多 3 次） | serial_page.py:3732; serial_page.py:3736; serial_page.py:3744 | 状态行「OTA_START size=<size>」；发 CIAS 命令 0x0501 + 4 字节小端长度，每帧等 5.0 秒；收到 0x0501 视为就绪 → 状态行「US673 确认 OTA_START, 传输中…」 | 单测：响应序列「超时,0x0501」→ 0x0501 帧发送 2 次、状态含「传输中」；真机：设备回 START 后进入传输 |
| SER-D-054 | OTA_START 无响应失败 | serial_page.py:3741; serial_page.py:3742 | 3 次握手均 5 秒超时 → 状态行「OTA_START 无响应 (桥接/US673 未就绪)」并结束为失败 | 单测：响应队列始终空 → 写出 3 次 0x0501 后同上文案、done False |
| SER-D-055 | 取消在握手/分片/重试阶段生效 | serial_page.py:3734; serial_page.py:3751; serial_page.py:3758 | 三个检查点任一命中取消标志 → 状态行「已取消」并结束为失败，不再发新帧 | 单测：三个检查点各自前置 set 取消，断言写出次数停在检查点前、文案为「已取消」、done False |
| SER-D-056 | 分片传输与逐帧确认 | serial_page.py:3747; serial_page.py:3754; serial_page.py:3764; serial_page.py:3768 | 每包 1020 字节，载荷 = seq（4 字节小端）+ 数据；发 0x0502 后最多等 5.0 秒；收到 0x0514 DATA_OK 且带 4 字节 ack 时按 ack 对齐序号；未带 ack 视为确认；确认后 seq 前进并刷新进度 | 单测：10 字节固件 → 仅 1 包、载荷前 4 字节为 00 00 00 00；ack 回 0 时该包只发一轮；总包数等于 ceil(size/1020) |
| SER-D-057 | 校验错重试同一包 | serial_page.py:3771; serial_page.py:3772 | 收到 0x0513 CHECKSUM_ERR → 序号不前移、重发同一包，并计入 100 次上限 | 单测：响应序列 [0x0513, 0x0514] → 同一 seq 写出 2 次后进入下一序号 |
| SER-D-058 | US673 报告 FAIL 时中止 | serial_page.py:3773; serial_page.py:3774 | 收到 0x050F → 状态行「US673 报告 FAIL」并结束为失败，不重试该包 | 单测：响应 0x050F → 写出停止、文案一致、done False |
| SER-D-059 | 单帧重试 100 次仍失败则中止 | serial_page.py:3756; serial_page.py:3777 | 同一 seq 的 5 秒超时与校验错累计 100 次 → 状态行「seq=<n> 重试 100 次失败」并结束 | 单测：响应队列始终空 → 该 seq 写出 100 次后文案匹配、done False；99 次后仍重试 |
| SER-D-060 | DATA_FINISH 与 120 秒校验等待 | serial_page.py:3784; serial_page.py:3785; serial_page.py:3786 | 全部分片确认后状态行「发送 DATA_FINISH, 等待 US673 校验…」，发 0x0515 并等 120 秒；收到 0x0503 视为成功 | 单测：假 0x0503 → 进度 100、状态「US673 升级成功! 设备将重启」、done True；真机：设备换 bank 后自行重启 |
| SER-D-061 | 升级失败/超时提示带响应码 | serial_page.py:3789; serial_page.py:3790 | 120 秒内未收到 0x0503 → 状态行「升级失败/超时 (resp=0x<cmd>)」；无响应时为 None | 单测：无响应 → "(resp=None)"；收到 0x050F → "(resp=0x50f)"、done False |
| SER-D-062 | 透传过程未预期异常提示 | serial_page.py:3791; serial_page.py:3792 | 传输阶段抛出非预期异常 → 状态行「透传异常: <异常>」并结束为失败 | 单测：注入 struct.error → 文案前缀匹配、done False、仍执行退出桥接 |
| SER-D-063 | 升级结束退出桥接并切回文本模式 | serial_page.py:3690; serial_page.py:3693; serial_page.py:3695 | 收尾先写退出魔术字 `5E 71 3D B0 0B E1 17 99`，状态行写收尾文案；若处于透传态等 3.0 秒（期间裸字节丢弃不显示）后关闭透传并清空接收缓冲，再发出结束事件 | 单测：断言写出 8 字节魔术字、_passthru_active 变 False、缓冲为空、等满 3 秒；真机：升级结束后 ESP32 日志恢复可读且无乱码 |
| SER-D-064 | CIAS 帧发送异常写入状态行 | serial_page.py:3668; serial_page.py:3670 | 写串口抛异常 → 状态行「!! 发送失败: <异常>」，流程交给后续超时/取消判定，不抛出 | 单测：ser.write 抛一次异常 → 状态行前缀匹配且 worker 未崩溃 |
| SER-D-065 | 透传期间按 CIAS magic 抽帧并自校验长度 | serial_page.py:3588; serial_page.py:3591; serial_page.py:3599 | 接收缓冲按 4 字节 magic 0x5A5AA5A5 定位，丢弃 magic 前的杂字节；缓冲不足 16 字节头时等待；载荷长度大于 2048 视为假 magic，前移 1 字节重找；仅 0x0501/0x0502 确认/0x0503/0x050F/0x0513/0x0515 六类响应帧交给升级流程 | 单测：喂 3 字节杂字节 + 一帧合法 0x0503 → 升级流程取到 1 帧；喂假 magic 且长度 0xFFFF → 不卡死并能解析紧随其后的合法帧；喂非 OTA 命令帧 → 不入队 |

## 本段覆盖说明

**覆盖的子面板与流程**

- 串口发送区（命令表页）：自由发送行（标题、输入框、HEX/加\r\n 两个勾选、「发送」、回车发送）；命令表底部按钮（循环发送、＋添加、保存、导入 ini）；行编辑区两排（发送本行、循环/HEX 勾选、数据/备注/延时输入、✕ 删除）；命令表 Treeview（列名与列序、列宽、最小宽、横纵滚动条、选中载入、点击循环/HEX 列切换、全量重建）。
- 升级页：垂直分栏、工具导航 chip、US673 升级面板全部控件与文案、选择固件对话框、开始/取消按钮、进度条与状态行、结束后的控件恢复。
- US673 串口透传 OTA 全流程（worker 侧全部用户可见反馈）：固件校验（读失败、空、超 2 MiB）、进入透传桥接、OTA_START 握手与重试、分片传输与逐帧确认/校验错重试/FAIL 中止/重试耗尽、进度更新、DATA_FINISH 与 120 秒等待、成功与失败文案、取消路径、透传异常、退出桥接魔术字与 3 秒等待、CIAS 接收抽帧与假 magic 重同步。
- 循环发送：启停与按钮文字、全局停止按钮显隐、产测/录音/未连接三种拒绝、逐行发送与行延时、无勾选自动停止。

**被判为非功能的方法及理由**

- `_build_upgrade_page`（3410 起）：页面构建容器，其子控件已各自登记；内部 `mkbtn`（3423-3434）只是圆角按钮工厂，纯布局，无独立验收点。
- `_lota_frame`（3567-3574）、`_cias_frame`（3576-3580）：纯帧拼接，行为已写入 SER-D-051/053/056/060 的“操作路径”列，不单独成行。
- `_pt_feed_cias` 的抽帧实现已作为 SER-D-065 登记；`_lota_ui`（3610-3612）只是把结果投递到主线程队列，无独立用户可见结果。
- `_pt_wait_resp`（3672-3682）：轮询等待实现，行为并入 SER-D-053/055/056/059。
- `_row_values`、`_refresh_tree`、`_edit_load`、`_clear_edit`、`_apply_edit`、`_sync_loop_controls`：分别被 SER-D-034/033/029/028/023-025/006 收录，不另立行。
- `_lota_start` 开头“已在运行则静默返回”（3638-3639）：按钮在运行期已禁用，不可达，无用户可见反馈。
- 静态文案与布局元素不单列：send 区标题「串口发送」、底部提示「勾选「循环」列反复发」、升级页「升级工具」小节标题、分隔线、`_mk_caption`/`_var_toggle_chip`/`section_title` 等控件工厂（升级页四处说明文案因含前置条件与 30 秒核对规则，归入 SER-D-037 作截图对照点）。
- 段尾 4017-4020 起是产测配置文件段（factory_config.json 路径规则），主体在本行段之外，未登记，留给覆盖该行段的读者。
