# 外壳与日志控件分片（来源：main、logview）

## 连接控制
本类无条目

## 日志视图
| P4-001 | 追加一行日志：先入缓冲，由 30ms 节拍批量上屏，单拍最多 4000 行 | logview.py:111;logview.py:441;logview.py:30;logview.py:31 | 串口或工具内部产生一行后调用 append(等级字母, 行文本)，等级取 V/D/I/W/E/RAW/MON；调用后不立即上屏，等下一拍（30ms）统一插入，一次最多消化 4000 行，剩余留到下一拍 | 单测 test_logview_append_tick_batches：连续 append 5000 行后调用一次 _tick，visible_count==4000；再 _tick 一次后 visible_count==5000 |
| P4-002 | 批量追加多行日志 | logview.py:123 | 调用 append_many([(等级, 行), ...])，整批进入同一缓冲，与 append 共用 30ms 节拍与单拍上限 | 单测 test_logview_append_many：append_many 传入 3 行，等 40ms 后 total==3 且 visible_count==3 |
| P4-003 | 清空日志列表 | logview.py:134 | 调用 clear()：日志总数归零、视口回顶部、搜索命中与选中区间一并清空 | 单测 test_logview_clear：append 10 行并选中 2 行、set_search("a") 后 clear()，total==0、visible_count==0、selected_text()==""、match_count==0、at_bottom==True |
| P4-004 | 按日志等级过滤显示（MON 行始终显示） | logview.py:148;logview.py:485;logview.py:508 | 调用 set_level_filter({等级集合})，传 None 表示全显；MON 是工具自身提示，不参与等级过滤、永远可见 | 单测 test_logview_level_filter：追加 D/I/W 各 1 行加 1 行 MON，set_level_filter({"W"}) 后 visible_count==2，且两行分别为 W 与 MON |
| P4-005 | 搜索词高亮（只标记命中，不过滤行） | logview.py:151;logview.py:524;logview.py:497 | 调用 set_search("term")（默认 filter_mode=False）：所有可见行保留，命中行计入 match_count；匹配时把行文本与搜索词都转小写（输入大小写不敏感） | 单测 test_logview_search_highlight：3 行中 1 行含 "abc"，set_search("ABC") 后 visible_count==3 且 match_count==1（待确认：缺注释或提交说明交代 MON 行是否应参与搜索命中统计，原实现 MON 行可见但不计入 match_count，证据 logview.py:485） |
| P4-006 | 搜索过滤模式：只显示命中行 | logview.py:151;logview.py:492 | 调用 set_search(term, True)：不含该词的行从视口隐藏，MON 行仍然显示；term 为空串时等价不过滤 | 单测 test_logview_search_filter：3 行中 1 行含 "err"，set_search("err", True) 后 visible_count==1；再 set_search("", True) 后 visible_count==3 |
| P4-007 | 过滤或搜索条件变化后重建可见集合 | logview.py:154;logview.py:161;logview.py:169 | 条件变化时重建可见行：原先在底部且自动跟随开启的，重建后仍贴底；否则重建后视口回到顶部，选中区间清空 | 单测 test_logview_filter_keeps_bottom：滚到底后 set_level_filter({"I"})，at_bottom 仍为 True；滚到中间后改条件，视口回到顶部且 selected_text()=="" |
| P4-008 | 搜索跳到下一处/上一处（环绕，命中行居中） | logview.py:174 | 调用 search_next(1) 前进、search_next(-1) 后退；命中序号对总数取模环绕，跳转后目标上方保留 n_vis//2 行；无命中时返回 None 且不滚动 | 单测 test_logview_search_next_wrap：3 处命中时连续 search_next(1) 4 次，match_pos 回到 1；无命中时 search_next(1) 返回 None 且顶行不变 |
| P4-009 | 命中计数与当前位置查询 | logview.py:190;logview.py:194 | 读 match_count 得命中总数；读 match_pos 得 1 起的位置，未发生跳转前为 0 | 单测 test_logview_match_pos：set_search("err") 后 match_count==2 且 match_pos==0，search_next(1) 后 match_pos==1 |
| P4-010 | 自动跟随（新日志贴底）开关 | logview.py:198 | 调用 set_autoscroll(True) 立即跳到底部并持续跟随；set_autoscroll(False) 后视口停在原处不再跟随 | 单测 test_logview_autoscroll_toggle：关闭后 append 100 行，顶行不变；重新打开后 at_bottom==True |
| P4-011 | 日志视图主题配色切换 | logview.py:203 | 调用 set_colors(level_colors, mon_color, bg, fg, select_bg, hl_bg)；只更新传入项，None 保持原值，下一次重绘生效 | 单测 test_logview_set_colors：只传 bg="#123456" 后 canvas 的 bg 为 #123456，未传的 fg 保持旧值；再传 fg 后文字色变化 |
| P4-012 | 日志总数与可见行数统计 | logview.py:221;logview.py:225 | 读 total 得全部行数（含被过滤隐藏的行）；读 visible_count 得当前参与绘制的行数 | 单测 test_logview_counts：10 行全可见时 total==10、visible_count==10；等级过滤后 total 不变、visible_count 变小 |
| P4-013 | 判断当前是否停在底部 | logview.py:229 | 读 at_bottom；无可见行时视为在底部 | 单测 test_logview_at_bottom：空视图 at_bottom==True；跳到顶部后 at_bottom==False；回到底部后为 True |
| P4-014 | 跳到底部 | logview.py:236 | 调用 jump_to_bottom()，视口定位到最新一行并保证末行完整可见 | 单测 test_logview_jump_bottom：滚到顶部后 jump_to_bottom()，at_bottom==True |
| P4-015 | 跳到顶部 | logview.py:241 | 调用 jump_to_top()，视口定位到第一行第一段 | 单测 test_logview_jump_top：滚到底后 jump_to_top()，顶行索引为 0 且段索引为 0 |
| P4-016 | 按比例滚动（滚动条拖动） | logview.py:247 | 调用 scroll_to_fraction(frac)，取值 0~1；frac<=0 跳顶、frac>=1 跳底，其余按可见行数与折行段数换算，再夹取到合法范围 | 单测 test_logview_scroll_fraction：100 行时 scroll_to_fraction(0.5) 后顶行索引在 50 附近，0 与 1 的行为分别等于跳顶、跳底 |
| P4-017 | 接入外部滚动条并双向同步 | logview.py:265;logview.py:664;logview.py:680 | 调用 attach_scrollbar(vsb)：vsb 有 set_command 时用它挂回调（自绘细滚动条没有 -command 选项），否则 configure(command=)；用户拖动时回调收到 ("moveto", 0~1) 或 ("scroll", 行数, units/pages)；每次重绘后把视口首尾比例推给滚动条 | 单测 test_logview_attach_scrollbar：挂假滚动条后重绘，其 set 收到 0<=first<last<=1；对 vsb 发 ("moveto", 0.5) 后位置与 scroll_to_fraction(0.5) 一致；对 tk.Scrollbar 挂接不抛 unknown option |
| P4-018 | 鼠标滚轮滚动日志（每格 3 行） | logview.py:89;logview.py:699 | 鼠标停在日志区滚动滚轮：正 delta（向上）滚 3 行，负 delta 向下滚 3 行 | 单测 test_logview_wheel：构造 delta=120 的滚轮事件一次，未到顶时顶行减少 3 |
| P4-019 | X11 滚轮按键 4/5 滚动 | logview.py:90;logview.py:91 | Linux 下滚轮产生 Button-4（上）与 Button-5（下），各滚动 3 行 | 单测 test_logview_button45：触发 <Button-5> 一次，未到底时顶行增加 3 |
| P4-020 | PageUp 上翻一屏 | logview.py:103 | 焦点在日志区时按 PageUp，上翻行数等于当前可视行数（至少 1 行） | 单测 test_logview_pageup：画布高 186px、行高 18px（可视 10 行）时按一次 PageUp，顶行减少 10 |
| P4-021 | PageDown 下翻一屏 | logview.py:104 | 焦点在日志区时按 PageDown，下翻行数等于当前可视行数（至少 1 行） | 单测 test_logview_pagedown：画布高 186px、行高 18px 时按一次 PageDown，顶行增加 10 |
| P4-022 | Home 键跳到顶部 | logview.py:105 | 焦点在日志区时按 Home | 单测 test_logview_home_key：滚到底后按 Home，at_bottom==False 且顶行为第一行 |
| P4-023 | End 键跳到底部 | logview.py:106 | 焦点在日志区时按 End | 单测 test_logview_end_key：滚到顶后按 End，at_bottom==True |
| P4-024 | 单击定位并开始选择 | logview.py:92;logview.py:723 | 左键单击日志任意位置：光标吸附到最近字符边界，起点与终点同为该点，同时把键盘焦点交给日志区 | 单测 test_logview_press_selection：点击第 2 行第 5 字符处后选中起点终点都是 (1,5)，selected_text()=="" |
| P4-025 | 双击选中单词（字母/数字/下划线） | logview.py:93;logview.py:733 | 双击单词内部选中整个连续 [A-Za-z0-9_]；双击非单词字符只选中该 1 个字符；双击空行不改变选区 | 单测 test_logview_double_click_word：双击 "abc def" 的 d 处后 selected_text()=="def"；双击 "," 处后 selected_text()=="," |
| P4-026 | 拖动选择，拖出视口自动延伸到首/尾 | logview.py:94;logview.py:758 | 按下后按住拖动：鼠标高于顶部内边距时选区延伸到视口首行行首，鼠标低于底部内边距时延伸到末行行尾 | 单测 test_logview_drag_beyond_top：从第 5 行按下拖到 y 小于顶部内边距，选区终点为 (0,0)；向下拖出同理到末行行尾 |
| P4-027 | 松开鼠标结束拖动 | logview.py:95;logview.py:776 | 松开左键后选区固定，之后移动鼠标不再改变选区 | 单测 test_logview_release_ends_drag：release 后再发 <B1-Motion>，选区与 selected_text() 都不变 |
| P4-028 | Ctrl+C 复制选中文本到剪贴板 | logview.py:96;logview.py:827 | 有选区时按 Ctrl+C 把选中文本写入系统剪贴板；无选区或选区为空时不写剪贴板 | 单测 test_logview_copy：选中 "abc" 后 Ctrl+C，剪贴板为 "abc"；清空选区后先把剪贴板置 "x" 再按 Ctrl+C，剪贴板仍为 "x" |
| P4-029 | Ctrl+A 全选当前可见行 | logview.py:97;logview.py:779 | 按 Ctrl+A 选中当前所有可见行（受等级/搜索过滤影响，被隐藏的行不选） | 单测 test_logview_select_all：过滤后可见 2 行时按 Ctrl+A，selected_text() 等于这 2 行按换行拼接 |
| P4-030 | 取选中文本（多行按换行拼接） | logview.py:788 | 调用 selected_text()：无选区或单点选区返回空串；跨逻辑行时按行用换行符拼接，不受屏幕折行影响 | 单测 test_logview_selected_text_multiline：选择第 1 行第 2 字符到第 3 行第 1 字符，结果为三段按换行拼接 |
| P4-031 | 数字键 1~9 设置/取消颜色高亮 | logview.py:98;logview.py:99;logview.py:807 | 选中一段文本后按 1~9（含小键盘）：把该文本加入对应颜色槽；再按同一数字且选中内容相同则取消该槽；无选中文本时按数字清除该槽 | 单测 test_logview_highlight_slot：选中 "ERR" 按 1 后 highlight_terms[1]=="ERR"，再按 1 后槽 1 消失；无选区按 2 后槽 2 不存在 |
| P4-032 | 数字键 0 清除全部高亮 | logview.py:101;logview.py:102;logview.py:821 | 按 0（含小键盘）清空 1~9 全部高亮槽 | 单测 test_logview_clear_highlights_key：设置 3 个槽后按 0，highlight_terms 变为空表 |
| P4-033 | 高亮词表查询 | logview.py:803 | 读 highlight_terms 得到“槽号到词”的副本，外部改副本不影响内部状态 | 单测 test_logview_highlight_terms_copy：取到字典后删除一个键，内部槽位数量不变 |
| P4-034 | 九个高亮槽的默认颜色与高亮文字色 | logview.py:36;logview.py:45;logview.py:652 | 未传 highlight_colors 时槽 1~9 依次为 #ffd54f、#4dd0e1、#81c784、#ffb74d、#f48fb1、#b39ddb、#e57373、#dce775、#64b5f6；高亮区文字统一用 #000000 | 单测 test_logview_highlight_default_colors 断言九色表；截图对照：命中槽 1 的一段底色为 #ffd54f、文字为 #000000 |
| P4-035 | 跨行高亮（选区含换行时逐行着色） | logview.py:559 | 选中含换行的多行文本后按数字键：首行取选区尾部、中间整行、末行取选区头部都着色；再按同一数字取消 | 单测 test_logview_multiline_highlight：选中 "aa\nbb" 后按 1，两行对应区间均着色且 highlight_terms[1]=="aa\nbb" |
| P4-036 | 窗口尺寸变化后重排折行并保持位置 | logview.py:88;logview.py:393;logview.py:401 | 拖动窗口改变日志区宽高：变化经 40ms 防抖后统一处理；在底部时保持贴底，否则按原顶部字符偏移重新定位 | 单测 test_logview_resize_keeps_bottom：贴底状态把画布宽由 400 改 200 并触发 Configure，等 40ms 后 at_bottom 仍为 True；非贴底时顶行索引不变 |
| P4-037 | 长行按视口宽度折行、制表符展开 | logview.py:306;logview.py:557 | 单行超过行宽时按字符宽度折成多段显示；行内制表符按 4 个空格宽度显示；行内换行拆成独立显示段，但逻辑行仍算一条（选择与复制不受折行影响） | 单测 test_logview_wrap_and_tab：行宽 80px 时输入 200 个字符，该行返回段数大于 1；含制表符的行显示文本中制表符被替换为 4 个空格 |
| P4-038 | 行高与最小可视行数 | logview.py:32;logview.py:56;logview.py:415 | 行高取 18px 与字体行距的较大值；可视行数等于可用高度除以行高，不足 1 行按 1 行处理 | 单测 test_logview_row_height：字体行距为 20px 时行高为 20；画布高 10px 时可视行数为 1 |
| P4-039 | 按等级着色（MON 用等宽色，未定义等级用前景色） | logview.py:648;logview.py:649 | 渲染时 MON 行用 mon_color（默认 #c4a6ff）；V/D/I/W/E 用 level_colors 对应色；等级色表里没有的用 fg（默认 #e7ecf5） | 截图对照：MON 行文字为 #c4a6ff；单测 test_logview_level_color 断言三个分支取色 |
| P4-040 | 当前搜索命中行整行底色 | logview.py:618;logview.py:628 | 用 search_next 跳转后，命中的那一行整行铺 hl_bg（默认 #3a3a1f）底色 | 截图对照：搜索 "err" 后跳转，目标行整行底色为 #3a3a1f，其他行无底色 |
| P4-041 | 选中区间底色 | logview.py:599;logview.py:641 | 拖选、双击或 Ctrl+A 形成选区后，选中字符区间铺 select_bg（默认 #253147） | 截图对照：Ctrl+A 后正文区域底色为 #253147；单测 test_logview_selection_span 断言区间裁切 |
| P4-042 | 高亮区文字反色重绘 | logview.py:652 | 命中高亮槽的字符在彩色底之上再用 highlight_fg（默认 #000000）重绘文字，保证对比度 | 截图对照：槽 1 命中处文字为 #000000、底色 #ffd54f |
| P4-043 | 滚动条位置按比例同步 | logview.py:664;logview.py:676 | 每次重绘后按首行/末行位置（含折行段比例）算出 first/last 推给滚动条，末值上限 1.0 | 单测 test_logview_scrollbar_ratio：100 行、可视 10 行、停在顶部时假滚动条收到 first==0 且 last 约 0.1（误差 0.01 内） |
| P4-044 | 空视图时滚动条占满 | logview.py:669 | 无可见行时把滚动条设为 (0.0, 1.0)，滑块铺满轨道 | 单测 test_logview_empty_scrollbar：clear() 后假滚动条收到 (0.0, 1.0) |
| P4-045 | 自动跟随时新日志贴底 | logview.py:476;logview.py:499 | 自动跟随开启时每拍消化新行后把视口移到最新行；关闭时消化新行不改动视口 | 单测 test_logview_follow_new_lines：先滚到中间再 append 20 行，顶行不变；打开自动跟随后 append 1 行，at_bottom==True |

