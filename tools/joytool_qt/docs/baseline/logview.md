# JOYTOOL 第一代 logview.py 与 widgets 自绘控件库 功能基线碎片（logview.py 1-832；controls.py 1-957；scroll_frame.py 1-153；scrollbar.py 1-161；splitter.py 1-272；tooltip.py 1-59；roundrect.py 1-324）

| 编号 | 功能点 | Python 出处 | 操作路径/输入 | 验收方式 |
| --- | --- | --- | --- | --- |
| LOG-001 | 追加一行日志：先入缓冲，由 30ms 节拍批量上屏，单拍最多 4000 行 | logview.py:111;logview.py:441;logview.py:30;logview.py:31 | 串口或工具内部产生一行后调用 append(等级字母, 行文本)，等级取 V/D/I/W/E/RAW/MON；调用后不立即上屏，等下一拍（30ms）统一插入，一次最多消化 4000 行，剩余留到下一拍 | 单测 test_logview_append_tick_batches：连续 append 5000 行后调用一次 _tick，visible_count==4000；再 _tick 一次后 visible_count==5000 |
| LOG-002 | 批量追加多行日志 | logview.py:123 | 调用 append_many([(等级, 行), ...])，整批进入同一缓冲，与 append 共用 30ms 节拍与单拍上限 | 单测 test_logview_append_many：append_many 传入 3 行，等 40ms 后 total==3 且 visible_count==3 |
| LOG-003 | 清空日志列表 | logview.py:134 | 调用 clear()：日志总数归零、视口回顶部、搜索命中与选中区间一并清空 | 单测 test_logview_clear：append 10 行并选中 2 行、set_search("a") 后 clear()，total==0、visible_count==0、selected_text()==""、match_count==0、at_bottom==True |
| LOG-004 | 按日志等级过滤显示（MON 行始终显示） | logview.py:148;logview.py:485;logview.py:508 | 调用 set_level_filter({等级集合})，传 None 表示全显；MON 是工具自身提示，不参与等级过滤、永远可见 | 单测 test_logview_level_filter：追加 D/I/W 各 1 行加 1 行 MON，set_level_filter({"W"}) 后 visible_count==2，且两行分别为 W 与 MON |
| LOG-005 | 搜索词高亮（只标记命中，不过滤行） | logview.py:151;logview.py:524;logview.py:497 | 调用 set_search("term")（默认 filter_mode=False）：所有可见行保留，命中行计入 match_count；匹配时把行文本与搜索词都转小写（输入大小写不敏感） | 单测 test_logview_search_highlight：3 行中 1 行含 "abc"，set_search("ABC") 后 visible_count==3 且 match_count==1（待确认：缺注释或提交说明交代 MON 行是否应参与搜索命中统计，原实现 MON 行可见但不计入 match_count，证据 logview.py:485） |
| LOG-006 | 搜索过滤模式：只显示命中行 | logview.py:151;logview.py:492 | 调用 set_search(term, True)：不含该词的行从视口隐藏，MON 行仍然显示；term 为空串时等价不过滤 | 单测 test_logview_search_filter：3 行中 1 行含 "err"，set_search("err", True) 后 visible_count==1；再 set_search("", True) 后 visible_count==3 |
| LOG-007 | 过滤或搜索条件变化后重建可见集合 | logview.py:154;logview.py:161;logview.py:169 | 条件变化时重建可见行：原先在底部且自动跟随开启的，重建后仍贴底；否则重建后视口回到顶部，选中区间清空 | 单测 test_logview_filter_keeps_bottom：滚到底后 set_level_filter({"I"})，at_bottom 仍为 True；滚到中间后改条件，视口回到顶部且 selected_text()=="" |
| LOG-008 | 搜索跳到下一处/上一处（环绕，命中行居中） | logview.py:174 | 调用 search_next(1) 前进、search_next(-1) 后退；命中序号对总数取模环绕，跳转后目标上方保留 n_vis//2 行；无命中时返回 None 且不滚动 | 单测 test_logview_search_next_wrap：3 处命中时连续 search_next(1) 4 次，match_pos 回到 1；无命中时 search_next(1) 返回 None 且顶行不变 |
| LOG-009 | 命中计数与当前位置查询 | logview.py:190;logview.py:194 | 读 match_count 得命中总数；读 match_pos 得 1 起的位置，未发生跳转前为 0 | 单测 test_logview_match_pos：set_search("err") 后 match_count==2 且 match_pos==0，search_next(1) 后 match_pos==1 |
| LOG-010 | 自动跟随（新日志贴底）开关 | logview.py:198 | 调用 set_autoscroll(True) 立即跳到底部并持续跟随；set_autoscroll(False) 后视口停在原处不再跟随 | 单测 test_logview_autoscroll_toggle：关闭后 append 100 行，顶行不变；重新打开后 at_bottom==True |
| LOG-011 | 日志视图主题配色切换 | logview.py:203 | 调用 set_colors(level_colors, mon_color, bg, fg, select_bg, hl_bg)；只更新传入项，None 保持原值，下一次重绘生效 | 单测 test_logview_set_colors：只传 bg="#123456" 后 canvas 的 bg 为 #123456，未传的 fg 保持旧值；再传 fg 后文字色变化 |
| LOG-012 | 日志总数与可见行数统计 | logview.py:221;logview.py:225 | 读 total 得全部行数（含被过滤隐藏的行）；读 visible_count 得当前参与绘制的行数 | 单测 test_logview_counts：10 行全可见时 total==10、visible_count==10；等级过滤后 total 不变、visible_count 变小 |
| LOG-013 | 判断当前是否停在底部 | logview.py:229 | 读 at_bottom；无可见行时视为在底部 | 单测 test_logview_at_bottom：空视图 at_bottom==True；跳到顶部后 at_bottom==False；回到底部后为 True |
| LOG-014 | 跳到底部 | logview.py:236 | 调用 jump_to_bottom()，视口定位到最新一行并保证末行完整可见 | 单测 test_logview_jump_bottom：滚到顶部后 jump_to_bottom()，at_bottom==True |
| LOG-015 | 跳到顶部 | logview.py:241 | 调用 jump_to_top()，视口定位到第一行第一段 | 单测 test_logview_jump_top：滚到底后 jump_to_top()，顶行索引为 0 且段索引为 0 |
| LOG-016 | 按比例滚动（滚动条拖动） | logview.py:247 | 调用 scroll_to_fraction(frac)，取值 0~1；frac<=0 跳顶、frac>=1 跳底，其余按可见行数与折行段数换算，再夹取到合法范围 | 单测 test_logview_scroll_fraction：100 行时 scroll_to_fraction(0.5) 后顶行索引在 50 附近，0 与 1 的行为分别等于跳顶、跳底 |
| LOG-017 | 接入外部滚动条并双向同步 | logview.py:265;logview.py:664;logview.py:680 | 调用 attach_scrollbar(vsb)：vsb 有 set_command 时用它挂回调（自绘细滚动条没有 -command 选项），否则 configure(command=)；用户拖动时回调收到 ("moveto", 0~1) 或 ("scroll", 行数, units/pages)；每次重绘后把视口首尾比例推给滚动条 | 单测 test_logview_attach_scrollbar：挂假滚动条后重绘，其 set 收到 0<=first<last<=1；对 vsb 发 ("moveto", 0.5) 后位置与 scroll_to_fraction(0.5) 一致；对 tk.Scrollbar 挂接不抛 unknown option |
| LOG-018 | 鼠标滚轮滚动日志（每格 3 行） | logview.py:89;logview.py:699 | 鼠标停在日志区滚动滚轮：正 delta（向上）滚 3 行，负 delta 向下滚 3 行 | 单测 test_logview_wheel：构造 delta=120 的滚轮事件一次，未到顶时顶行减少 3 |
| LOG-019 | X11 滚轮按键 4/5 滚动 | logview.py:90;logview.py:91 | Linux 下滚轮产生 Button-4（上）与 Button-5（下），各滚动 3 行 | 单测 test_logview_button45：触发 <Button-5> 一次，未到底时顶行增加 3 |
| LOG-020 | PageUp 上翻一屏 | logview.py:103 | 焦点在日志区时按 PageUp，上翻行数等于当前可视行数（至少 1 行） | 单测 test_logview_pageup：画布高 186px、行高 18px（可视 10 行）时按一次 PageUp，顶行减少 10 |
| LOG-021 | PageDown 下翻一屏 | logview.py:104 | 焦点在日志区时按 PageDown，下翻行数等于当前可视行数（至少 1 行） | 单测 test_logview_pagedown：画布高 186px、行高 18px 时按一次 PageDown，顶行增加 10 |
| LOG-022 | Home 键跳到顶部 | logview.py:105 | 焦点在日志区时按 Home | 单测 test_logview_home_key：滚到底后按 Home，at_bottom==False 且顶行为第一行 |
| LOG-023 | End 键跳到底部 | logview.py:106 | 焦点在日志区时按 End | 单测 test_logview_end_key：滚到顶后按 End，at_bottom==True |
| LOG-024 | 单击定位并开始选择 | logview.py:92;logview.py:723 | 左键单击日志任意位置：光标吸附到最近字符边界，起点与终点同为该点，同时把键盘焦点交给日志区 | 单测 test_logview_press_selection：点击第 2 行第 5 字符处后选中起点终点都是 (1,5)，selected_text()=="" |
| LOG-025 | 双击选中单词（字母/数字/下划线） | logview.py:93;logview.py:733 | 双击单词内部选中整个连续 [A-Za-z0-9_]；双击非单词字符只选中该 1 个字符；双击空行不改变选区 | 单测 test_logview_double_click_word：双击 "abc def" 的 d 处后 selected_text()=="def"；双击 "," 处后 selected_text()=="," |
| LOG-026 | 拖动选择，拖出视口自动延伸到首/尾 | logview.py:94;logview.py:758 | 按下后按住拖动：鼠标高于顶部内边距时选区延伸到视口首行行首，鼠标低于底部内边距时延伸到末行行尾 | 单测 test_logview_drag_beyond_top：从第 5 行按下拖到 y 小于顶部内边距，选区终点为 (0,0)；向下拖出同理到末行行尾 |
| LOG-027 | 松开鼠标结束拖动 | logview.py:95;logview.py:776 | 松开左键后选区固定，之后移动鼠标不再改变选区 | 单测 test_logview_release_ends_drag：release 后再发 <B1-Motion>，选区与 selected_text() 都不变 |
| LOG-028 | Ctrl+C 复制选中文本到剪贴板 | logview.py:96;logview.py:827 | 有选区时按 Ctrl+C 把选中文本写入系统剪贴板；无选区或选区为空时不写剪贴板 | 单测 test_logview_copy：选中 "abc" 后 Ctrl+C，剪贴板为 "abc"；清空选区后先把剪贴板置 "x" 再按 Ctrl+C，剪贴板仍为 "x" |
| LOG-029 | Ctrl+A 全选当前可见行 | logview.py:97;logview.py:779 | 按 Ctrl+A 选中当前所有可见行（受等级/搜索过滤影响，被隐藏的行不选） | 单测 test_logview_select_all：过滤后可见 2 行时按 Ctrl+A，selected_text() 等于这 2 行按换行拼接 |
| LOG-030 | 取选中文本（多行按换行拼接） | logview.py:788 | 调用 selected_text()：无选区或单点选区返回空串；跨逻辑行时按行用换行符拼接，不受屏幕折行影响 | 单测 test_logview_selected_text_multiline：选择第 1 行第 2 字符到第 3 行第 1 字符，结果为三段按换行拼接 |
| LOG-031 | 数字键 1~9 设置/取消颜色高亮 | logview.py:98;logview.py:99;logview.py:807 | 选中一段文本后按 1~9（含小键盘）：把该文本加入对应颜色槽；再按同一数字且选中内容相同则取消该槽；无选中文本时按数字清除该槽 | 单测 test_logview_highlight_slot：选中 "ERR" 按 1 后 highlight_terms[1]=="ERR"，再按 1 后槽 1 消失；无选区按 2 后槽 2 不存在 |
| LOG-032 | 数字键 0 清除全部高亮 | logview.py:101;logview.py:102;logview.py:821 | 按 0（含小键盘）清空 1~9 全部高亮槽 | 单测 test_logview_clear_highlights_key：设置 3 个槽后按 0，highlight_terms 变为空表 |
| LOG-033 | 高亮词表查询 | logview.py:803 | 读 highlight_terms 得到“槽号到词”的副本，外部改副本不影响内部状态 | 单测 test_logview_highlight_terms_copy：取到字典后删除一个键，内部槽位数量不变 |
| LOG-034 | 九个高亮槽的默认颜色与高亮文字色 | logview.py:36;logview.py:45;logview.py:652 | 未传 highlight_colors 时槽 1~9 依次为 #ffd54f、#4dd0e1、#81c784、#ffb74d、#f48fb1、#b39ddb、#e57373、#dce775、#64b5f6；高亮区文字统一用 #000000 | 单测 test_logview_highlight_default_colors 断言九色表；截图对照：命中槽 1 的一段底色为 #ffd54f、文字为 #000000 |
| LOG-035 | 跨行高亮（选区含换行时逐行着色） | logview.py:559 | 选中含换行的多行文本后按数字键：首行取选区尾部、中间整行、末行取选区头部都着色；再按同一数字取消 | 单测 test_logview_multiline_highlight：选中 "aa\nbb" 后按 1，两行对应区间均着色且 highlight_terms[1]=="aa\nbb" |
| LOG-036 | 窗口尺寸变化后重排折行并保持位置 | logview.py:88;logview.py:393;logview.py:401 | 拖动窗口改变日志区宽高：变化经 40ms 防抖后统一处理；在底部时保持贴底，否则按原顶部字符偏移重新定位 | 单测 test_logview_resize_keeps_bottom：贴底状态把画布宽由 400 改 200 并触发 Configure，等 40ms 后 at_bottom 仍为 True；非贴底时顶行索引不变 |
| LOG-037 | 长行按视口宽度折行、制表符展开 | logview.py:306;logview.py:557 | 单行超过行宽时按字符宽度折成多段显示；行内制表符按 4 个空格宽度显示；行内换行拆成独立显示段，但逻辑行仍算一条（选择与复制不受折行影响） | 单测 test_logview_wrap_and_tab：行宽 80px 时输入 200 个字符，该行返回段数大于 1；含制表符的行显示文本中制表符被替换为 4 个空格 |
| LOG-038 | 行高与最小可视行数 | logview.py:32;logview.py:56;logview.py:415 | 行高取 18px 与字体行距的较大值；可视行数等于可用高度除以行高，不足 1 行按 1 行处理 | 单测 test_logview_row_height：字体行距为 20px 时行高为 20；画布高 10px 时可视行数为 1 |
| LOG-039 | 按等级着色（MON 用等宽色，未定义等级用前景色） | logview.py:648;logview.py:649 | 渲染时 MON 行用 mon_color（默认 #c4a6ff）；V/D/I/W/E 用 level_colors 对应色；等级色表里没有的用 fg（默认 #e7ecf5） | 截图对照：MON 行文字为 #c4a6ff；单测 test_logview_level_color 断言三个分支取色 |
| LOG-040 | 当前搜索命中行整行底色 | logview.py:618;logview.py:628 | 用 search_next 跳转后，命中的那一行整行铺 hl_bg（默认 #3a3a1f）底色 | 截图对照：搜索 "err" 后跳转，目标行整行底色为 #3a3a1f，其他行无底色 |
| LOG-041 | 选中区间底色 | logview.py:599;logview.py:641 | 拖选、双击或 Ctrl+A 形成选区后，选中字符区间铺 select_bg（默认 #253147） | 截图对照：Ctrl+A 后正文区域底色为 #253147；单测 test_logview_selection_span 断言区间裁切 |
| LOG-042 | 高亮区文字反色重绘 | logview.py:652 | 命中高亮槽的字符在彩色底之上再用 highlight_fg（默认 #000000）重绘文字，保证对比度 | 截图对照：槽 1 命中处文字为 #000000、底色 #ffd54f |
| LOG-043 | 滚动条位置按比例同步 | logview.py:664;logview.py:676 | 每次重绘后按首行/末行位置（含折行段比例）算出 first/last 推给滚动条，末值上限 1.0 | 单测 test_logview_scrollbar_ratio：100 行、可视 10 行、停在顶部时假滚动条收到 first==0 且 last 约 0.1（误差 0.01 内） |
| LOG-044 | 空视图时滚动条占满 | logview.py:669 | 无可见行时把滚动条设为 (0.0, 1.0)，滑块铺满轨道 | 单测 test_logview_empty_scrollbar：clear() 后假滚动条收到 (0.0, 1.0) |
| LOG-045 | 自动跟随时新日志贴底 | logview.py:476;logview.py:499 | 自动跟随开启时每拍消化新行后把视口移到最新行；关闭时消化新行不改动视口 | 单测 test_logview_follow_new_lines：先滚到中间再 append 20 行，顶行不变；打开自动跟随后 append 1 行，at_bottom==True |
| LOG-046 | 圆角扁平按钮四种外观风格 | controls.py:29;controls.py:100 | 构造 FlatButton(kind=...)，kind 取 primary/ghost/subtle/danger，默认 ghost；每种风格分别定义常规、悬停、按下的底色、文字色与描边 | 截图对照：四个按钮依次用四种 kind，常规态底色为 accent、elevated、父容器底色、danger_soft；悬停态切到 accent_hover、border、elevated、danger |
| LOG-047 | 按钮悬停与离开的高亮切换 | controls.py:131;controls.py:132;controls.py:222;controls.py:234 | 鼠标移入按钮变悬停色，移出恢复常规色；禁用态不响应悬停 | 单测 test_button_hover_states：触发 <Enter> 后内部视觉状态为 hover，触发 <Leave> 后为 normal |
| LOG-048 | 按钮按下与抬起触发回调 | controls.py:133;controls.py:134;controls.py:246;controls.py:258 | 左键按下变按下色，抬起恢复悬停色并执行构造时传入的 command；禁用态按下、抬起都不执行回调 | 单测 test_button_click_command：注册计数回调，<Button-1> 加 <ButtonRelease-1> 后计数加 1；set_enabled(False) 后同样操作计数不变 |
| LOG-049 | 按钮可用键盘操作 | controls.py:122;controls.py:124;controls.py:135;controls.py:136;controls.py:138 | 按钮 takefocus=1 可被 Tab 聚焦，聚焦后按空格或回车等同点击一次 | 单测 test_button_keyboard：focus_set 后分别触发 <Key-space> 与 <Return>，回调各执行一次 |
| LOG-050 | 按钮禁用外观 | controls.py:164;controls.py:196;controls.py:197 | 调用 set_enabled(False)：无底色、文字用 faint 色、鼠标指针改为箭头；重新启用恢复原风格 | 截图对照：禁用按钮无填充、文字为 faint 色；单测 test_button_disabled_roles 断言取色返回父容器底色、faint、无描边、arrow 指针 |
| LOG-051 | 更新按钮文字并按新文字重算宽度 | controls.py:176 | 调用 set_text("新文字")，画布宽高按新文字测量宽加两侧内边距重算 | 单测 test_button_set_text_width：set_text 后画布宽等于字体测量宽加 2 倍水平内边距 |
| LOG-052 | 按钮最小高度与默认内边距 | controls.py:20;controls.py:100;controls.py:101;controls.py:157 | 高度取 max(27px, 字体行距加 2 倍垂直内边距)；默认水平内边距 11px、垂直 5px；文字默认居中，anchor="w" 时左对齐 | 单测 test_button_min_height：小字号下画布高为 27；padx=0 时宽度等于文字测量宽 |
| LOG-053 | 按钮主题切换后重新取色 | controls.py:160 | 主题切换后调用 on_theme()，按当前视觉状态（常规/悬停/按下）重新取色重绘 | 单测 test_button_on_theme：切换主题后 on_theme()，画布文字与底色图元按新主题色重画 |
| LOG-054 | 可点击小标签 Chip 的点击转发 | controls.py:274;controls.py:301;controls.py:375 | 点击 Chip 时执行外部通过构造参数 command 或 set_command 挂上的回调；Chip 自己不切换状态，由所属分组决定 | 单测 test_chip_click_forwards：注册回调后触发 <Button-1>，回调执行一次且 is_active() 不变 |
| LOG-055 | Chip 键盘激活 | controls.py:304;controls.py:305;controls.py:307 | Chip takefocus=1，聚焦后空格或回车等同点击一次 | 单测 test_chip_keyboard：focus_set 后触发 <Return>，回调执行一次（待确认：缺界面规格说明键盘焦点是否需要可见焦点环，原实现只把焦点交给控件不绘制焦点提示，证据 controls.py:295） |
| LOG-056 | Chip 悬停提亮 | controls.py:302;controls.py:303;controls.py:386;controls.py:397 | 鼠标移入未激活的 Chip：文字变 text 色、底色 elevated、加 border 描边；移出恢复 | 截图对照：悬停 Chip 与常规 Chip 底色明显不同；单测 test_chip_hover_flag 断言悬停标志与取色 |
| LOG-057 | Chip 激活态配色 | controls.py:327;controls.py:354;controls.py:357 | set_active(True) 后底色为 accent_soft；构造时给了等级码则文字用该等级色，否则用 accent_text | 单测 test_chip_active_style：level="W" 的 Chip set_active(True) 后文字色等于该等级色；无等级的等于 accent_text |
| LOG-058 | Chip 最小高度与内边距 | controls.py:21;controls.py:291;controls.py:292 | 高度取 max(24px, 字体行距加 6px)，左右各 9px 内边距 | 单测 test_chip_min_height：小字号下画布高为 24 |
| LOG-059 | 标签组多选：再点一次取消 | controls.py:409;controls.py:412;controls.py:491 | ChipGroup(multiple=True) 时点已选标签取消选中，点未选标签加入选中集合 | 单测 test_chipgroup_multi：初始选中 {"I"}，点 "I" 后 selected() 为空集，点 "W" 后为 {"W"} |
| LOG-060 | 标签组单选：点另一个切换，点已选中的不变 | controls.py:493;controls.py:494 | multiple=False 时点未选标签会先清空其他选中再选中它；点已选中的标签保持原样 | 单测 test_chipgroup_single：初始 {"A"}，点 "B" 后为 {"B"}，再点 "B" 仍为 {"B"} |
| LOG-061 | 标签组选中变化回调 | controls.py:479;controls.py:497 | 每次点击导致选中集合变化后调用 on_change(当前选中集合) | 单测 test_chipgroup_on_change：点一次标签，回调收到只含该键的集合 |
| LOG-062 | 标签组初始选中不触发回调 | controls.py:438;controls.py:467 | 构造时传 active 集合只设置显示状态，不调用 on_change | 单测 test_chipgroup_init_no_notify：构造时传 active=("I",)，回调计数为 0 且该标签为激活态 |
| LOG-063 | 标签组底板颜色可更换 | controls.py:444 | 调用 set_background(语义色名) 让分组底色跟随卡片或输入区背景 | 单测 test_chipgroup_set_background：set_background("card") 后分组底色等于主题 card 色 |
| LOG-064 | 标签组暴露控件映射供外部挂提示 | controls.py:459 | 调用 chips() 得到“键到 Chip”的副本，可逐个挂悬浮提示；改副本不影响分组状态 | 单测 test_chipgroup_chips_copy：取到字典后删一个键，分组 selected() 仍正常返回 |
| LOG-065 | 状态标签五种状态色 | controls.py:57;controls.py:62;controls.py:561 | StatusPill(text, state=...) 的 state 取 idle/ok/warn/danger/info，圆点分别用 faint/ok/warn/danger/info 色，直径 8px，文字用 muted 色 | 截图对照：五个状态标签圆点颜色依次为 faint、ok、warn、danger、info；单测 test_statuspill_state_color 断言状态到色名映射 |
| LOG-066 | 更新状态标签文字与状态 | controls.py:538 | 调用 set("已连接", "ok")，文字与圆点颜色同时更新，画布宽高按新文字重算 | 单测 test_statuspill_set：set 后宽度变化且内部状态为 ok |
| LOG-067 | 卡片容器的圆角底、顶部高光与底部落影 | controls.py:568;controls.py:621;controls.py:626;controls.py:630 | 建 Card(bg="card", border="border_soft", radius=RADIUS_LG)：底板画圆角矩形加描边，宽大于 2 倍圆角加 8 且高大于 24 时再画顶部亮线与底部深线 | 截图对照：卡片上沿一道亮线、下沿一道深线；单测 test_card_plate_conditions：宽 100、高 20 时不存在高光与落影图元 |
| LOG-068 | 卡片尺寸变化或主题切换后重绘底板 | controls.py:599;controls.py:603 | 卡片尺寸变化（Configure）或调用 on_theme() 后按新尺寸与新配色重画底板 | 单测 test_card_redraw_on_resize：改变尺寸后底板图元覆盖新宽高；切主题后底色为新主题色 |
| LOG-069 | 1 像素分隔线 | controls.py:634;controls.py:643 | 调用 separator(parent, orient="horizontal"/"vertical") 得到已上色（border_soft）的 1px 横线或竖线 | 单测 test_separator：horizontal 时高度为 1，vertical 时宽度为 1 |
| LOG-070 | 圆角输入框的聚焦描边 | controls.py:651;controls.py:685;controls.py:686;controls.py:827;controls.py:838 | 点击输入框或用 Tab 进入时描边换 accent 色形成焦点环，失焦恢复 border 色 | 截图对照：聚焦输入框描边为主色、失焦为常规描边；单测 test_roundentry_focus_border 断言两态取色 |
| LOG-071 | 输入框内边距与按字符数定宽 | controls.py:18;controls.py:19;controls.py:659;controls.py:682 | 文字与边框左右各留 8px、上下各 4px；width=12 表示按 12 个字符宽度换算请求宽度 | 单测 test_roundentry_padding：画布请求宽等于内部输入框请求宽加 16，请求高加 8 |
| LOG-072 | 输入框对外接口转发 | controls.py:691;controls.py:718;controls.py:730 | 对 RoundEntry 调 configure/config/bind/get/icursor 等：外观相关选项转给内部输入框，其余转给外层 Frame，未定义属性也转发给内部输入框 | 单测 test_roundentry_forward：get() 返回内部输入框内容；bind("<Return>", cb) 后内部输入框回车触发 cb；set bg 后内部输入框底色改变 |
| LOG-073 | 输入框只读态底色与选中配色 | controls.py:704;controls.py:764;controls.py:765 | 传 state="readonly" 时底色用 elevated（不是系统白底）；选中文字用 accent 底配 accent_fg 字 | 截图对照：只读输入框底色与卡片同为深色、无白块；单测 test_roundentry_readonly_bg 断言只读底色为 elevated |
| LOG-074 | 输入框随容器拉伸填满 | controls.py:768;controls.py:814;controls.py:822 | 外层尺寸变化时把内部输入框按新尺寸减去内边距拉伸，并重画圆角底 | 单测 test_roundentry_resize_fill：画布宽 200 时内部输入框宽为 184 |
| LOG-075 | 统一样式输入框工厂 | controls.py:850 | 调用 entry(parent, textvariable=..., width=...) 直接得到用法与普通输入框一致的圆角输入框 | 单测 test_entry_factory：返回值支持 get/insert 与 StringVar 双向联动 |
| LOG-076 | 分组标题：左侧主色竖条加标题文字 | controls.py:864;controls.py:888;controls.py:919 | 建 SectionTitle(parent, text, bg=...) 或走工厂 section_title()：左侧 3px 宽主色圆角竖条（高度随标题文字高度减 4），右侧加粗标题 | 截图对照：标题左侧有 3px 主色圆角竖条、标题为加粗 text 色（疑似缺陷：文档称标题下方还有一道细线收口，_draw_bar 只画竖条未画线，证据 controls.py:865;controls.py:907） |
| LOG-077 | 分组标题工厂 | controls.py:922 | 调用 section_title(parent, text, bg="card") 得到可直接 pack 的标题控件 | 单测 test_section_title_factory：返回控件类型为分组标题且标题文字一致 |
| LOG-078 | 开关式小标签 | controls.py:935;controls.py:950 | 调用 toggle_chip(parent, text, active, on_change)：点击在开与关之间翻转，并把新布尔状态交给回调 | 单测 test_toggle_chip：初始 active=True，点一次后回调收到 False 且标签为非激活态，再点一次收到 True |
| LOG-079 | 可纵向滚动的设置容器 | scroll_frame.py:12;scroll_frame.py:35;scroll_frame.py:37 | 把内容放进 ScrollFrame.body：内容高超过容器时出现右侧滚动条可滚到底，内容放得下时滑块铺满轨道 | 真机步骤：设置面板放 40 行控件、窗口高 600px，拖右侧滑块到底能看到最后一行；单测 test_scrollframe_scrollregion 断言滚动范围高等于内容请求高与画布高的较大值 |
| LOG-080 | 滚轮只在指针位于容器内时滚动 | scroll_frame.py:45;scroll_frame.py:123;scroll_frame.py:140 | 鼠标停在滚动容器上滚轮时内容滚动，每格滚动 3 个单位（每单位 20px）；指针在别的区域滚轮不影响本容器，也不抢事件 | 单测 test_scrollframe_wheel_inside：指针在容器内 delta=120 时纵向视口首值减小；指针在容器外触发滚轮时视口不变 |
| LOG-081 | 滚动单位固定 20px | scroll_frame.py:9;scroll_frame.py:32 | 画布纵向滚动步长设为 20px，滚轮与滚动条都按这个单位换算 | 单测 test_scrollframe_increment：调用纵向滚动 1 单位后视口位移为 20px 除以内容高 |
| LOG-082 | 拖动滚动条滚动内容 | scroll_frame.py:38;scroll_frame.py:110 | 拖动右侧 8px 宽滑块，内容按比例滚动到对应位置 | 单测 test_scrollframe_moveto：向滚动条发 ("moveto", 0.5)，内容视口首值约为 0.5 |
| LOG-083 | 内容或窗口尺寸变化时重算滚动范围 | scroll_frame.py:73;scroll_frame.py:88;scroll_frame.py:102 | 内容变高或窗口尺寸变化后重算可滚范围并同步滑块；内容全部放得下时滑块占满整条轨道 | 单测 test_scrollframe_resize：窗口拉高到内容全显示后，滚动条收到 (0.0, 1.0) |
| LOG-084 | 滚动容器主题切换 | scroll_frame.py:48 | 主题切换后容器、画布、内容区底色统一改为新 card 色 | 单测 test_scrollframe_on_theme：on_theme 后三处底色都等于主题 card 色 |
| LOG-085 | 细滚动条外观（宽度、滑块最小长度、两侧留白） | scrollbar.py:19;scrollbar.py:8;scrollbar.py:9 | 构造 SlimScrollbar(width=10)，滚动容器里用 8；滑块最短 24px，与轨道两侧各留 3px | 单测 test_slimscrollbar_thumb_min：内容 100 行、可视 1 行时滑块高度为 24 |
| LOG-086 | 拖动滑块滚动 | scrollbar.py:41;scrollbar.py:146 | 在滑块上按住并拖动，按鼠标位移换算顶端比例并回调 ("moveto", 比例) | 单测 test_slimscrollbar_drag：按下滑块中部后向下拖 100px，回调收到比原来更大的比例 |
| LOG-087 | 点击轨道跳到该位置 | scrollbar.py:135;scrollbar.py:143;scrollbar.py:144 | 点在滑块以外的轨道上，滑块中心对齐点击位置并立即滚动到该比例 | 单测 test_slimscrollbar_track_click：点在轨道 80% 处，回调比例约等于 0.8 减去半个滑块占比 |
| LOG-088 | 滑块悬停提亮 | scrollbar.py:113;scrollbar.py:120;scrollbar.py:125 | 鼠标移入滚动条，滑块由 muted 色变 text 色，移出恢复 | 截图对照：悬停前后滑块颜色分别为 muted、text |
| LOG-089 | 内容放得下时滑块弱化 | scrollbar.py:111;scrollbar.py:112 | 视口占比不小于 0.999 时滑块用 border 色铺满整条轨道，视觉上退到背景里 | 单测 test_slimscrollbar_full_span：set(0.0, 1.0) 后滑块取 border 色 |
| LOG-090 | 轨道底色跟随父容器 | scrollbar.py:99;scrollbar.py:101 | 轨道底色取父容器实际底色，不写死终端底色 | 单测 test_slimscrollbar_track_bg：父容器底色设为 #202020 后滚动条底色同为 #202020 |
| LOG-091 | 滑块位置与长度更新并夹取 | scrollbar.py:43;scrollbar.py:52 | 调用 set(first, last) 传视口首尾比例：超出 0~1 时夹取，last 不小于 first | 单测 test_slimscrollbar_set_clamp：set(-1, 2) 后内部首值为 0.0、末值为 1.0 |
| LOG-092 | 先建滚动条后接拖动回调 | scrollbar.py:56;scrollbar.py:67 | 滚动条先创建、回调后接上的场景用 set_command(cb)；直接 configure(command=cb) 会报未知选项 | 单测 test_slimscrollbar_set_command：set_command 后拖动触发回调；对同一控件 configure(command=cb) 抛 TclError |
| LOG-093 | 两栏可拖动分隔条 | splitter.py:12;splitter.py:24;splitter.py:56 | 建 Splitter(parent, orient="horizontal") 为左右分栏（first 在左）、"vertical" 为上下分栏（first 在上），中间 6px 分隔条，第二栏自动占满剩余空间 | 单测 test_splitter_orient：horizontal 时 first、handle、second 的 pack 方向都是 LEFT；截图对照分隔条宽 6px |
| LOG-094 | 实时拖动调整第一栏尺寸 | splitter.py:211;splitter.py:220 | live=True（默认）时拖动分隔条，第一栏宽或高随鼠标位移实时变化 | 单测 test_splitter_live_drag：按下后横向移动 50px，第一栏宽增加 50 |
| LOG-095 | 非实时拖动只画引导线 | splitter.py:207;splitter.py:232;splitter.py:236 | live=False 时拖动只在分栏边界显示一条 2px 引导线，松手才真正重排；拖动过程中第一栏尺寸不变 | 单测 test_splitter_guide_mode：拖动期间第一栏尺寸不变且引导线已 place；松开后第一栏尺寸变为拖动结果、引导线隐藏 |
| LOG-096 | 两栏最小尺寸夹取 | splitter.py:9;splitter.py:159;splitter.py:168 | 第一栏与第二栏各不小于 48px；拖动或容器缩放超出范围时夹在 48px 到“总长减 6px 减 48px”之间 | 单测 test_splitter_clamp：向右拖 2000px 后第一栏宽等于容器宽减 6 再减 48 |
| LOG-097 | 容器尺寸变化按比例重算（用户拖过后保持） | splitter.py:48;splitter.py:171;splitter.py:187 | 窗口改变大小且用户没拖过时按 ratio 重算第一栏；用户拖过之后保持用户设定尺寸，只做合法性收敛 | 单测 test_splitter_resize：ratio=0.7、容器宽 1000 时第一栏约 695；拖动后再改容器宽，第一栏宽不变 |
| LOG-098 | 设置分栏比例 | splitter.py:78;splitter.py:87;splitter.py:88 | 调用 set_ratio(r) 在用户未拖动时立即套用；set_ratio(r, force=True) 强制覆盖用户拖动结果 | 单测 test_splitter_set_ratio_force：拖动后 set_ratio(0.3) 不生效，set_ratio(0.3, force=True) 后第一栏约为（总宽减 6）乘 0.3 |
| LOG-099 | 收起或展开第二栏 | splitter.py:98;splitter.py:109;splitter.py:123 | 调用 set_second_visible(False) 把分隔条与第二栏一起收起、第一栏铺满整块区域；True 恢复两栏并按比例分配；重复调用同一状态不重排 | 单测 test_splitter_second_visible：收起后第一栏铺满且第二栏不可见，重复调用仍为收起且尺寸不变；展开后 second_visible() 为 True |
| LOG-100 | 分隔条悬停高亮并在拖动期间保持 | splitter.py:192;splitter.py:205;splitter.py:230 | 鼠标移入分隔条变 accent 色，移出恢复 border 色；拖动期间始终保持 accent 色 | 截图对照：悬停分隔条为 accent 色；单测 test_splitter_handle_hover：模拟 <Enter> 后分隔条底色为 accent，<Leave> 后为 border |
| LOG-101 | 分隔条光标方向 | splitter.py:62;splitter.py:63 | 左右分栏时光标为 sb_h_double_arrow，上下分栏为 sb_v_double_arrow | 单测 test_splitter_cursor：horizontal 下分隔条光标为 sb_h_double_arrow，vertical 下为 sb_v_double_arrow |
| LOG-102 | 悬浮提示弹出 | tooltip.py:11;tooltip.py:22;tooltip.py:33 | 调用 attach(widget, text) 后鼠标移入该控件，在控件左下角下方 4px 弹出无边框置顶提示窗 | 真机步骤：鼠标悬停在挂提示的按钮上，期望按钮下方 4px 出现无边框小窗且内容为提示文字；移开后消失 |
| LOG-103 | 提示文字为空时回退到控件显示文字 | tooltip.py:30 | 调用 attach(widget, "") 时鼠标移入取控件当前显示文字作为提示内容；控件无可显示文字时不弹窗 | 单测 test_tooltip_fallback_text：标签文字为 "清空" 时 attach(label, "") 悬停后提示窗文本为 "清空"（疑似缺陷：控件没有 text 选项时取控件文字抛 TclError，提示窗不弹出，证据 tooltip.py:30） |
| LOG-104 | 鼠标移出销毁提示窗 | tooltip.py:46;tooltip.py:54 | 鼠标离开控件即销毁提示窗，不留常驻悬浮窗 | 单测 test_tooltip_hide：触发 <Leave> 后提示窗对象已销毁（winfo_exists 返回 0） |
| LOG-105 | 提示窗字号与配色 | tooltip.py:36;tooltip.py:38;tooltip.py:39 | 提示文字用最小字号、elevated 底色、text 前景色，四周留小间距；窗口随文字自动定尺寸 | 截图对照：提示窗为 elevated 底色、小号字、四周留白均匀 |
| LOG-106 | 圆角矩形抗锯齿绘制（有 Pillow 时） | roundrect.py:43;roundrect.py:92;roundrect.py:266 | 调用 draw(canvas, x0, y0, x1, y1, radius, fill, outline, outline_width)：装了 Pillow 时以 4 倍超采样渲染再缩回目标尺寸，弧线平滑 | 单测 test_roundrect_available 断言有 Pillow 环境返回 True；截图对照：radius=RADIUS_MD 的按钮放大到 200% 弧线连续无阶梯 |
| LOG-107 | 无 Pillow 时退回多边形描点 | roundrect.py:286;roundrect.py:144;roundrect.py:173 | 缺 Pillow 时改用每角 8 段折线近似圆角，弧线可见阶梯；其余绘制行为不变 | 单测 test_roundrect_fallback：把可用标志置 False 后 draw 返回多边形图元；截图对照：同尺寸圆角呈折线 |
| LOG-108 | 大矩形改用矩形加四角小图绘制 | roundrect.py:34;roundrect.py:297;roundrect.py:238 | 面积大于 24000 且 2 倍圆角小于短边时，改为两个矩形加四张圆角小图加四条描边线拼出圆角矩形，视觉与整图渲染一致 | 单测 test_roundrect_plate_split：draw 一个 400x300 卡片返回图元列表且长度大于 1；截图对照：与整图渲染看不出差异 |
| LOG-109 | 圆角半径与描边宽度约束 | roundrect.py:84;roundrect.py:87;roundrect.py:250 | 半径超过短边一半时按一半处理；描边画在盒子内侧（整体内缩半个线宽），控件外沿不溢出画布 | 单测 test_roundrect_radius_clamp：半径传 500 画 40x30 不抛异常且图元不超出画布边界 |
| LOG-110 | 尺寸非法时不绘制 | roundrect.py:284 | 宽或高小于等于 0 时 draw 不产生任何图元并返回 None | 单测 test_roundrect_invalid_size：起止横坐标相同时返回 None 且画布图元数为 0 |

