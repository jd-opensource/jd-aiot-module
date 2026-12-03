# audio_record_controller.py 功能基线碎片（全文 1-1675）

来源：`tools/joytool/audio_record_controller.py`（实际 1675 行，其中 154 行为空行；任务说明中的 1521 行为非空行计数，行段为全文）。

| 编号 | 功能点 | Python 出处 | 操作路径/输入 | 验收方式 |
| --- | --- | --- | --- | --- |
| AUDIO-001 | 播放时向设备提供本轮选中的 WAV 文件下载 | audio_record_controller.py:72-108 | 设备按播放命令里收到的 URL 发起 GET；请求路径等于本轮随机路径且已准备播放文件时返回 200，响应头为 Content-Type: audio/wav、Content-Length=文件字节数、Cache-Control: no-store；按 64KB 分块发送，每发一块累加“已下载字节” | 真机：设备播放时抓包断言 200、Content-Type 为 audio/wav、Content-Length 等于所选文件大小，且界面 HTTP 下载字节单调递增到文件大小；单测：让桩对象记录 send_response 参数 |
| AUDIO-002 | 非本轮路径或尚未准备文件时拒绝下载 | audio_record_controller.py:85-87 | 请求路径与本轮随机路径不一致，或播放文件为空（未选择/已停止）时返回 404；不因该请求暴露目录内其他文件 | 验收：浏览器访问 http://本机IP:端口/ 的任意其他路径得到 404；单测断言只对随机路径返回 200，其余调用 send_error(404) |
| AUDIO-003 | 播放期间不向控制台输出 HTTP 访问日志 | audio_record_controller.py:110-121 | 任意一次设备下载完成后，控制台不出现 HTTP 访问行（工具界面只显示控制器事件） | 验收：播放 10 秒后检查启动控制台输出，断言不含 “GET /” 与 “200 -” 形式的访问日志行 |
| AUDIO-004 | AT 请求的发送失败与响应超时提示 | audio_record_controller.py:349-382 | 串口发送回调返回失败时报“AT 0x<命令字> 发送失败”；等待应答超时报“AT 0x<响应命令字> 响应超时”；超时后必定移除等待表项，下一次同命令请求不受残留影响 | 单测：serial_send 返回 False 时断言异常文案含“发送失败”；serial_send 成功但不投递应答时断言超时文案，随后再发同一命令断言可正常注册（不报“正在等待响应”） |
| AUDIO-005 | 开启设备录音测试服务（0x0FEE 负载 0x01）并支持一次重试 | audio_record_controller.py:415-437; audio_record_controller.py:37-43 | 进入录音页的第一条 AT；命令字 0x0FEE、负载 0x01、单次超时 10.0 秒；第 1 轮超时后等待 1.5 秒再试第 2 轮，两轮都超时才失败，文案为“设备未响应录音服务开启请求：可能仍在重启，请等 3 秒后重试” | 单测：设备不应答时断言 0x0FEE 共下发 2 次且两次之间间隔 ≥1.5 秒、异常文案含“请等 3 秒后重试”；设备应答 8 字节帧时断言只下发 1 次 |
| AUDIO-006 | 设备重启保护期内先等待再开启并给出等待提示 | audio_record_controller.py:384-401; audio_record_controller.py:43 | 上一次 0x0FEE=0 应答后进入 3.0 秒保护期；保护期内再次进入时先投递 wifi 事件（text=“设备正在重启，请稍候…”，ip=“--”），按剩余秒数等待后清零保护期，再发 0x0FEE=1 | 真机：退出录音页后 1 秒内立即再进，串口日志中 0x0FEE=1 出现在退出时刻之后 ≥3 秒；截图状态栏出现“设备正在重启，请稍候…” |
| AUDIO-007 | 解析 0x8FEE 的 8 字节服务应答 | audio_record_controller.py:455-473 | 应答负载必须为 8 字节：第 1 字节结果码、第 2 字节使能位、第 3-6 字节 IPv4 网络字节序、第 7-8 字节大端端口；长度不符时报“8FEE 长度错误：<实际字节数>，应为8” | 单测：喂 0、4、7、9 字节断言异常文案含“应为8”；喂 8 字节 {0,1,192,168,4,9,0x1F,0x90} 断言解析出 (“192.168.4.9”, 8080) |
| AUDIO-008 | 拒绝未真正开启的录音服务端点 | audio_record_controller.py:475-492 | 结果码非 0、使能位非 1、IP 为 0.0.0.0、端口为 0 任一成立即拒绝，文案为“录音服务未开启：result=<结果码>, enabled=<使能位>, <ip>:<端口>”，且不再建立 WebSocket | 单测：分别注入上述 4 种非法组合，断言异常文案含对应非法值，且 WS 建链桩的调用次数为 0 |
| AUDIO-009 | 连接过程的状态栏文本与设备 IP 显示 | audio_record_controller.py:412; audio_record_controller.py:440 | 进入开始时投递 wifi(text=“正在连接 test1…”, ip=“--”)；拿到端点后投递 wifi(text=“test1 已连接 <设备IP>”, ip=<设备IP>) | 截图：点进入后状态栏依次显示“正在连接 test1…”与“test1 已连接 192.168.x.x”；单测断言两条 wifi 事件的 text 与 ip 字段 |
| AUDIO-010 | 进入失败时回滚已开启的设备服务并显示连接失败 | audio_record_controller.py:442-453 | 服务开启或 WS 建链任一步抛错时：尽力下发 0x0FEE=0（超时 1.0 秒）、关闭 WS、清空端点、投递 connection(state=disconnected, text=“连接失败”)，随后原异常上抛；回滚失败不覆盖原始原因 | 真机：不接设备点进入，状态栏显示“连接失败”，退出后串口无残留连接；单测：注入 8FEE 非法应答，断言调用一次 0x0FEE 关闭且 connection 事件 text=“连接失败” |
| AUDIO-011 | 建立设备 WebSocket 连接并投递连接中/已连接状态 | audio_record_controller.py:551-582 | 地址固定 ws://<设备IP>:<端口>/ws；建链超时 5 秒，收包超时 0.5 秒；建链成功后启动唯一接收线程与 PCM 消费线程；状态事件 text=URL，state 依次为 connecting、connected | 真机：状态栏显示 ws://192.168.x.x:<端口>/ws 并转为已连接；单测断言 create_connection 收到 timeout=5 且随后 settimeout(0.5) |
| AUDIO-012 | 关闭设备服务的下发条件与重启保护期计时 | audio_record_controller.py:494-513 | 仅当本轮确实用 0x0FEE=1 开启过服务时才下发 0x0FEE=0（负载 0x00，默认超时 1.0 秒，退出路径用 2.0 秒）；下发前先清“已开启”标记，并记录 3.0 秒重启保护期 | 单测：未开启过服务就调用退出，断言串口无 0x0FEE 下发；开启过时断言恰好 1 次下发且保护期结束时刻为当前时刻+3.0 秒 |
| AUDIO-013 | 关闭服务的应答校验与失败文案 | audio_record_controller.py:515-518 | 应答必须为 8 字节且结果码=0、使能位=0，否则报“录音测试服务关闭失败” | 单测：分别注入 4 字节短帧、结果码=1、使能位=1 三种应答，断言异常文案；正常应答断言无异常 |
| AUDIO-014 | 配网流程触发的断开：有序停止后按需关闭设备服务 | audio_record_controller.py:520-548 | 入口参数 require_confirm 默认 False；先逐项有序停止 WS 业务，再下发 0x0FEE=0（超时 2.0 秒）；无论设备是否确认都释放 WS 与 HTTP、清空端点并投递 connection(text=“已断开”)；require_confirm 为真且关闭失败时在释放资源后抛出该异常 | 单测：require_confirm=true 且设备关闭超时，断言异常上抛且 WS/HTTP 已释放、connection 事件为“已断开”；require_confirm=false 时断言不抛异常 |
| AUDIO-015 | WebSocket 命令请求与超时/设备错误反馈 | audio_record_controller.py:855-904 | 每条命令带随机 request_id，params 默认空字典，默认超时 5.0 秒；未连接时报“WebSocket 未连接”，超时报“<命令名> 响应超时”，ok 为 false 时抛出设备返回的 error 文本，无 error 文本时报“<命令名> 失败” | 单测：设备不应答时断言异常文案为“configure 响应超时”；应答 ok=false、error=“busy” 时断言抛出“busy”；断言上行 JSON 仅含 request_id、command、params 三键且紧凑分隔 |
| AUDIO-016 | 录音页按钮动作串行执行，重复触发被拒绝 | audio_record_controller.py:282-324 | 任一动作执行中再次触发新动作：不排队直接失败，提示“上一个录音操作（<当前动作名>）还没结束，请稍候”；无动作记录时提示用“上一个动作”代替动作名 | 单测：占住动作锁后调用 run，断言 error 事件文案含“请稍候”且新回调未执行；释放后同一动作可执行 |
| AUDIO-017 | 按钮忙状态的开始与结束事件 | audio_record_controller.py:311; audio_record_controller.py:318 | 每个动作开始投递 busy(action=<动作名>, active=true)，无论成功、失败还是异常都投递 busy(active=false) | 单测：正常完成与抛异常两条路径都断言 busy 事件成对出现且 active 顺序为 true→false；截图：动作执行期间按钮为忙碌态 |
| AUDIO-018 | 动作内异常统一转为界面错误提示 | audio_record_controller.py:314-315 | 动作线程捕获任意异常后投递 error(text=异常文本)，界面不出现 Python 堆栈 | 单测：让回调抛 ValueError(“录音模式仅支持1或2”)，断言收到同文本 error 事件且线程正常结束 |
| AUDIO-019 | 已连接时重复进入直接按成功返回 | audio_record_controller.py:936-945 | 前置条件：本地持有 WS 连接；此时再点进入不下发任何 AT 与 WS 命令，只投递一条 state 事件，其 response 为 ok=true、command=“configure” | 单测：预置已连接后调用 enter，断言串口发送次数与 WS 发送次数均为 0，事件队列收到 1 条 state 事件 |
| AUDIO-020 | 一键进入：联网、开服务、建链并切到设备录音模式 | audio_record_controller.py:925-955 | 未连接时执行：连接设备（AUDIO-005 至 AUDIO-011）→下发 configure（参数见 AUDIO-021）；任一步失败先调用断开流程（AUDIO-014）再抛错 | 真机：点进入后设备连上固定热点、状态栏显示已连接、WS 日志中出现 configure；单测：注入 configure 失败，断言调用了 0x0FEE=0 且异常上抛 |
| AUDIO-021 | 录音与播放共用的设备音频参数 | audio_record_controller.py:906-923; audio_record_controller.py:49-60 | configure 固定参数：sample_rate=16000、bits_per_sample=16、channels=4、mic_gain=34、channel_type=“MRNN”、joytool_mode=当前模式编号（1 或 2） | 单测：断言 configure 的 params 六键取值与常量一致；设备侧 WS 日志确认收到 channels=4 与 channel_type=MRNN |
| AUDIO-022 | 开始录音前校验双通道模式，仅接受 1 和 2 | audio_record_controller.py:967-971; audio_record_controller.py:63-66 | 模式 1 对应文件名后缀 mic_raw_aec_ref（原声+AEC 参考），模式 2 对应 mic_raw_aec_out（原声+AEC 输出）；其他取值报“录音模式仅支持1或2”；控制器初始默认模式为 1 | 单测：mode 取 0、3、-1 断言异常文案；mode=1 断言生成文件名以 mic_raw_aec_ref.wav 结尾，mode=2 断言以 mic_raw_aec_out.wav 结尾 |
| AUDIO-023 | 开始录音的固定顺序：先下发配置、再建本地文件、最后请求设备发送 | audio_record_controller.py:974-981 | 触发录音页开始动作；前置条件已进入（持有 WS）；顺序固定为 configure→创建 WAV→start_recording | 单测：记录 WS 命令序列断言为 [“configure”,“start_recording”]，且断言 start_recording 发出时本地录音文件已存在 |
| AUDIO-024 | 设备未确认启动时丢弃刚建的空文件并停止写入 | audio_record_controller.py:982-989 | start_recording 报错或超时：清除录音标记、停止 PCM 消费（不冲队列）、以原因“启动失败”关闭本轮文件，异常上抛 | 单测：让 start_recording 返回 ok=false，断言 wav 目录未新增文件、file_closed 事件 reason=“启动失败” |
| AUDIO-025 | 录音进行中的界面状态 | audio_record_controller.py:989 | 设备确认启动后投递 record(active=true) | 截图：开始录音后录音页进入录音中状态且指标开始刷新；单测断言 record 事件 active=true |
| AUDIO-026 | 停止录音：请求设备停止、输出最终指标、关闭文件并回报完整性 | audio_record_controller.py:991-1012 | 触发录音页停止动作；顺序固定为 stop_recording→强制指标快照→冲完 PCM 队列→关闭文件→投递 record(active=false, complete=完整性, state=设备返回状态) | 单测：断言命令与事件顺序、record 事件字段齐全；真机：停止后状态栏给出完整/不完整结论，wav 文件时长与指标秒数一致 |
| AUDIO-027 | 退出录音页：停录、退出录音模式、关闭设备服务并释放资源 | audio_record_controller.py:1014-1058 | 触发录音页退出动作；录音中先 stop_recording，持有 WS 时下发 exit_recording，再下发 0x0FEE=0（超时 2.0 秒），随后关闭 WS/HTTP、清空端点并投递 connection(text=“已断开”)；设备关闭异常优先上抛，否则上抛最后一个 WS 异常 | 单测：让 stop_recording 抛错，断言退出后 WS 已释放且该异常被上抛；真机：退出时串口出现 0x0FEE=0，界面显示“已断开” |
| AUDIO-028 | 录音文件保存目录与文件名规则 | audio_record_controller.py:1071-1080 | 目录固定为 <应用目录>/wav（不存在时自动创建）；文件名 <YYYYmmdd_HHMMSS_毫秒>_<模式名>.wav，毫秒取微秒字段前 3 位 | 单测：固定系统时间断言路径形如 wav/20261203_180246_123_mic_raw_aec_ref.wav；真机查看 wav 目录内文件名符合该格式 |
| AUDIO-029 | 录音文件格式为双声道 16bit 16kHz | audio_record_controller.py:1081-1083; audio_record_controller.py:56-60 | 每个录音文件固定 2 声道、16bit、16000Hz | 验收：用 wave 模块打开录制文件断言 (声道数, 采样宽度, 采样率) 为 (2, 2, 16000)；真机用播放器查看文件属性一致 |
| AUDIO-030 | 每轮录音开始清零统计并通告当前文件路径 | audio_record_controller.py:1088-1122 | 开始录音时清空帧数、PCM 字节数、丢帧数、不完整包数、各声道峰值、平方和、削波数、设备统计，并投递 file 事件带文件完整路径 | 单测：连续两轮录音，第二轮开始时断言上述统计全为 0 且 file 事件路径为新文件；截图：录音页显示当前文件名 |
| AUDIO-031 | 丢弃长度不符合四声道 16bit 采样组的 PCM 包并计数 | audio_record_controller.py:1134-1139 | 包为空，或字节数不能被 8（4 声道×2 字节）整除时丢弃该包，不完整包计数 +1，并立即刷新指标 | 单测：依次喂空包与 7 字节包，断言不完整包计数为 2、文件长度不变 |
| AUDIO-032 | 未处于录音状态或文件已关闭时丢弃收到的 PCM | audio_record_controller.py:1140-1145 | 前置条件：录音标记为假，或 WAV 写入器为空（停止流程已关文件）；命中即丢弃该包并计入不完整包，不写入文件 | 单测：把录音标记置假后喂合法包，断言不完整包 +1 且文件长度不变 |
| AUDIO-033 | 从四声道交织 PCM 中取前两路写入录音文件 | audio_record_controller.py:1146-1155 | 每个 8 字节采样组取前 4 字节（第 1 路原声、第 2 路 AEC 参考/输出），丢弃后两路补零声道；落盘为 2 声道 | 单测：喂一组已知样本，断言写入文件的前 4 字节等于输入前 4 字节、第 5-8 字节未写入；真机录 1kHz 信号对比两声道波形 |
| AUDIO-034 | 录音电平统计：各声道峰值、均方根、削波数 | audio_record_controller.py:1168-1189 | 统计对象为写入文件的第 1、2 声道；削波判定为样本绝对值 ≥32767；每包逐样本累计，均方根按每声道累计样本数计算 | 单测：喂满幅 32767 样本断言两声道削波数各 +1、峰值为 32767；喂全 0 样本断言均方根为 0 |
| AUDIO-035 | WAV 写盘失败时提示并计入不完整包 | audio_record_controller.py:1156-1167 | 写盘抛 OSError 或 wave.Error 时投递 error(text=“WAV 写入失败：<原因>”)、不完整包 +1，本轮不判完整 | 单测：把写入器替换为抛 OSError 的桩，断言收到该文案 error 事件且后续完整性为 false |
| AUDIO-036 | PC 侧 PCM 待处理队列上限 512 帧，积压时丢包计数 | audio_record_controller.py:610-624; audio_record_controller.py:45-46 | 队列上限 512 帧（约 8 秒音频）；队列满时新包直接丢弃、不完整包 +1，接收线程不阻塞、不反压设备 | 单测：预填满队列后再投递 1 包，断言不完整包 +1 且投递不阻塞；真机长时间录音观察不完整包增长与设备 wsErrors |
| AUDIO-037 | 录音指标刷新节流与停止时的最终快照 | audio_record_controller.py:1194-1210 | 录音中指标最多每 250 毫秒刷新一次；停止录音时强制刷新一次并忽略节流 | 单测：1 秒内投递 10 个包断言 metrics 事件不超过 5 条；调用强制刷新断言立即多出 1 条 |
| AUDIO-038 | 录音指标区展示的字段集合 | audio_record_controller.py:1234-1250 | 指标事件含 14 项：已写帧数、PCM 字节数、录音秒数（按 16000×2×2 折算）、字节速率、设备序号、丢帧数、不完整包数、HTTP 已下载字节、各声道峰值、各声道均方根、各声道削波数、设备队列丢弃、设备 WS 错误数、完整性 | 截图对照：录音页指标区逐项与事件字段一致（帧数、字节数、秒数、速率、序号、丢帧、不完整、峰值、均方根、削波、下载字节）；单测断言 metrics 事件 14 个字段齐全 |
| AUDIO-039 | 录音完整性判定规则 | audio_record_controller.py:1252-1268; audio_record_controller.py:221-226 | 判为完整需同时满足：已写帧数>0、本轮未异常中止、丢帧数=0、不完整包数=0、设备队列丢弃=0、设备 WS 错误数=0；任一不满足判为不完整 | 单测：逐条构造 6 个不满足条件断言完整性为 false，全部满足时为 true（疑似缺陷：设备未上报 queueDrops/wsErrors 时默认 0，实际丢帧仍会被判为完整，证据 audio_record_controller.py:1261-1268 与 audio_record_controller.py:221-226） |
| AUDIO-040 | 录音文件关闭时通告路径、关闭原因与完整性 | audio_record_controller.py:1270-1295 | 关闭原因取值固定为“切换”“启动失败”“停止”“连接断开”“连接关闭”；事件同时带文件路径与完整性结论；无有效写入器时不发事件 | 单测：分别在 5 条路径触发关闭，断言 file_closed 事件的 reason 文案与 complete 值；截图：录音页文件状态提示的原因与实际操作一致 |
| AUDIO-041 | 显示设备上报的四项统计并据此更新序号与丢帧 | audio_record_controller.py:790-813 | 读取设备 stats 的 upFrames、sequenceGaps、queueDrops、wsErrors（事件名为 stats 时取消息顶层字段）；序号显示为 upFrames-1（最小 0），丢帧数直接采用设备的 sequenceGaps | 单测：喂 {"type":"event","event":"stats","upFrames":100,"sequenceGaps":3,"queueDrops":2,"wsErrors":1} 后断言指标中序号=99、丢帧=3、队列丢弃=2、WS 错误=1 |
| AUDIO-042 | 收到无法解析的 WebSocket 文本时提示 | audio_record_controller.py:781-786 | 文本不是合法 JSON 或类型错误时投递 error(text=“收到无效 WebSocket JSON”)，接收线程不退出 | 单测：先喂 "{" 再喂合法 stats 消息，断言收到该文案 error 事件且后续指标仍更新 |
| AUDIO-043 | 拒绝字段不全的 WebSocket 响应 | audio_record_controller.py:830-844 | 响应缺 request_id、command、ok、state、error 任一字段，或 ok 不是布尔值时投递 error(text=“收到不完整的 WebSocket response”)，不投递给等待者 | 单测：分别删字段与把 ok 置为字符串 “true”，断言 error 文案且发起方最终超时 |
| AUDIO-044 | 设备上报播放完成/停止/错误时释放本地 HTTP 播放服务 | audio_record_controller.py:815-827 | 收到事件名 completed、stopped、error 时停止 HTTP 监听并释放端口；该路径不投递播放结束事件（界面播放态由其他事件决定） | 真机：设备播放结束或主动停止后 netstat 断言该随机端口不再监听；单测断言 shutdown/server_close 被调用（疑似缺陷：该路径不发 play(active=false)，界面会继续显示播放中，证据 audio_record_controller.py:815-827） |
| AUDIO-045 | WebSocket 异常断开时的提示与断线状态 | audio_record_controller.py:708-769 | 非主动关闭时投递 error(text=“WebSocket 断开：<原因>”)，并在收尾后投递 connection(state=disconnected, text=“WebSocket 已断开”)；同时把所有等待中的命令唤醒为失败（error=“WebSocket 已断开”） | 真机：录音中拔掉设备网络，断言出现两条提示；单测：断线时存在未完成请求，断言其立即返回 ok=false 且 error 含“已断开” |
| AUDIO-046 | 录音期间异常断线把本轮录音标为不完整 | audio_record_controller.py:749-761 | 断线发生在录音中：锁存中止标记→冲完队列→以原因“连接断开”关闭文件；本轮完整性强制为 false，WAV 不被当作完整文件 | 单测：录音中触发接收异常，断言 file_closed 的 complete=false 且文件长度止于断线处；真机：拔网后 wav 可播放但界面标注不完整 |
| AUDIO-047 | ESP32 串口掉线时立即释放连接并显示离线 | audio_record_controller.py:1640-1652 | 由串口层通知触发；关闭 WS、清空端点，投递 wifi(text=“ESP32 已离线”, ip=“--”) 与 connection(state=disconnected, text=“已断开”) | 真机：拔掉 USB 串口，截图状态栏显示“ESP32 已离线”且连接状态为已断开；单测断言两条事件字段（疑似缺陷：未停止 HTTP 播放服务与临时转换文件，设备恢复前仍在对外提供旧文件，证据 audio_record_controller.py:1648-1652） |
| AUDIO-048 | 播放过程中选择新 WAV 被拒绝 | audio_record_controller.py:1432-1435 | 前置条件：HTTP 播放服务存在；此时选文件报“播放中请先停止，再选择新的 WAV”，且不校验也不切换当前文件 | 单测：置播放服务非空后调用选择，断言异常文案且播放文件路径未变；真机：播放中再点选文件看到该提示 |
| AUDIO-049 | 播放文件校验：仅接受单声道未压缩 16bit WAV | audio_record_controller.py:1298-1336 | 依次校验：声道数为 1（否则报“播放仅支持单声道 WAV；当前文件为 <声道数> 声道，请先转换为单声道”）、压缩类型为 NONE（否则报“播放仅支持未压缩 PCM WAV”）、采样宽度 2 字节（否则报“播放仅支持16bit PCM WAV；当前文件为 <位数>bit”）、采样率>0（否则报“WAV 采样率无效”） | 单测：4 类非法文件各断言对应文案且不投递文件信息事件；合法 8k 单声道文件断言通过（疑似缺陷：本工具录制的文件固定为双声道，选回自己录的文件必被拒绝，证据 audio_record_controller.py:1319-1322 与 audio_record_controller.py:1081） |
| AUDIO-050 | 非 16kHz 的播放文件自动生成 16kHz 临时副本 | audio_record_controller.py:1443-1450; audio_record_controller.py:1358-1420 | 源采样率≠16000 时用相邻样本线性插值重采样，生成系统临时目录下的 joytool_play_*.wav（单声道、16bit、16kHz），输出样本数按源样本数×16000/源采样率四舍五入，时长保持不变 | 单测：用 8kHz 单声道 WAV 断言临时文件采样率为 16000、时长差 <10 毫秒；真机播放 44.1kHz 文件声音不变调 |
| AUDIO-051 | 选择 WAV 后显示文件名、格式与时长 | audio_record_controller.py:1451; audio_record_controller.py:1311-1336 | 投递 play_file 事件：源文件绝对路径，以及声道数、采样宽度、采样率、帧数、时长秒；发生重采样时额外带 converted_rate=16000 | 截图：选择文件后界面显示时长与采样率；单测断言事件 info 的 seconds 等于帧数/采样率 |
| AUDIO-052 | 播放前的三项前置检查与提示 | audio_record_controller.py:1463-1472 | 已在播放报“正在播放，请先停止”；未选择文件报“请先选择 WAV”；未进入（端点为 None）报“设备端点未知”；三种情况都不启动 HTTP 服务 | 单测：三种前置各断言文案且本地端口未监听；真机分别触发三种情况看到对应提示 |
| AUDIO-053 | 播放用临时 HTTP 服务的监听与随机路径 | audio_record_controller.py:1507-1535 | 监听 0.0.0.0 的随机端口（端口由系统分配）；每次播放生成随机路径 /<32 位十六进制>.wav；启动后投递 http 事件 text=“0.0.0.0:<端口>”，并把已下载字节计数清零 | 单测：连续两次播放断言随机路径与端口不同；真机 netstat 看到随机端口处于监听且 stop 后消失 |
| AUDIO-054 | 选取设备可访问的本机局域网 IPv4 | audio_record_controller.py:1537-1558 | 用 UDP 套接字对设备 IP 的第 9 端口做路由探测（不实际发送数据）；结果为空或以 127. 开头时报“无法确定设备可访问的电脑局域网 IPv4” | 单测：多网卡机器断言取到与设备同网段的地址；无法路由时断言异常文案；真机：播放 URL 中的 IP 与设备同网段 |
| AUDIO-055 | 下发播放命令并把本次 URL 与循环标志交给设备 | audio_record_controller.py:1479-1490 | start_playback 参数 url=http://<本机局域网IP>:<HTTP端口><随机路径>、loop=界面复选框布尔值；超时 10.0 秒；成功后投递 play(active=true, url=该 URL, loop=该布尔值) | 真机：设备开始出声，WS/串口日志中的 URL 与状态栏一致，勾选循环时设备播完自动重播；单测断言 params 两键（待确认：缺 loop 复选框默认勾选状态的证据，需 audio 页 UI 碎片） |
| AUDIO-056 | 播放下发失败时关闭本地 HTTP 服务 | audio_record_controller.py:1487-1489 | start_playback 抛错时停止 HTTP 监听并释放端口，异常上抛到界面，界面收到 error 提示 | 单测：让 start_playback 返回 ok=false，断言端口已释放、未投递 play(active=true)；真机：设备拒绝播放后端口不再监听 |
| AUDIO-057 | 停止播放：请求设备停止并关闭本地 HTTP | audio_record_controller.py:1492-1505 | 触发录音页停止播放动作：下发 stop_playback，随后无论成功与否都关闭 HTTP；仅在设备确认后投递 play(active=false) | 真机：点停止后设备静音、netstat 断言端口不再监听；单测断言命令与事件（疑似缺陷：设备停止请求失败时不投递 play(active=false)，界面保持播放中状态，证据 audio_record_controller.py:1501-1505） |
| AUDIO-058 | 关闭工具时的收尾：有序停止、按需关服务、释放资源并删除临时文件 | audio_record_controller.py:1654-1675; audio_record_controller.py:1582-1603 | 退出程序时：持有 WS 则依次下发 stop_playback、stop_recording、exit_recording（各 1.5 秒超时，单项失败继续）；仅本轮开启过服务才下发 0x0FEE=0（超时 1.0 秒）；最后关闭 WS/HTTP 并删除临时转换 WAV；设备无响应不阻塞退出 | 真机：设备断电后关工具，进程 3 秒内退出且 netstat 无残留监听；单测断言命令顺序固定、临时 joytool_play_*.wav 已删除 |