## 发送面板
本类无条目

## 命令表
本类无条目

## XMODE
本类无条目

## 产测
本类无条目

## 升级与 OTA
本类无条目

## 音频
本类无条目

## 云端 JOYINSIDE
本类无条目

## 设置与主题
| P4-046 | 配色按钮显示当前配色 | main.py:253-314;main.py:306-313;main.py:540-549 | 导航栏底部贴底按钮：左侧 12 像素主色方块，中间当前配色中文名，右端 ▾；悬停时加 elevated 浅底、指针 hand2 | 截图对照按钮三要素；断言按钮显示的文字等于 theme.palette_label() 当前值 |
| P4-047 | 配色菜单弹出与选择 | main.py:316-357;main.py:329-333 | 点配色按钮在按钮上方（y 减去菜单高度）弹出 tearoff=0 菜单；按固定顺序列 10 套配色，标签为“中文名 · 深/浅”；选中项回调应用新配色；菜单颜色在建立时取值，换配色后丢弃重建 | 点开菜单截图对照 10 项、每项带“· 深”或“· 浅”后缀；选“松林 · 深”后断言 theme.palette() == "forest"；换配色后再开菜单，断言菜单底色为新配色 card 色 |
| P4-048 | 换配色全局生效并写入文件 | main.py:640-673;main.py:83-95;main.py:54;main.py:76;main.py:93 | 选中配色后：set_palette 解析并刷新 ttk（深浅变化时改标题栏），把 {"theme": 配色名} 写入与 main.py 同目录的 settings.json（键名 theme、UTF-8、indent=2）；再重绘状态栏/细轨/导航栏/分隔条/页面区；页面有 apply_theme 就自己刷，否则按颜色角色 retint | 切换到“松林”后断言 settings.json 内容为 {"theme": "forest"}；重启后断言 theme.palette() == "forest" |
| P4-049 | 换配色不重建页面，保留运行状态 | main.py:645-647;main.py:666-673 | 换配色只重新上色，不销毁重建页面对象：串口连接、录音、已有日志都保留 | 连接串口收到数据后换配色，断言串口仍连接、日志行数不减、录音状态不变 |
| P4-050 | 启动恢复上次配色并按别名收敛 | main.py:61-80;main.py:595;main.py:597;theme.py:426;theme.py:509-522 | 读 settings.json 的 theme 键；文件不存在/不可读/非法 JSON/顶层非对象/theme 缺键或空串或非字符串 → 回落默认配色 graphite；名字合法则用之，dark 映射 graphite、light 映射 ivory，其余未知值回落 graphite | 分别构造 5 种坏文件（缺失、非法 JSON、顶层为列表、theme 空串、theme 为未知名）启动，断言 theme.palette() == "graphite"；theme 写 "light" 时断言为 "ivory" |
| P4-051 | 原生标题栏深浅跟随配色 | theme.py:747-768;theme.py:552-569;main.py:623 | 仅 Windows：先取顶层父窗口，先试属性号 20（Win10 1809+）再试 19，成功即止；只在深色与浅色模式发生变化时调用，同色系内换配色不重复调用；启动时在窗口映射后调一次 | 深色配色下标题栏为深色、切浅色配色后变浅色；从 graphite 换 midnight 时断言未再次调用（打桩计数为 0）；截图对照 |
| P4-052 | 界面与等宽字体族探测及兜底 | theme.py:26-30;theme.py:499-501;theme.py:572-585;theme.py:638-645 | 界面字体按 Microsoft YaHei UI → Microsoft YaHei → Segoe UI Variable → Segoe UI → Helvetica Neue → Arial 顺序取第一个系统可用，全不可用回落 TkDefaultFont；等宽字体按 Cascadia Mono → JetBrains Mono → Cascadia Code → Consolas → Courier New，全不可用回落 Courier New | 单测 test_font_pick_first_available（家族集合只含 Arial 时返回 Arial）与 test_font_pick_fallback（空集合返回兜底名）；断言 theme.ui()[0] 属于候选或兜底 |
| P4-053 | 五级字号刻度 | theme.py:34-38;theme.py:648-662 | 提示 8、字段与按钮 9、正文与输入框 10、卡片标题 12、应用名 15 磅；ui(size, bold) 与 mono(size, bold) 只按这些刻度取字体描述 | 单测断言 FS_XS/FS_SM/FS_BASE/FS_MD/FS_LG == (8,9,10,12,15)；断言 theme.ui(12, True) == (字体族, 12, "bold")、theme.mono(9)[0] == 等宽族 |
| P4-054 | 间距与圆角刻度 | theme.py:42-52 | 间距只取 4/8/12/16/24/32，圆角只取 5/8/12；界面各处 padding 与圆角都取这些值 | 单测断言 SP_XS..SP_XXL == (4,8,12,16,24,32)、RADIUS_SM/MD/LG == (5,8,12)；截图量取卡片内边距 12、按钮圆角 8 |
| P4-055 | 十套配色清单与固定顺序 | theme.py:89-313;theme.py:419-420;theme.py:525-532 | 深色 6 套在前（石墨=VS Code、极夜、松林、咖啡、紫夜、玄武），浅色 4 套在后（象牙、纸白、雾灰、沙丘）；palettes() 返回 (键, 中文名, dark/light) 三元组 | 断言 [p[0] for p in theme.palettes()] == PALETTE_ORDER、长度 10、前 6 项 mode 均为 dark、后 4 项为 light |
| P4-056 | 配色名收敛与旧名别名 | theme.py:424-426;theme.py:509-522 | 空值或非法名 → graphite；dark → graphite，light → ivory；合法键原样返回 | 单测四组输入（"" / None / "dark" / "light" / "rainbow"）断言输出依次为 graphite、graphite、graphite、ivory、graphite |
| P4-057 | 每套配色自动派生语义色 | theme.py:387-405 | 由身份色派生：shadow 为卡片落影线（深色 ×0.62、浅色 ×0.88）、nav_active_bg=nav_active、nav_active_bar=accent、status_bg=panel、on_accent=accent_fg、accent_text 为按对比度推过的 accent | 单测遍历 10 套配色断言 PALETTES[k]["status_bg"]==panel、["nav_active_bar"]==accent、["on_accent"]==accent_fg、shadow 与 card 的通道比符合系数 |
| P4-058 | 强调色当文字时自动达标对比度 | theme.py:316-330;theme.py:333-381;theme.py:403-405 | accent_text 从 accent 出发，深色模式逐级调亮（每级 ×1.08）、浅色模式逐级调暗（每级 ×0.96），最多 24 级；目标对比度 3.6:1，压在 accent_soft 上；仍不达标用纯白（深色）或纯黑（浅色） | 单测遍历 10 套配色断言 (max+0.05)/(min+0.05) ≥ 3.6；断言 accent_text 与 accent_soft 组合的对比度达标 |
| P4-059 | 浅色配色弱化小字加深 | theme.py:409-416 | 象牙 #6f6a61、纸白 #6e757d、雾灰 #6d7885、沙丘 #7a7059 覆盖原 faint，使端口、等级、单位等说明性小字在底色与浅底上都看得清 | 单测断言四套配色 faint 等于上述固定值；这四套配色各截一张图，对照说明性小字可辨认 |
| P4-060 | 状态色语义固定不随配色改 | theme.py:57-84 | 成功/警告/危险/信息/命令行（ok/warn/danger/info/shell）与 on_danger 只在深色、浅色两套里各定一份，10 套配色共用；shell 专用于工具自身提示文字 | 单测断言 10 套配色的 ok/warn/danger/info/shell 只取两种值（按深浅）；断言两套各含 10 个键 |
| P4-061 | 日志等级颜色 | theme.py:430-447;theme.py:612-624;theme.py:823-831 | V/D/I/W/E/R 六种等级深浅各一套；JOYTOOL 侧“RAW”（无等级前缀的裸输出）映射到 R，未识别等级也按 R 上色 | 单测断言 level_color("RAW") == level_color("R")、level_color("?") == level_color("R")；断言 set(level_colors()) == {"V","D","I","W","E","RAW"} |
| P4-062 | 数字键高亮底色 | theme.py:451-474;theme.py:627-635 | 1~9 共 9 个槽位各一色，深浅各一套，色相分散且不随配色变化；深色下 1 号槽为 #2a6640 | 单测断言 highlight_color(1) == HIGHLIGHT_COLORS["dark"][0]、9 次取颜色去重后长度为 9（疑似缺陷：原实现对槽位不做 1~9 范围校验，slot=0 静默取到第 9 号色、slot 大于 9 抛 IndexError，证据 theme.py:627-635） |
| P4-063 | 取色接口与用错色名的可见提示 | theme.py:588-609 | get(key) 传 "#rrggbb" 原样返回；传不存在的语义色名返回洋红 #ff00ff，界面上一眼看出用错色名；colors() 给当前配色完整字典、mode() 给 dark/light | 单测断言 theme.get("#123456") == "#123456"、theme.get("no_such_role") == "#ff00ff"、theme.colors() is PALETTES[theme.palette()] |
| P4-064 | ttk 控件扁平化配色 | theme.py:707-744 | 强制 clam 主题；下拉框底色/文字色/箭头色/描边色/焦点描边按配色取值，内边距 8×4；弹出列表用 option_add 上背景、前景、选中底色与选中字色，边框宽 0 | 截图对照下拉框与弹出列表颜色等于当前配色；换配色后点开下拉框，断言焦点描边色等于新配色 accent |
| P4-065 | 控件按颜色角色登记并递归重上色 | theme.py:665-704 | paint(widget, bg="card", fg="text", ...) 立即上色并把角色记在控件上；换配色时 retint 递归整棵控件树：有 on_theme() 的控件交它自己刷，否则按登记的角色重新上色；控件已销毁（TclError）则跳过 | 单测构造 Frame 用 paint 登记后换配色，断言颜色等于新配色值；单测用带 on_theme 的桩控件断言其被调用一次且不按角色覆盖 |
| P4-066 | 旧字体记号兼容字典 | theme.py:791-820 | F 字典提供 12 个旧记号（label/label_b/body/body_b/nav/nav_b/title/big/huge/mono/mono_b/mono_sm），按当前字体族与字号刻度生成，其中 7 个加粗；init 探测字体后重建，已有引用不失效 | 单测断言 F 含 12 个键、F["huge"] 字号 26、F["mono_sm"] 用等宽族且字号 9、F["big"] 带 bold（待确认：缺 tools/joytool 下仍读取 theme.F 的调用点清单，本行段外） |
| P4-067 | 旧等级色与工具提示色接口 | theme.py:823-840 | level_colors() 返回 {V,D,I,W,E,RAW} 六键整套等级色；mon_color() 返回当前模式 shell 色，用作连接/断开/等待等工具自身提示文字色 | 单测断言 level_colors() 键集与 level_color 单值一致；断言 mon_color() == STATUS_COLORS[theme.mode()]["shell"] |
| P4-068 | 旧换配色与标题栏接口 | theme.py:843-875 | set(name) 只改配色名与深浅、不刷 ttk 与标题栏；apply_style(root) 等同 apply_ttk；apply_window_chrome(root) 按当前深浅设原生标题栏 | 单测断言 set("forest") 后 theme.palette()=="forest" 且 ttk 未被重建（打桩计数为 0）；断言 apply_style 与 apply_ttk 的行为一致 |