## 本段覆盖说明

覆盖范围（按来源文件）：

- `logview.py`（1-832）：Canvas 虚拟日志视图的全部用户可见能力——追加与批量追加、30ms 批量上屏、等级过滤、搜索高亮与搜索过滤、命中跳转与计数、自动跟随、跳顶跳底、比例滚动、外部滚动条接入与双向同步、滚轮与 PageUp/PageDown/Home/End 键盘滚动、单击/双击/拖动选择、Ctrl+A 全选、Ctrl+C 复制、1~9 颜色高亮与 0 清空、跨行高亮、窗口缩放重排、长行折行与制表符展开、等级着色、命中行与选区底色、空视图滚动条占满。
- `widgets/controls.py`（1-957）：圆角扁平按钮 FlatButton（四种风格、悬停/按下/禁用/键盘、文字与尺寸、主题）、可切换小标签 Chip、标签组 ChipGroup（多选/单选/回调/初始选中/底板色/控件映射）、状态标签 StatusPill、卡片容器 Card、1px 分隔线 separator、圆角输入框 RoundEntry 与工厂 entry、分组标题 SectionTitle 与工厂 section_title、开关标签 toggle_chip。
- `widgets/scroll_frame.py`（1-153）：可纵向滚动的设置容器及其滚轮、滚动条拖动、范围重算、主题刷新。
- `widgets/scrollbar.py`（1-161）：细滚动条的滑块尺寸/位置、拖动、轨道点击跳转、悬停提亮、满幅弱化、轨道配色、后接回调。
- `widgets/splitter.py`（1-272）：两栏分隔条的方向、实时与非实时拖动、最小尺寸夹取、容器缩放比例、set_ratio、第二栏收起展开、分隔条高亮与光标。
- `widgets/tooltip.py`（1-59）：悬浮提示的弹出位置、空文字回退、移出销毁、字号配色。
- `widgets/roundrect.py`（1-324）：圆角绘制的抗锯齿路径、无 Pillow 回退、大矩形分块画法、半径与描边约束、非法尺寸。