## 本段覆盖说明

覆盖范围：`audio_record_controller.py` 全文 1-1675 行，即录音页控制器全部能力——设备录音测试服务开关（AT 0x0FEE / 0x8FEE）、固定热点与 WebSocket 连接、录音页进入/开始/停止/退出动作、录音 WAV 落盘与质量统计（四声道取双声道、丢帧/不完整/峰值均方根削波/完整性）、播放 WAV 选择与重采样、临时 HTTP 播放站点与停止、串口掉线与退出收尾。

判为非功能（未单独立行）的方法及理由：
- `_websocket()`（21-32）：延迟导入第三方库，仅为启动开销，无用户可见结果。
- `AudioRecordController.__init__`（127-253）：状态初始化，行为由各动作行承载。
- `connected`（255-265）：内部状态查询，被 AUDIO-019 使用，本身无界面输出。
- `_emit`（267-280）：事件投递通道，内容由各功能行的验收覆盖。
- `on_at_response`（327-347）：串口回包路由，属输入通道，错误文案由 AUDIO-004 覆盖。
- `_fail_pending`（584-608）：断线时唤醒等待者，验收并入 AUDIO-045。
- `_pcm_worker`（626-644）、`_start_pcm_worker`（646-664）、`_clear_pcm_queue`（666-680）、`_stop_pcm_worker`（682-706）：线程与队列生命周期，用户可见结果已并入 AUDIO-036、AUDIO-037、AUDIO-046。
- `_stop_http`（1560-1579）：HTTP 服务生命周期，结果并入 AUDIO-044、AUDIO-053、AUDIO-057、AUDIO-058。
- `_close_ws`（1605-1638）：连接释放与中止标记，结果并入 AUDIO-046、AUDIO-047。
- `_cleanup_converted_wav`（1338-1356）：删除自身生成的临时文件，结果并入 AUDIO-050、AUDIO-058。
- `_enqueue_pcm` 的入队动作本身属传递，仅其 512 帧上限单列为 AUDIO-036。

说明：本文件不含 tkinter 控件，也没有 `command=`、`.bind(`、`tk.Menu(` 交互点（导入区 4-16 行无 GUI 模块），故操作路径以控制器动作名与入口方法定位；按钮文案、勾选框默认值等 UI 证据在其他碎片中，AUDIO-055 已标注待确认。