## 窗口与交互
| P4-069 | 启动进入主窗口并首屏显示“串口助手”页 | main.py:587-620;main.py:618;main.py:620 | 运行 python tools/joytool/main.py（或 pythonw 启动）；启动即建串口页并切为当前页，导航“串口助手”高亮 | 冒烟脚本断言 app._current_page == "serial"；启动首帧截图对照右侧为串口助手页 |
| P4-070 | 窗口标题显示品牌名与副标题 | main.py:24-25;main.py:598 | 启动后看标题栏/任务栏，文字固定为“JOYTOOL · 设备调试中心”（APP_NAME / APP_TAGLINE） | 断言 app.title() == "JOYTOOL · 设备调试中心" |
| P4-071 | 窗口最小尺寸限制 | main.py:27-28;main.py:599 | 拖窗口边框缩到极小；宽不小于 1180 像素、高不小于 740 像素 | 断言 app.minsize() == (1180, 740)；拖到极限后截图量取客户区宽高 |
| P4-072 | 启动时先给还原尺寸再最大化 | main.py:29-32;main.py:98-110;main.py:113-134;main.py:600 | 屏幕 1920×1080 时宽 = min(1500, 1920×0.72=1382) = 1382、高 = min(960, 1080×0.70=756) = 756，水平居中、垂直取屏幕高 1/3 处，随后置 zoomed；无 zoomed 状态的窗口管理器保持该居中尺寸 | 1920×1080 下点标题栏“还原”，窗口为 1382×756 且水平居中、偏上；截图对照 |
| P4-073 | 窗口图标可缺失启动 | main.py:601-605;main.py:795-803 | 加载与 main.py 同目录的 app.ico；文件缺失或非 Windows 图标格式时不带图标启动，界面照常可用（异常被忽略） | 临时改名 app.ico 后启动：进程不崩、标题栏为系统默认图标；复原后图标正常显示 |
| P4-074 | 底部全局状态栏显示页面状态文字 | main.py:606-638;main.py:806-822;main.py:818 | 状态栏高 26 像素、贴窗口底部、左对齐，初始文字“就绪”，左右内边距 12、上下 5；页面通过 set_status(text) 覆盖文字，这是唯一出口 | 启动后断言 app._status_var.get() == "就绪"；连接串口后断言状态栏文字等于页面最近一次传入值 |
| P4-075 | 左侧细轨按钮展开/收起导航栏 | main.py:37;main.py:842-862;main.py:675-681;main.py:713;main.py:718 | 点 34 像素宽细轨上的按钮切换：展开态按钮文字 ◀、收起态 ☰；细轨关掉尺寸传播，不被按钮字宽撑开 | 连点两次断言 _sidebar_visible 逐次取反、_toggle_btn 文字在 ◀ 与 ☰ 间切换；截图量取细轨宽 34 像素 |
| P4-076 | 收起导航后页面区占满窗口宽度 | main.py:714-718;main.py:839-840 | 收起时导航栏与分隔条一起移出布局，页面区（分栏右栏）扩到细轨右侧全宽；展开时按 导航栏-分隔条-页面 顺序插回 | 收起前后截图对比页面区左边界；断言 _split.first.winfo_ismapped() 为 False、页面区宽度增加 208 像素以上 |
| P4-077 | 展开导航前让串口发送面板让位 | main.py:696-707;main.py:675-681 | 展开导航会挤窄页面区：若串口页发送面板已展开且两边放不下，先收起发送面板；发送面板拒绝收起（循环发送进行中）则放弃本次展开 | （待确认：缺 serial_page.py 中 _can_share_with_sidebar / _set_send_panel_visible 的定义，本行段外）真机步骤：打开发送面板并开循环发送后点展开按钮，期望导航保持收起、页面区宽度不变（疑似缺陷：原实现放弃展开时状态栏与按钮均无任何提示，用户点了没反应，证据 main.py:704-707、main.py:681） |
| P4-078 | 导航栏与页面区可拖动分栏 | main.py:34-37;main.py:835-837 | 初始导航占可用宽度 16%，导航最小 208 像素、页面区最小 620 像素；拖动分隔条即时改变两栏宽度 | 启动断言左栏宽 ≈ 可用宽×0.16（误差 ≤2 像素）；拖到两端极限断言左栏 208、右栏 ≥620；截图对照 |
| P4-079 | 页面导航项切换页面 | main.py:58;main.py:879-883;main.py:721-741 | 两项：“串口助手”（键 serial）、“JOYINSIDE”（键 cloud）；点击后只 pack 对应页面、另一页 pack_forget；键非法时什么都不做 | 依次点击两项，断言 _current_page 依次为 serial、cloud，且同时只有一个页面 winfo_ismapped() 为 True |
| P4-080 | 导航选中态高亮 | main.py:39;main.py:176-185;main.py:201-218 | 选中项底色取 nav_active、文字取 text 色，左边缘画 3 像素宽 accent 竖条，竖条上下留白按文字行高居中，形如书签 | 截图对照选中项左竖条宽 3 像素、颜色等于当前配色 accent；切换页面后竖条跟随到新项 |
| P4-081 | 导航项悬停反馈 | main.py:199-211;main.py:220-240 | 鼠标移入：elevated 浅底 + 文字转 text 色 + 指针 hand2；移出：恢复无底、文字 muted；悬停态不画竖条 | 悬停前后各截一张图对比底色差异；断言 _hover 标志与截图一致、悬停项无竖条 |
| P4-082 | 品牌区标记与疏排标题 | main.py:24-25;main.py:43-48;main.py:382-412;main.py:458-507;main.py:509-524 | 左上角圆角主色方块边长 26 像素，内部信号折线按 0~1 相对坐标取点、内边距 6、线宽 2、圆头圆角；标题 JOYTOOL 逐字加 2 像素字距，副标题“设备调试中心”用弱化小字排在标题正文下沿再留 4 像素 | 截图量取方块 26×26、标题字距 2 像素、副标题与标题间距；断言 APP_NAME=="JOYTOOL"、APP_TAGLINE=="设备调试中心" |
| P4-083 | 品牌标题随导航宽度自动缩字号 | main.py:40-42;main.py:440-456;main.py:458-489 | 可用宽度 = 控件宽 - 2×8 - 26 - 8；从 15 磅逐级试到 10 磅，取第一个排得下的字号，全放不下用 10 磅 | 把导航栏拖到最窄（208 像素），标题完整不裁切；断言 _fit_title(208) 返回值在 10~15 之间且 _fit_title(400) 为 15 |
| P4-084 | 空闲时预建剩余页面 | main.py:615-626;main.py:757-768 | 首屏只建串口页；启动 1200 毫秒后开始，每 50 毫秒建一个剩余页面（当前仅 cloud），全部建完不再排下一拍 | 启动瞬间断言 "cloud" 不在 app._pages；1.5 秒后断言已建；首次点 JOYINSIDE 无可感卡顿（秒表 <100 毫秒） |
| P4-085 | 首次访问未建页面时按需建页 | main.py:527-573;main.py:729-731 | 取未建页面键时现场构建再返回；遍历（values/items/keys）只看到已建页面，不会顺带把页面全建出来；无对应构建器时抛 KeyError（get 返回默认值） | 断言首次 app._pages["cloud"] 后该键已存在；断言 list(app._pages.keys()) 只含已建页面；断言非法键 app._pages.get("x") 为 None |
| P4-086 | 关窗释放资源后退出 | main.py:627;main.py:770-792 | 点窗口关闭按钮：先取消空闲预建定时器，再对每个页面调 shutdown()（页面没有该方法就跳过、抛异常也继续），最后 destroy() | 连接串口后关窗，断言进程退出、对应 COM 口可被其他工具立即打开、预建定时器 after id 已取消 |
| P4-087 | 开启 DPI 感知避免文字发虚 | theme.py:771-784;main.py:594 | 创建 Tk 根窗口之前调 SetProcessDpiAwareness(1)；仅 Windows 生效，调用失败或非 Windows 直接跳过 | 在 150% 缩放下启动，截图文字边缘锐利（与未开启时对比）；断言非 win32 平台函数直接返回不抛异常 |
| P4-088 | 圆角扁平按钮四种外观风格 | controls.py:29;controls.py:100 | 构造 FlatButton(kind=...)，kind 取 primary/ghost/subtle/danger，默认 ghost；每种风格分别定义常规、悬停、按下的底色、文字色与描边 | 截图对照：四个按钮依次用四种 kind，常规态底色为 accent、elevated、父容器底色、danger_soft；悬停态切到 accent_hover、border、elevated、danger |
| P4-089 | 按钮悬停与离开的高亮切换 | controls.py:131;controls.py:132;controls.py:222;controls.py:234 | 鼠标移入按钮变悬停色，移出恢复常规色；禁用态不响应悬停 | 单测 test_button_hover_states：触发 <Enter> 后内部视觉状态为 hover，触发 <Leave> 后为 normal |
| P4-090 | 按钮按下与抬起触发回调 | controls.py:133;controls.py:134;controls.py:246;controls.py:258 | 左键按下变按下色，抬起恢复悬停色并执行构造时传入的 command；禁用态按下、抬起都不执行回调 | 单测 test_button_click_command：注册计数回调，<Button-1> 加 <ButtonRelease-1> 后计数加 1；set_enabled(False) 后同样操作计数不变 |
| P4-091 | 按钮可用键盘操作 | controls.py:122;controls.py:124;controls.py:135;controls.py:136;controls.py:138 | 按钮 takefocus=1 可被 Tab 聚焦，聚焦后按空格或回车等同点击一次 | 单测 test_button_keyboard：focus_set 后分别触发 <Key-space> 与 <Return>，回调各执行一次 |
| P4-092 | 按钮禁用外观 | controls.py:164;controls.py:196;controls.py:197 | 调用 set_enabled(False)：无底色、文字用 faint 色、鼠标指针改为箭头；重新启用恢复原风格 | 截图对照：禁用按钮无填充、文字为 faint 色；单测 test_button_disabled_roles 断言取色返回父容器底色、faint、无描边、arrow 指针 |
| P4-093 | 更新按钮文字并按新文字重算宽度 | controls.py:176 | 调用 set_text("新文字")，画布宽高按新文字测量宽加两侧内边距重算 | 单测 test_button_set_text_width：set_text 后画布宽等于字体测量宽加 2 倍水平内边距 |
| P4-094 | 按钮最小高度与默认内边距 | controls.py:20;controls.py:100;controls.py:101;controls.py:157 | 高度取 max(27px, 字体行距加 2 倍垂直内边距)；默认水平内边距 11px、垂直 5px；文字默认居中，anchor="w" 时左对齐 | 单测 test_button_min_height：小字号下画布高为 27；padx=0 时宽度等于文字测量宽 |
| P4-095 | 按钮主题切换后重新取色 | controls.py:160 | 主题切换后调用 on_theme()，按当前视觉状态（常规/悬停/按下）重新取色重绘 | 单测 test_button_on_theme：切换主题后 on_theme()，画布文字与底色图元按新主题色重画 |
| P4-096 | 可点击小标签 Chip 的点击转发 | controls.py:274;controls.py:301;controls.py:375 | 点击 Chip 时执行外部通过构造参数 command 或 set_command 挂上的回调；Chip 自己不切换状态，由所属分组决定 | 单测 test_chip_click_forwards：注册回调后触发 <Button-1>，回调执行一次且 is_active() 不变 |
| P4-097 | Chip 键盘激活 | controls.py:304;controls.py:305;controls.py:307 | Chip takefocus=1，聚焦后空格或回车等同点击一次 | 单测 test_chip_keyboard：focus_set 后触发 <Return>，回调执行一次（待确认：缺界面规格说明键盘焦点是否需要可见焦点环，原实现只把焦点交给控件不绘制焦点提示，证据 controls.py:295） |
| P4-098 | Chip 悬停提亮 | controls.py:302;controls.py:303;controls.py:386;controls.py:397 | 鼠标移入未激活的 Chip：文字变 text 色、底色 elevated、加 border 描边；移出恢复 | 截图对照：悬停 Chip 与常规 Chip 底色明显不同；单测 test_chip_hover_flag 断言悬停标志与取色 |
| P4-099 | Chip 激活态配色 | controls.py:327;controls.py:354;controls.py:357 | set_active(True) 后底色为 accent_soft；构造时给了等级码则文字用该等级色，否则用 accent_text | 单测 test_chip_active_style：level="W" 的 Chip set_active(True) 后文字色等于该等级色；无等级的等于 accent_text |
| P4-100 | Chip 最小高度与内边距 | controls.py:21;controls.py:291;controls.py:292 | 高度取 max(24px, 字体行距加 6px)，左右各 9px 内边距 | 单测 test_chip_min_height：小字号下画布高为 24 |
| P4-101 | 标签组多选：再点一次取消 | controls.py:409;controls.py:412;controls.py:491 | ChipGroup(multiple=True) 时点已选标签取消选中，点未选标签加入选中集合 | 单测 test_chipgroup_multi：初始选中 {"I"}，点 "I" 后 selected() 为空集，点 "W" 后为 {"W"} |
| P4-102 | 标签组单选：点另一个切换，点已选中的不变 | controls.py:493;controls.py:494 | multiple=False 时点未选标签会先清空其他选中再选中它；点已选中的标签保持原样 | 单测 test_chipgroup_single：初始 {"A"}，点 "B" 后为 {"B"}，再点 "B" 仍为 {"B"} |
| P4-103 | 标签组选中变化回调 | controls.py:479;controls.py:497 | 每次点击导致选中集合变化后调用 on_change(当前选中集合) | 单测 test_chipgroup_on_change：点一次标签，回调收到只含该键的集合 |
| P4-104 | 标签组初始选中不触发回调 | controls.py:438;controls.py:467 | 构造时传 active 集合只设置显示状态，不调用 on_change | 单测 test_chipgroup_init_no_notify：构造时传 active=("I",)，回调计数为 0 且该标签为激活态 |
| P4-105 | 标签组底板颜色可更换 | controls.py:444 | 调用 set_background(语义色名) 让分组底色跟随卡片或输入区背景 | 单测 test_chipgroup_set_background：set_background("card") 后分组底色等于主题 card 色 |
| P4-106 | 标签组暴露控件映射供外部挂提示 | controls.py:459 | 调用 chips() 得到“键到 Chip”的副本，可逐个挂悬浮提示；改副本不影响分组状态 | 单测 test_chipgroup_chips_copy：取到字典后删一个键，分组 selected() 仍正常返回 |
| P4-107 | 状态标签五种状态色 | controls.py:57;controls.py:62;controls.py:561 | StatusPill(text, state=...) 的 state 取 idle/ok/warn/danger/info，圆点分别用 faint/ok/warn/danger/info 色，直径 8px，文字用 muted 色 | 截图对照：五个状态标签圆点颜色依次为 faint、ok、warn、danger、info；单测 test_statuspill_state_color 断言状态到色名映射 |
| P4-108 | 更新状态标签文字与状态 | controls.py:538 | 调用 set("已连接", "ok")，文字与圆点颜色同时更新，画布宽高按新文字重算 | 单测 test_statuspill_set：set 后宽度变化且内部状态为 ok |
| P4-109 | 卡片容器的圆角底、顶部高光与底部落影 | controls.py:568;controls.py:621;controls.py:626;controls.py:630 | 建 Card(bg="card", border="border_soft", radius=RADIUS_LG)：底板画圆角矩形加描边，宽大于 2 倍圆角加 8 且高大于 24 时再画顶部亮线与底部深线 | 截图对照：卡片上沿一道亮线、下沿一道深线；单测 test_card_plate_conditions：宽 100、高 20 时不存在高光与落影图元 |
| P4-110 | 卡片尺寸变化或主题切换后重绘底板 | controls.py:599;controls.py:603 | 卡片尺寸变化（Configure）或调用 on_theme() 后按新尺寸与新配色重画底板 | 单测 test_card_redraw_on_resize：改变尺寸后底板图元覆盖新宽高；切主题后底色为新主题色 |
| P4-111 | 1 像素分隔线 | controls.py:634;controls.py:643 | 调用 separator(parent, orient="horizontal"/"vertical") 得到已上色（border_soft）的 1px 横线或竖线 | 单测 test_separator：horizontal 时高度为 1，vertical 时宽度为 1 |
| P4-112 | 圆角输入框的聚焦描边 | controls.py:651;controls.py:685;controls.py:686;controls.py:827;controls.py:838 | 点击输入框或用 Tab 进入时描边换 accent 色形成焦点环，失焦恢复 border 色 | 截图对照：聚焦输入框描边为主色、失焦为常规描边；单测 test_roundentry_focus_border 断言两态取色 |
| P4-113 | 输入框内边距与按字符数定宽 | controls.py:18;controls.py:19;controls.py:659;controls.py:682 | 文字与边框左右各留 8px、上下各 4px；width=12 表示按 12 个字符宽度换算请求宽度 | 单测 test_roundentry_padding：画布请求宽等于内部输入框请求宽加 16，请求高加 8 |
| P4-114 | 输入框对外接口转发 | controls.py:691;controls.py:718;controls.py:730 | 对 RoundEntry 调 configure/config/bind/get/icursor 等：外观相关选项转给内部输入框，其余转给外层 Frame，未定义属性也转发给内部输入框 | 单测 test_roundentry_forward：get() 返回内部输入框内容；bind("<Return>", cb) 后内部输入框回车触发 cb；set bg 后内部输入框底色改变 |
| P4-115 | 输入框只读态底色与选中配色 | controls.py:704;controls.py:764;controls.py:765 | 传 state="readonly" 时底色用 elevated（不是系统白底）；选中文字用 accent 底配 accent_fg 字 | 截图对照：只读输入框底色与卡片同为深色、无白块；单测 test_roundentry_readonly_bg 断言只读底色为 elevated |
| P4-116 | 输入框随容器拉伸填满 | controls.py:768;controls.py:814;controls.py:822 | 外层尺寸变化时把内部输入框按新尺寸减去内边距拉伸，并重画圆角底 | 单测 test_roundentry_resize_fill：画布宽 200 时内部输入框宽为 184 |
| P4-117 | 统一样式输入框工厂 | controls.py:850 | 调用 entry(parent, textvariable=..., width=...) 直接得到用法与普通输入框一致的圆角输入框 | 单测 test_entry_factory：返回值支持 get/insert 与 StringVar 双向联动 |
| P4-118 | 分组标题：左侧主色竖条加标题文字 | controls.py:864;controls.py:888;controls.py:919 | 建 SectionTitle(parent, text, bg=...) 或走工厂 section_title()：左侧 3px 宽主色圆角竖条（高度随标题文字高度减 4），右侧加粗标题 | 截图对照：标题左侧有 3px 主色圆角竖条、标题为加粗 text 色（疑似缺陷：文档称标题下方还有一道细线收口，_draw_bar 只画竖条未画线，证据 controls.py:865;controls.py:907） |
| P4-119 | 分组标题工厂 | controls.py:922 | 调用 section_title(parent, text, bg="card") 得到可直接 pack 的标题控件 | 单测 test_section_title_factory：返回控件类型为分组标题且标题文字一致 |
| P4-120 | 开关式小标签 | controls.py:935;controls.py:950 | 调用 toggle_chip(parent, text, active, on_change)：点击在开与关之间翻转，并把新布尔状态交给回调 | 单测 test_toggle_chip：初始 active=True，点一次后回调收到 False 且标签为非激活态，再点一次收到 True |
| P4-121 | 可纵向滚动的设置容器 | scroll_frame.py:12;scroll_frame.py:35;scroll_frame.py:37 | 把内容放进 ScrollFrame.body：内容高超过容器时出现右侧滚动条可滚到底，内容放得下时滑块铺满轨道 | 真机步骤：设置面板放 40 行控件、窗口高 600px，拖右侧滑块到底能看到最后一行；单测 test_scrollframe_scrollregion 断言滚动范围高等于内容请求高与画布高的较大值 |
| P4-122 | 滚轮只在指针位于容器内时滚动 | scroll_frame.py:45;scroll_frame.py:123;scroll_frame.py:140 | 鼠标停在滚动容器上滚轮时内容滚动，每格滚动 3 个单位（每单位 20px）；指针在别的区域滚轮不影响本容器，也不抢事件 | 单测 test_scrollframe_wheel_inside：指针在容器内 delta=120 时纵向视口首值减小；指针在容器外触发滚轮时视口不变 |
| P4-123 | 滚动单位固定 20px | scroll_frame.py:9;scroll_frame.py:32 | 画布纵向滚动步长设为 20px，滚轮与滚动条都按这个单位换算 | 单测 test_scrollframe_increment：调用纵向滚动 1 单位后视口位移为 20px 除以内容高 |
| P4-124 | 拖动滚动条滚动内容 | scroll_frame.py:38;scroll_frame.py:110 | 拖动右侧 8px 宽滑块，内容按比例滚动到对应位置 | 单测 test_scrollframe_moveto：向滚动条发 ("moveto", 0.5)，内容视口首值约为 0.5 |
| P4-125 | 内容或窗口尺寸变化时重算滚动范围 | scroll_frame.py:73;scroll_frame.py:88;scroll_frame.py:102 | 内容变高或窗口尺寸变化后重算可滚范围并同步滑块；内容全部放得下时滑块占满整条轨道 | 单测 test_scrollframe_resize：窗口拉高到内容全显示后，滚动条收到 (0.0, 1.0) |
| P4-126 | 滚动容器主题切换 | scroll_frame.py:48 | 主题切换后容器、画布、内容区底色统一改为新 card 色 | 单测 test_scrollframe_on_theme：on_theme 后三处底色都等于主题 card 色 |
| P4-127 | 细滚动条外观（宽度、滑块最小长度、两侧留白） | scrollbar.py:19;scrollbar.py:8;scrollbar.py:9 | 构造 SlimScrollbar(width=10)，滚动容器里用 8；滑块最短 24px，与轨道两侧各留 3px | 单测 test_slimscrollbar_thumb_min：内容 100 行、可视 1 行时滑块高度为 24 |
| P4-128 | 拖动滑块滚动 | scrollbar.py:41;scrollbar.py:146 | 在滑块上按住并拖动，按鼠标位移换算顶端比例并回调 ("moveto", 比例) | 单测 test_slimscrollbar_drag：按下滑块中部后向下拖 100px，回调收到比原来更大的比例 |
| P4-129 | 点击轨道跳到该位置 | scrollbar.py:135;scrollbar.py:143;scrollbar.py:144 | 点在滑块以外的轨道上，滑块中心对齐点击位置并立即滚动到该比例 | 单测 test_slimscrollbar_track_click：点在轨道 80% 处，回调比例约等于 0.8 减去半个滑块占比 |
| P4-130 | 滑块悬停提亮 | scrollbar.py:113;scrollbar.py:120;scrollbar.py:125 | 鼠标移入滚动条，滑块由 muted 色变 text 色，移出恢复 | 截图对照：悬停前后滑块颜色分别为 muted、text |
| P4-131 | 内容放得下时滑块弱化 | scrollbar.py:111;scrollbar.py:112 | 视口占比不小于 0.999 时滑块用 border 色铺满整条轨道，视觉上退到背景里 | 单测 test_slimscrollbar_full_span：set(0.0, 1.0) 后滑块取 border 色 |
| P4-132 | 轨道底色跟随父容器 | scrollbar.py:99;scrollbar.py:101 | 轨道底色取父容器实际底色，不写死终端底色 | 单测 test_slimscrollbar_track_bg：父容器底色设为 #202020 后滚动条底色同为 #202020 |
| P4-133 | 滑块位置与长度更新并夹取 | scrollbar.py:43;scrollbar.py:52 | 调用 set(first, last) 传视口首尾比例：超出 0~1 时夹取，last 不小于 first | 单测 test_slimscrollbar_set_clamp：set(-1, 2) 后内部首值为 0.0、末值为 1.0 |
| P4-134 | 先建滚动条后接拖动回调 | scrollbar.py:56;scrollbar.py:67 | 滚动条先创建、回调后接上的场景用 set_command(cb)；直接 configure(command=cb) 会报未知选项 | 单测 test_slimscrollbar_set_command：set_command 后拖动触发回调；对同一控件 configure(command=cb) 抛 TclError |
| P4-135 | 两栏可拖动分隔条 | splitter.py:12;splitter.py:24;splitter.py:56 | 建 Splitter(parent, orient="horizontal") 为左右分栏（first 在左）、"vertical" 为上下分栏（first 在上），中间 6px 分隔条，第二栏自动占满剩余空间 | 单测 test_splitter_orient：horizontal 时 first、handle、second 的 pack 方向都是 LEFT；截图对照分隔条宽 6px |
| P4-136 | 实时拖动调整第一栏尺寸 | splitter.py:211;splitter.py:220 | live=True（默认）时拖动分隔条，第一栏宽或高随鼠标位移实时变化 | 单测 test_splitter_live_drag：按下后横向移动 50px，第一栏宽增加 50 |
| P4-137 | 非实时拖动只画引导线 | splitter.py:207;splitter.py:232;splitter.py:236 | live=False 时拖动只在分栏边界显示一条 2px 引导线，松手才真正重排；拖动过程中第一栏尺寸不变 | 单测 test_splitter_guide_mode：拖动期间第一栏尺寸不变且引导线已 place；松开后第一栏尺寸变为拖动结果、引导线隐藏 |
| P4-138 | 两栏最小尺寸夹取 | splitter.py:9;splitter.py:159;splitter.py:168 | 第一栏与第二栏各不小于 48px；拖动或容器缩放超出范围时夹在 48px 到“总长减 6px 减 48px”之间 | 单测 test_splitter_clamp：向右拖 2000px 后第一栏宽等于容器宽减 6 再减 48 |
| P4-139 | 容器尺寸变化按比例重算（用户拖过后保持） | splitter.py:48;splitter.py:171;splitter.py:187 | 窗口改变大小且用户没拖过时按 ratio 重算第一栏；用户拖过之后保持用户设定尺寸，只做合法性收敛 | 单测 test_splitter_resize：ratio=0.7、容器宽 1000 时第一栏约 695；拖动后再改容器宽，第一栏宽不变 |
| P4-140 | 设置分栏比例 | splitter.py:78;splitter.py:87;splitter.py:88 | 调用 set_ratio(r) 在用户未拖动时立即套用；set_ratio(r, force=True) 强制覆盖用户拖动结果 | 单测 test_splitter_set_ratio_force：拖动后 set_ratio(0.3) 不生效，set_ratio(0.3, force=True) 后第一栏约为（总宽减 6）乘 0.3 |
| P4-141 | 收起或展开第二栏 | splitter.py:98;splitter.py:109;splitter.py:123 | 调用 set_second_visible(False) 把分隔条与第二栏一起收起、第一栏铺满整块区域；True 恢复两栏并按比例分配；重复调用同一状态不重排 | 单测 test_splitter_second_visible：收起后第一栏铺满且第二栏不可见，重复调用仍为收起且尺寸不变；展开后 second_visible() 为 True |
| P4-142 | 分隔条悬停高亮并在拖动期间保持 | splitter.py:192;splitter.py:205;splitter.py:230 | 鼠标移入分隔条变 accent 色，移出恢复 border 色；拖动期间始终保持 accent 色 | 截图对照：悬停分隔条为 accent 色；单测 test_splitter_handle_hover：模拟 <Enter> 后分隔条底色为 accent，<Leave> 后为 border |
| P4-143 | 分隔条光标方向 | splitter.py:62;splitter.py:63 | 左右分栏时光标为 sb_h_double_arrow，上下分栏为 sb_v_double_arrow | 单测 test_splitter_cursor：horizontal 下分隔条光标为 sb_h_double_arrow，vertical 下为 sb_v_double_arrow |
| P4-144 | 悬浮提示弹出 | tooltip.py:11;tooltip.py:22;tooltip.py:33 | 调用 attach(widget, text) 后鼠标移入该控件，在控件左下角下方 4px 弹出无边框置顶提示窗 | 真机步骤：鼠标悬停在挂提示的按钮上，期望按钮下方 4px 出现无边框小窗且内容为提示文字；移开后消失 |
| P4-145 | 提示文字为空时回退到控件显示文字 | tooltip.py:30 | 调用 attach(widget, "") 时鼠标移入取控件当前显示文字作为提示内容；控件无可显示文字时不弹窗 | 单测 test_tooltip_fallback_text：标签文字为 "清空" 时 attach(label, "") 悬停后提示窗文本为 "清空"（疑似缺陷：控件没有 text 选项时取控件文字抛 TclError，提示窗不弹出，证据 tooltip.py:30） |
| P4-146 | 鼠标移出销毁提示窗 | tooltip.py:46;tooltip.py:54 | 鼠标离开控件即销毁提示窗，不留常驻悬浮窗 | 单测 test_tooltip_hide：触发 <Leave> 后提示窗对象已销毁（winfo_exists 返回 0） |
| P4-147 | 提示窗字号与配色 | tooltip.py:36;tooltip.py:38;tooltip.py:39 | 提示文字用最小字号、elevated 底色、text 前景色，四周留小间距；窗口随文字自动定尺寸 | 截图对照：提示窗为 elevated 底色、小号字、四周留白均匀 |
| P4-148 | 圆角矩形抗锯齿绘制（有 Pillow 时） | roundrect.py:43;roundrect.py:92;roundrect.py:266 | 调用 draw(canvas, x0, y0, x1, y1, radius, fill, outline, outline_width)：装了 Pillow 时以 4 倍超采样渲染再缩回目标尺寸，弧线平滑 | 单测 test_roundrect_available 断言有 Pillow 环境返回 True；截图对照：radius=RADIUS_MD 的按钮放大到 200% 弧线连续无阶梯 |
| P4-149 | 无 Pillow 时退回多边形描点 | roundrect.py:286;roundrect.py:144;roundrect.py:173 | 缺 Pillow 时改用每角 8 段折线近似圆角，弧线可见阶梯；其余绘制行为不变 | 单测 test_roundrect_fallback：把可用标志置 False 后 draw 返回多边形图元；截图对照：同尺寸圆角呈折线 |
| P4-150 | 大矩形改用矩形加四角小图绘制 | roundrect.py:34;roundrect.py:297;roundrect.py:238 | 面积大于 24000 且 2 倍圆角小于短边时，改为两个矩形加四张圆角小图加四条描边线拼出圆角矩形，视觉与整图渲染一致 | 单测 test_roundrect_plate_split：draw 一个 400x300 卡片返回图元列表且长度大于 1；截图对照：与整图渲染看不出差异 |
| P4-151 | 圆角半径与描边宽度约束 | roundrect.py:84;roundrect.py:87;roundrect.py:250 | 半径超过短边一半时按一半处理；描边画在盒子内侧（整体内缩半个线宽），控件外沿不溢出画布 | 单测 test_roundrect_radius_clamp：半径传 500 画 40x30 不抛异常且图元不超出画布边界 |
| P4-152 | 尺寸非法时不绘制 | roundrect.py:284 | 宽或高小于等于 0 时 draw 不产生任何图元并返回 None | 单测 test_roundrect_invalid_size：起止横坐标相同时返回 None 且画布图元数为 0 |