判为非功能的方法（不单独登记，理由为纯内部实现、纯转发别名或尺寸计算）：

- `logview.py`：`_invalidate`、`_schedule`、`_tick`（空闲停摆属性能内部实现；其驱动的可见批量上屏已计入 LOG-001）、`destroy`（取消排队回调）、`_segments_at`、`_segment_for_offset`、`_move_position`、`_bottom_position`、`_clamp_top`、`_iter_rows`、`_rebuild_visible`、`_rebuild_matches`、`_segment_start`、`_glyph_width`、`_prefix_widths`、`_highlight_spans`、`_sel_range`、`_scroll_lines`、`_position_at`、`set_filter`（`set_level_filter` 与 `set_search` 的合并入口，功能分别计入 LOG-004、LOG-005、LOG-006）。
- `controls.py`：`_font_tuple`、`_parent_bg`、`_measure`、`_roles`、`_draw`、`_draw_plate`、`_apply_entry_colors`、`config = configure`（别名）；`RoundEntry._on_configure` 在文件中定义两次（`controls.py:768` 与 `controls.py:814`），后一处覆盖前一处且行为一致，属重复定义不是独立功能；`_draw_bar`、`__getattr__` 的行为已并入 LOG-067、LOG-068、LOG-072、LOG-076。
- `scroll_frame.py`：`_sync_scroll`、`_pointer_inside`（并入 LOG-080）、`_on_scroll`（并入 LOG-082）、`_on_body_configure` 与 `_on_canvas_configure`（并入 LOG-083）、`destroy`（解绑顶层滚轮，无独立验收点）。
- `scrollbar.py`：`_track_height`、`_thumb_geometry`、`_emit`、`_clamp`、`_draw`、`_on_enter`、`_on_leave`、`on_theme`（重绘结果并入 LOG-085、LOG-087、LOG-088、LOG-089、LOG-090、LOG-091）。
- `splitter.py`：`_total_pixels`、`_apply`、`_clamp`（并入 LOG-096）、`_on_configure`（并入 LOG-097）、`_on_drag_start`、`_on_drag`、`_on_drag_end`（并入 LOG-094、LOG-095）、`_show_guide`、`_move_guide`、`_hide_guide`、`_place_guide`（并入 LOG-095）、`orient` 与 `second_visible`（只读查询，无独立验收点）。
- `tooltip.py`：无独立方法，`_show` 与 `_hide` 分别并入 LOG-102、LOG-104。
- `roundrect.py`：`available`（能力查询，仅诊断用）、`_rgb`、`_masks`、`_photo`、`_points`（并入 LOG-107）、`_corner`（并入 LOG-108）、`_draw_plate`（并入 LOG-108）、`clear_cache` 与 `cache_info`（只服务性能验证脚本，无界面表现）。

已写入功能行的硬编码常量：`MAX_PER_TICK=4000` 与 `TICK_MS=30`（LOG-001）、`ROW_HEIGHT=18`（LOG-038）、九槽高亮默认色（LOG-034）、`BUTTON_MIN_H=27` 与默认 `padx=11/pady=5`（LOG-052）、`CHIP_MIN_H=24`（LOG-058）、`BAR_W=3`（LOG-076）、`PILL_DOT=8`（LOG-065）、`WHEEL_STEP=20`（LOG-081）、`THUMB_MIN=24` 与 `INSET=3`（LOG-085）、`HANDLE_SIZE=6` 与 `MIN_SIZE=48`（LOG-093、LOG-096）、`OFFSET_Y=4`（LOG-102）、`SS=4` 与 `PLATE_AREA=24000`（LOG-106、LOG-108）。

行段说明：任务书给的行数是 logview.py 719 行、controls.py 819 行，与当前工作区实际文件（832 行、957 行）不一致，本碎片按当前文件全文读取，所有 file:line 以当前文件为准。

疑似缺陷与待确认汇总：LOG-076（分组标题缺文档所述下方细线，证据 controls.py:865 与 controls.py:907）、LOG-103（无 text 选项控件取文字抛 TclError，证据 tooltip.py:30）、LOG-005（MON 行不参与搜索命中统计，待确认）、LOG-055（Chip 键盘焦点无可见焦点环，待确认）。
