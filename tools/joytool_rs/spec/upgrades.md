# 升级页重写规格：MCU XModem 与 US673 CIAS OTA

## 0. 范围、证据与解释规则

本文件从 Python 参照实现和 ESP32 对端源码提取行为，供重新实现时逐项验收；不引用或复用旧 Rust 实现。

- 审计基线：仓库提交 `7b051179b2c7`；`tools/joytool/serial_page.py` 的 Git blob 为 `fbcd7be99a3b375a2e80bda7451c0d8e8951c58e`。
- 本文件中的行号均相对上述基线。路径从仓库根开始，`文件:行号` 是证据定位，不是推测。
- 任务所称“components/main 中对端”按实际的 `components/` 与 `main/` 两棵树核查；仓库没有字面意义上的 `components/main/` 目录。`main/app_main.c:118-144` 无条件注册 AT UART 服务，并在正式工作模式注册 IoT 服务；`components/service/svc_iot_cloud/src/iot_service.c:506-527` 初始化 US673 OTA 与外部 MCU XMODEM OTA。
- 本仓库包含 ESP32 侧的 XMODEM 发送器、AT 桥接和另一路 US673 CIAS 发送流程，不包含 US673 芯片内部 OTA 程序。因此，0501/0502/0514 等线上语义由 Python 与 ESP32 同协议发送流程交叉确认；US673 芯片内部如何换 bank、校验或重启不在本文件臆测。
- 这是静态只读审计，未做串口实机验证。文中“应”表示重写验收应覆盖该项；“现状警戒”表示源码中实际存在、但容易被注释误导的行为，不能擅自写成更理想化的协议。

## 1. 两条升级通道总览

| 通道 | PC 侧角色与串口 | 对端角色与链路 | 证据 |
|---|---|---|---|
| MCU XModem | PC 模拟外部 MCU，作为接收方，独立打开第二路串口 `_xser`，不复用监视页 `self.ser` | ESP32 从 UART1 GPIO11/12 以 115200 8N1 发送本地或流式镜像；PC 经 USB 转串口接 UART1 | `tools/joytool/serial_page.py:544-566`；`components/driver/drv_at_uart/src/drv_at_uart.c:84-104`；`components/driver/drv_at_uart/src/drv_at_uart.c:1513-1537` |
| US673 OTA | PC 作为 CIAS 发送方，复用监视页原生 USB 串口 | ESP32 收到 0F0B 后关闭日志，在原生 USB 与 US673 UART2 间裸转发；UART2 为 1 Mbps、8N1、无流控 | `tools/joytool/serial_page.py:204-226`；`components/service/svc_at_uart/src/at_uart_service.c:233-250`；`components/driver/drv_us673/src/drv_us673.c:691-719` |

## 2. UI 控件与状态完整清单

### 2.1 页面入口与延迟构建

- 顶层分段标签依次为“监视 / 产测 / 音频 / MCU 升级 / 升级”；`page_mcu` 与 `page_upgrade` 首次切换时才构建，且只构建一次。证据：`tools/joytool/serial_page.py:616-651`、`tools/joytool/serial_page.py:653-719`。
- “升级”页内部另有“升级工具”导航，目前只有“US673 固件升级”一项；工具页通过 pack/forget 切换。证据：`tools/joytool/serial_page.py:3410-3487`。

### 2.2 MCU 升级页

布局为上下 Splitter，初始比例 0.33，最小高度分别 200/220；上卡只按内容高度铺开，下卡占满剩余空间。证据：`tools/joytool/serial_page.py:4046-4062`、`tools/joytool/serial_page.py:4119-4121`。

| 区域 | 控件、初始文字/状态 | 行为与证据 |
|---|---|---|
| 上卡标题 | “MCU 串口 (第二路独立串口)” | 标题在左，端口状态在右；`tools/joytool/serial_page.py:4063-4071` |
| 端口状态 | 初始“未打开” | 打开后显示“已打开 {port} @ {baud}”，关闭恢复“未打开”；`tools/joytool/serial_page.py:4067-4071`、`tools/joytool/serial_page.py:4246-4249`、`tools/joytool/serial_page.py:4253-4267` |
| 端口 | 只读 Combobox，宽 14 | 列出全部串口；仅在当前为空时自动选第一项；`tools/joytool/serial_page.py:4073-4081`、`tools/joytool/serial_page.py:4213-4218` |
| 刷新 | 按钮“刷新” | 重新枚举第二路串口；`tools/joytool/serial_page.py:4080-4081`、`tools/joytool/serial_page.py:4213-4218` |
| 波特率 | 可编辑 Combobox，默认 115200 | 候选 115200/230400/460800/921600/1000000；非整数回退 115200；`tools/joytool/serial_page.py:4082-4087`、`tools/joytool/serial_page.py:4231-4234` |
| 打开/关闭 | 初始“打开串口” | 打开后立即自动开始接收，无“开始接收”按钮；打开后文字变“关闭串口”；`tools/joytool/serial_page.py:4088-4091`、`tools/joytool/serial_page.py:4220-4251` |
| 停止 | “停止接收”，初始禁用 | 开始接收时启用；其语义是停止接收并关闭串口；`tools/joytool/serial_page.py:4092-4095`、`tools/joytool/serial_page.py:4318-4325`、`tools/joytool/serial_page.py:4327-4330` |
| 异常模拟 | 标题“异常模拟”，六个按钮按两行三列排列，初始全禁用 | 收到进入 XMODEM 阶段的 `FAULT:on` 后统一启用；完成/关闭后统一禁用并清故障；`tools/joytool/serial_page.py:4097-4117`、`tools/joytool/serial_page.py:4336-4357` |
| 故障 1 | “CAN 中止” | `tools/joytool/serial_page.py:4102-4104` |
| 故障 2 | “丢 ACK 至超时”/“恢复 ACK” | 可切换的持续故障；`tools/joytool/serial_page.py:4104`、`tools/joytool/serial_page.py:4170-4178` |
| 故障 3 | “MCU 重启/PID 干扰” | 一次性触发后进入持续 reboot_mode；`tools/joytool/serial_page.py:4105`、`tools/joytool/serial_page.py:4180-4182`、`tools/joytool/serial_page.py:4466-4475` |
| 故障 4 | “EOT 首次 NACK” | 一次性故障，并清除持续 EOT 不 ACK；`tools/joytool/serial_page.py:4106`、`tools/joytool/serial_page.py:4184-4188` |
| 故障 5 | “EOT 不 ACK”/“恢复 EOT ACK” | 可切换的持续故障，与故障 4 互斥；`tools/joytool/serial_page.py:4107`、`tools/joytool/serial_page.py:4190-4199` |
| 故障 6 | “下一包 NACK” | 一次性故障；`tools/joytool/serial_page.py:4108`、`tools/joytool/serial_page.py:4201-4203` |
| 日志标题 | “XModem 接收日志” | `tools/joytool/serial_page.py:4122-4128` |
| 日志目录 | “打开 logs 目录” | 创建目录后用 Windows `os.startfile` 打开；`tools/joytool/serial_page.py:4129-4130`、`tools/joytool/serial_page.py:4272-4278` |
| 进度 | 0..100 Progressbar | 每帧按成功包数刷新；成功强制 100；`tools/joytool/serial_page.py:4132-4141`、`tools/joytool/serial_page.py:2793-2813`、`tools/joytool/serial_page.py:4358-4360` |
| 状态 | 初始“就绪  (0 包 / 0 字节)” | 开始为“等待 ESP32 发起 OTA…  (0 包 / 0 字节)”；传输、完成、中止文案见第 8.1 节；`tools/joytool/serial_page.py:4138-4141`、`tools/joytool/serial_page.py:4320-4324` |
| 接收日志 | 只读、自动换行 Text + SlimScrollbar | 标签 ok/warn/err/mon 分别使用 I/W/E/MON 颜色；主题切换同步刷新；`tools/joytool/serial_page.py:4143-4162`、`tools/joytool/serial_page.py:2416-2427` |

### 2.3 US673 固件升级页

外层 Splitter 初始比例 0.12，最小高度 72/260；导航区与详情区分离。证据：`tools/joytool/serial_page.py:3418-3421`。

| 区域 | 控件、初始文字/状态 | 行为与证据 |
|---|---|---|
| 工具导航 | “升级工具” + Chip“US673 固件升级” | `tools/joytool/serial_page.py:3436-3455` |
| 标题 | “US673 固件升级” | `tools/joytool/serial_page.py:3501-3512` |
| 前置提示 | “需先在『监视』页连接 ESP32” | 警告色；`tools/joytool/serial_page.py:3513-3516` |
| 说明 | “选 *_ota.bin，经 ESP32 原生USB 透传直连 US673 烧录 (CIAS OTA)” | `tools/joytool/serial_page.py:3517-3521` |
| 文件选择 | “选择固件” | 文件过滤器依次为 `*_ota.bin`、`*.bin`、全部文件；选择后只显示 basename；`tools/joytool/serial_page.py:3531`、`tools/joytool/serial_page.py:3629-3635` |
| 文件名 | 初始“(未选择 *_ota.bin)” | 文件选择后更新；运行期间该按钮和标签未被禁用，worker 使用启动时传入的旧路径；`tools/joytool/serial_page.py:3538-3542`、`tools/joytool/serial_page.py:3652-3659` |
| 开始 | “开始升级” | 运行中禁用，结束恢复；`tools/joytool/serial_page.py:3535-3537`、`tools/joytool/serial_page.py:3652-3659`、`tools/joytool/serial_page.py:3621-3627` |
| 取消 | “取消”，初始禁用 | 运行中启用；只置取消 Event，不立即复位控件；`tools/joytool/serial_page.py:3532-3534`、`tools/joytool/serial_page.py:3661-3664` |
| 进度标题 | “PC→US673” | `tools/joytool/serial_page.py:3544-3548` |
| 进度 | 0..100 Progressbar，初始每次启动归 0 | 每包 ACK 后更新，成功置 100；`tools/joytool/serial_page.py:3549-3551`、`tools/joytool/serial_page.py:3658`、`tools/joytool/serial_page.py:3779-3780`、`tools/joytool/serial_page.py:3786-3788` |
| 状态 | 初始“就绪” | 每条 worker status 同时写此 Label 和监视日志 `>> US673: ...`；`tools/joytool/serial_page.py:3553-3557`、`tools/joytool/serial_page.py:3614-3620` |
| 完成提示 | “完成后 US673 自动重启；若 30 秒内未重启，请断电重连后再核对版本号。” | `tools/joytool/serial_page.py:3559-3565` |

### 2.4 跨页互斥与退出

- US673 启动时拒绝重复启动、编译/烧录、产测、未连接、文件不存在；启动后禁用开始、编译/烧录和主连接按钮，结束恢复。`tools/joytool/serial_page.py:3637-3659`、`tools/joytool/serial_page.py:3621-3627`。
- 通用 `_tx` 在 US673 或产测运行时拒绝其他发送；循环线程没有被 US673 启动主动停止，但其 `_tx` 会持续返回 False。`tools/joytool/serial_page.py:3270-3291`、`tools/joytool/serial_page.py:3960-3978`。
- 编译/烧录入口反向拒绝 US673 运行；产测入口也拒绝 US673。`tools/joytool/serial_page.py:3097-3108`、`tools/joytool/serial_page.py:4958-4963`。
- 录音控制入口拒绝产测、工具、US673、桥接或 MCU worker 任一活动。`tools/joytool/serial_page.py:1782-1818`。
- 页面 shutdown 设置 XModem cancel、关闭第二路串口，再停止主监视；当前 shutdown 没有对应的 `_lota_cancel.set()`。`tools/joytool/serial_page.py:3067-3084`。

## 3. MCU：独立串口、文件与 AT 握手

### 3.1 串口与输出文件

- 第二路 pyserial 参数：用户选端口和波特率，`timeout=0.2s`，`dtr=False`，`rts=False`，其余使用 pyserial 默认；打开成功才赋给 `_xser` 并启动 worker。`tools/joytool/serial_page.py:4226-4251`。
- ESP32 对端固定 UART1、115200、8 数据位、无校验、1 停止位、无流控，TX=GPIO11、RX=GPIO12；UART RX/TX 缓冲均 4096。`components/driver/drv_at_uart/src/drv_at_uart.c:84-92`、`components/driver/drv_at_uart/src/drv_at_uart.c:1513-1537`。
- 每次开始在程序目录 `logs/mcu_fw_YYYYMMDD_HHMMSS.bin` 新建二进制文件；失败/中止也保留已写部分。`tools/joytool/serial_page.py:4295-4306`、`tools/joytool/serial_page.py:4408-4414`。
- 开始时清零 bytes/pkts/bad/last_id/fw_size/total_pkts/block，清取消和六个故障，代际加一，进度归 0。`tools/joytool/serial_page.py:4307-4325`。

### 3.2 AT 帧格式与命令字

AT 帧固定为 9 字节开销，以下偏移均相对帧首；PC 构造与固件构造完全一致。

| 偏移 | 字段 | 字节序/值 | 证据 |
|---|---|---|---|
| 0..1 | 帧头 | `41 54`（“AT”） | `components/driver/drv_at_uart/src/drv_at_uart.c:93-99`；`components/driver/drv_at_uart/src/drv_at_uart.c:266-277` |
| 2..3 | 协议版本 | 大端 `00 01` | 同上 |
| 4..5 | action ID | 大端 u16 | 同上 |
| 6..7 | payload 长度 | 大端 u16 | 同上 |
| 8.. | payload | 0..N 字节 | `components/driver/drv_at_uart/src/drv_at_uart.c:278-284` |
| 8+N | checksum | 前面全部字节累加和低 8 位 | `tools/joytool/serial_page.py:4393-4401`；`components/driver/drv_at_uart/src/drv_at_uart.c:182-199`、`components/driver/drv_at_uart/src/drv_at_uart.c:292-319` |

| 命令 | 方向 | payload 与语义 | 证据 |
|---|---|---|---|
| 0801 WRITE_OTA_START | ESP32 → PC | 通知镜像可升级；描述段布局见 3.3 | `components/service/svc_at_uart/include/at_cmd_ids.h:94-98`；`components/service/svc_iot_cloud/src/iot_xmodem_ota.c:840-874` |
| 8801 WRITE_OTA_START_RSP | PC → ESP32 | PC 固定回 `[00]` 表示接受；ESP32 将 0 视为 accepted，非 0 视为 busy，400ms 无响应为 timeout | `tools/joytool/serial_page.py:4562-4574`；`components/service/svc_iot_cloud/src/iot_xmodem_ota.c:49-52`、`components/service/svc_iot_cloud/src/iot_xmodem_ota.c:811-833` |
| 0802 READ_OTA_START | PC → ESP32 | PC 发空 payload；ESP32 只用首字节（若存在）记录 ver_len，不校验内容 | `tools/joytool/serial_page.py:4484-4488`；`components/service/svc_iot_cloud/src/iot_xmodem_ota.c:1325-1349` |
| 8802 READ_OTA_START_RSP | ESP32 → PC | 成功为 `[01] + 镜像描述段`；失败只回 `[00]` | `components/service/svc_iot_cloud/src/iot_xmodem_ota.c:1149-1170`、`components/service/svc_iot_cloud/src/iot_xmodem_ota.c:1263-1287` |
| 0105 READ_PID_REQ | PC → ESP32，故障注入 | payload `[06]`，仅用于制造非 XMODEM 控制字节，不写身份 | `tools/joytool/serial_page.py:4472-4475`；命令定义 `components/service/svc_at_uart/include/at_cmd_ids.h:19-22` |

### 3.3 镜像描述段布局

0801 的 payload 直接从 offset 0 放描述段；8802 成功响应在 offset 0 先放状态 1，再从 offset 1 放同一个描述段。

| 相对描述段偏移 | 字段 | 格式 | 证据 |
|---|---|---|---|
| 0..3 | fireware_size | 大端 u32 | `components/service/svc_iot_cloud/src/iot_xmodem_ota.c:54-61`、`components/service/svc_iot_cloud/src/iot_xmodem_ota.c:940-955` |
| 4 | ver_len | u8，版本有效长度，最大 32 | 同上；版本数组上限 `components/service/svc_iot_cloud/include/iot_ota.h:17-34` |
| 5.. | version | ver_len 字节，不含强制 NUL | `components/service/svc_iot_cloud/src/iot_xmodem_ota.c:947-951` |
| 5+ver_len .. 8+ver_len | crc32 | 大端 u32；流式启动时填 0 | `components/service/svc_iot_cloud/src/iot_xmodem_ota.c:952`；`components/service/svc_iot_cloud/src/iot_xmodem_ota.c:1074-1084` |
| 9+ver_len .. 40+ver_len | md5 | 固定 32 字节 ASCII 十六进制区域 | `components/service/svc_iot_cloud/src/iot_xmodem_ota.c:953-954`；长度 `components/service/svc_iot_cloud/include/iot_ota.h:22` |

**PC 实际消费量**：0801 仅取前四字节 size；不足四字节按 0。PC 不解析 version/crc32/md5，不计算或比对 CRC32/MD5；0802 响应的 payload[0] 也不检查，任何 aid=8802 且 hs>=1 都被当成握手完成，包括失败响应 `[00]`。证据：`tools/joytool/serial_page.py:4562-4586`。完成后只提示用外部 SHA-256 工具对比，并没有内部摘要验证。`tools/joytool/serial_page.py:4358-4364`。

ESP32 的本地路径会实际计算 CRC32；流式下载可在完整下载时验证云端 MD5，失败则中止供数。`components/service/svc_iot_cloud/src/iot_msg.c:628-643`；`components/service/svc_iot_cloud/src/iot_xmodem_ota.c:598-635`。CRC32 算法为反射多项式 `0xEDB88320`、初值/末异或 `0xFFFFFFFF`，不要与 XMODEM-CRC16 混淆。`components/net/xmodem/xmodem.c:39-50`、`components/net/xmodem/xmodem.c:53-106`。

### 3.4 PC 握手状态机与实际边界

1. worker 初始 `phase="at"`、`hs=0`、`started=False`，`idle_deadline=now+60s`，等待 0801。`tools/joytool/serial_page.py:4416-4430`。
2. AT 搜索要求完整签名、版本、长度和 8 位 checksum；PC 通用扫描器接受 payload <=512，未收齐保留等待，无可信帧时只留末尾最多四字节供跨读拼接。`tools/joytool/serial_page.py:2713-2736`、`tools/joytool/serial_page.py:4521-4560`。固件接收端另有限制 payload <=500。`components/driver/drv_at_uart/include/drv_at_uart.h:16`、`components/driver/drv_at_uart/src/drv_at_uart.c:573-613`。
3. 收到首个 0801 后，按 128B 暂估总包数，回 8801 `[00]`，置 `hs=1`，重启 60s deadline；之后每 0.5s 发一次空 0802。`tools/joytool/serial_page.py:4562-4574`、`tools/joytool/serial_page.py:4484-4488`。
4. 收到 8802 后，不检查状态或描述段，置 `hs=3`、`phase="xm"`，重启 60s deadline，启用六个故障按钮，开始每 1s 发 `C`。`tools/joytool/serial_page.py:4575-4584`、`tools/joytool/serial_page.py:4476-4483`。
5. 非预期 aid 只记 `!! 握手阶段收到未预期 aid=0x....` 并继续。`tools/joytool/serial_page.py:4585-4586`。
6. 未开始传输时超过 deadline：在 `phase="xm"` 分支可能先报“等待 ESP32 超时 (未收到 XMODEM 首包)”；通用检查报“等待 ESP32 超时 (无 OTA 请求)”，随后失败收尾。`tools/joytool/serial_page.py:4476-4491`。
7. **现状警戒：注释所列 `hs=2` 从未赋值。** 全函数只有 `hs=0` 初始化、`hs=1` 和 `hs=3` 三处赋值，因此 `if hs >= 2` 的“未收 8802、直接从 SOH/STX 判别并切 XMODEM”备用分支在当前状态机不可达。证据：赋值 `tools/joytool/serial_page.py:4418-4430`、`tools/joytool/serial_page.py:4572`、`tools/joytool/serial_page.py:4578`；备用分支 `tools/joytool/serial_page.py:4532-4551`。

### 3.5 ESP32 本地/流式选择及握手失败路径

- `fireware_size <= 1MiB` 走本地文件和 128B 块；`> 1MiB` 走流式和 1024B 块。阈值与分派：`components/service/svc_iot_cloud/include/iot_xmodem_ota.h:13-20`、`components/service/svc_iot_cloud/src/iot_msg.c:323-337`；块大小：`components/service/svc_iot_cloud/src/iot_xmodem_ota.c:72-85`、`components/service/svc_iot_cloud/src/iot_xmodem_ota.c:1253-1255`。
- 0801 入队失败、400ms 未接受或回非 0，会终止本次会话；流式还取消下载。`components/service/svc_iot_cloud/src/iot_xmodem_ota.c:790-833`、`components/service/svc_iot_cloud/src/iot_xmodem_ota.c:863-874`。
- 0802 到来时，流式会话的重复请求在提交前直接忽略；成功响应发出后准备并提交 XMODEM。`components/service/svc_iot_cloud/src/iot_xmodem_ota.c:1203-1234`。
- 本地缺少已存参数、CRC32 计算失败、文件打开/发送器准备失败、成功响应发送失败、流式准备失败，均回 8802 `[00]` 并结束；本地响应失败还撤销已准备发送器。`components/service/svc_iot_cloud/src/iot_xmodem_ota.c:1149-1158`、`components/service/svc_iot_cloud/src/iot_xmodem_ota.c:1182-1200`、`components/service/svc_iot_cloud/src/iot_xmodem_ota.c:1237-1315`。
- 声学测试占用链路时，本地 0801 直接拒绝，0802 回失败。`components/service/svc_iot_cloud/src/iot_xmodem_ota.c:848-852`、`components/service/svc_iot_cloud/src/iot_xmodem_ota.c:1325-1335`。
- 流式下载完成但主机 30s 未请求，或下载失败，会话会中止。`components/service/svc_iot_cloud/src/iot_xmodem_ota.c:75-80`、`components/service/svc_iot_cloud/src/iot_xmodem_ota.c:700-739`。

## 4. MCU：XMODEM-CRC 线协议

### 4.1 控制字与帧几何

| 名称 | 值 | 用途 | 证据 |
|---|---:|---|---|
| SOH | 01 | 128B 数据块帧头 | `components/net/xmodem/xmodem.h:6-19` |
| STX | 02 | 1024B XMODEM-1K 帧头 | 同上 |
| EOT | 04 | 发送方结束 | 同上 |
| ACK | 06 | 接收方确认数据块或 EOT | 同上 |
| NACK | 15 | 接收方要求重发数据块或 EOT | 同上 |
| ETB | 17 | 发送器保留的块结束控制字，当前正常流程不使用 | `components/net/xmodem/xmodem.h:12`；`components/net/xmodem/xmodem_transmitter.c:324-339` |
| CAN | 18 | 中止；ESP32 中止时连续发两个，PC 收到单个即失败 | `components/net/xmodem/xmodem_transmitter.c:130-135`；`tools/joytool/serial_page.py:4612-4617` |
| CTRL_Z | 1A | 末块填充 | `components/net/xmodem/xmodem.h:14`；`components/driver/drv_at_uart/src/drv_at_uart.c:749-754` |
| C / CRC16 | 43 | 接收方请求 CRC 模式启动 | `components/net/xmodem/xmodem.h:15`；`components/net/xmodem/xmodem_transmitter.c:166-183` |

数据帧格式：

```text
SOH  | id | (0xFF-id) | 128B data  | crc_hi | crc_lo    = 133B
STX  | id | (0xFF-id) | 1024B data | crc_hi | crc_lo    = 1029B
```

证据：`tools/joytool/serial_page.py:4389-4392`、`components/net/xmodem/xmodem_transmitter.c:203-224`。

### 4.2 CRC16 与末块

- XMODEM-CRC16：初值 `0000`，多项式 `1021`，无输入/输出反射、无最终异或，线上高字节先发。ESP32 逐位实现：`components/net/xmodem/xmodem.c:10-37`；PC 查表生成：`tools/joytool/serial_page.py:277-285`；PC 计算：`tools/joytool/serial_page.py:4737-4745`。
- PC 先验证 `id_complement == (0xFF-id)&0xFF`，再重算 CRC；两者任一失败都增加 bad、记日志并 NACK，不写文件。`tools/joytool/serial_page.py:4641-4662`。
- 文件源和流式源都把末块补 CTRL_Z；发送长度先向上对齐整块，避免整除时额外发送全填充块。`components/driver/drv_at_uart/src/drv_at_uart.c:722-755`、`components/driver/drv_at_uart/src/drv_at_uart.c:798-802`、`components/driver/drv_at_uart/src/drv_at_uart.c:840-845`；流式补齐 `components/service/svc_iot_cloud/src/iot_xmodem_ota.c:348-355`。
- PC 按 0801 声明的实际 size 截断末块；size=0 未知时把整 payload 写盘。若声明大小已经全部收完，后续新包只 ACK，不写、不计包。`tools/joytool/serial_page.py:4695-4708`。

### 4.3 包序号、重复包与进度

- ESP32 首包 id=1，ACK 后 `FF -> 01`，跳过 00；payload_pos 按块长推进。`components/net/xmodem/xmodem_transmitter.c:62-82`、`components/net/xmodem/xmodem_transmitter.c:137-143`。
- PC 第一个有效包若不是 1，仅警告仍以它为基准；之后只接受 last_id+1，回绕同样 `FF -> 01`。重复 last_id 只 ACK、不写、不增加成功包数；跳号增加 bad 并 NACK。`tools/joytool/serial_page.py:4670-4693`、`tools/joytool/serial_page.py:4695-4723`。
- PC 收满任意 SOH/STX 帧后才置 `started=True`，即使随后 CRC 失败也算开始；块长变化会重算总包数。`tools/joytool/serial_page.py:4622-4640`。
- 总包数初始为 `ceil(size/128)`，首包后改为 `ceil(size/实际块长)`；size=0 时只显示包数/字节，无百分比。`tools/joytool/serial_page.py:4564-4567`、`tools/joytool/serial_page.py:4631-4640`、`tools/joytool/serial_page.py:2801-2813`。

### 4.4 ESP32 发送器全部状态语义

状态枚举定义：`components/net/xmodem/xmodem_transmitter.h:7-25`。下表“终止”指随后由 UART 接收任务退出 XMODEM 并回调成功/失败，见 `components/driver/drv_at_uart/src/drv_at_uart.c:931-951`。

| 状态 | 实际迁移、超时与异常 | 证据 |
|---|---|---|
| INITIAL | 重置 id=1、offset=0、各重试计数和 late ACK，进入 WAIT_FOR_C | `components/net/xmodem/xmodem_transmitter.c:156-165` |
| WAIT_FOR_C | 60s 未收到 C 则双 CAN 终止；收到其他启动字节也终止；只有 C 进入 WRITE_BLOCK | `components/net/xmodem/xmodem_transmitter.c:166-185` |
| WRITE_BLOCK | 先处理可能的 late ACK；除 C/NACK 外的输入会终止。块源 PENDING 则等，ERROR 则终止；组帧发送成功后进入 WAIT_FOR_C_ACK；整个状态超过 60s 终止 | `components/net/xmodem/xmodem_transmitter.c:186-232` |
| WAIT_FOR_C_ACK | 6s 无 ACK 则允许 late ACK 并进 WRITE_BLOCK_FAILED；ACK 推进；NACK 直接重试；其他字节双 CAN 终止 | `components/net/xmodem/xmodem_transmitter.c:236-258` |
| WRITE_BLOCK_FAILED | 重试计数已达 5 则双 CAN 终止，否则计数加一并回 WRITE_BLOCK；首发加五次重发共最多六次块发送 | `components/net/xmodem/xmodem_transmitter.c:8-14`、`components/net/xmodem/xmodem_transmitter.c:259-267` |
| ABOUT_TRANSFER | 失败终止状态，保持不动，由外层识别 | `components/net/xmodem/xmodem_transmitter.c:268-269`；`components/driver/drv_at_uart/src/drv_at_uart.c:937-950` |
| C_ACK_RECEIVED | 已发位置达到对齐后大小则 WRITE_EOT，否则清块重试计数并发下一块 | `components/net/xmodem/xmodem_transmitter.c:270-278` |
| COMPLETE | 成功终止状态，保持不动，由外层识别 | `components/net/xmodem/xmodem_transmitter.c:340-341`；`components/driver/drv_at_uart/src/drv_at_uart.c:937-950` |
| WRITE_EOT | 发 EOT；写成功进入 WAIT_FOR_EOT_ACK，写失败超过五次则终止，否则增加计数后下轮再写 | `components/net/xmodem/xmodem_transmitter.c:279-290` |
| WAIT_FOR_EOT_ACK | 10s 超时或 NACK 都重发 EOT，达到五次重试后双 CAN；ACK 进入 COMPLETE；其他字节双 CAN | `components/net/xmodem/xmodem_transmitter.c:291-320` |
| WRITE_BLOCK_TIMEOUT / TIMEOUT_EOT | 进入即双 CAN；当前正常迁移没有主动赋值这两个状态 | `components/net/xmodem/xmodem_transmitter.c:233-235`、`components/net/xmodem/xmodem_transmitter.c:321-323` |
| WRITE_ETB | 发 ETB，写成功进入 WAIT_FOR_ETB_ACK；当前正常成功流程走 EOT，不走 ETB | `components/net/xmodem/xmodem_transmitter.c:324-331` |
| WAIT_FOR_ETB_ACK | 枚举存在但没有对应 case，若到达会落 default 并双 CAN | `components/net/xmodem/xmodem_transmitter.h:20-24`；`components/net/xmodem/xmodem_transmitter.c:340-347` |
| TIMEOUT_ETB | 保留分支：按 write_block_retries 判断，增加 write_etb_retries 后重写 ETB，或标 COMPLETE；正常流程不到达 | `components/net/xmodem/xmodem_transmitter.c:332-339` |
| UNKNOWN / default | 双 CAN 终止 | `components/net/xmodem/xmodem_transmitter.c:342-347` |

**late ACK 细节**：数据 ACK 6s 超时后，下一次 WRITE_BLOCK 若先收到 ACK 且 `allow_late_ack=True`，直接接受上一块而不重发；真正重发前清除该标志。`components/net/xmodem/xmodem_transmitter.c:186-215`、`components/net/xmodem/xmodem_transmitter.c:236-265`。

**流式重发保证**：流式源保存最近一块副本，NACK/ACK 超时请求同 offset 时必须复用副本，不能从环形缓冲取新数据。`components/service/svc_iot_cloud/src/iot_xmodem_ota.c:87-113`、`components/service/svc_iot_cloud/src/iot_xmodem_ota.c:268-275`、`components/service/svc_iot_cloud/src/iot_xmodem_ota.c:305-355`。

### 4.5 传输模式进入与退出

- 成功 8802 发出后，ESP32 等 UART TX 完、清空 RX，再切 `AT_UART_MODE_XMODEM`；此后 UART1 不再走 AT 分帧，接收任务每 10ms 推进发送器。`components/driver/drv_at_uart/src/drv_at_uart.c:1433-1450`、`components/driver/drv_at_uart/src/drv_at_uart.c:988-1022`。
- XMODEM 期间新 AT 发送请求在入队处拒绝，已漏入队列的命令以空响应取消。`components/driver/drv_at_uart/src/drv_at_uart.c:1167-1177`、`components/driver/drv_at_uart/src/drv_at_uart.c:1192-1205`。
- COMPLETE/ABOUT_TRANSFER 后清 UART 输入、销毁发送器、恢复 AT 模式，再回调 `on_xmodem_done(success)`。`components/driver/drv_at_uart/src/drv_at_uart.c:865-898`、`components/driver/drv_at_uart/src/drv_at_uart.c:931-951`。
- 云端结果：成功上报 SUCCESS/100，失败上报 WRITE_FLASH_FAILED，并发 MCU OTA 结束事件、取消流式会话。`components/service/svc_iot_cloud/src/iot_xmodem_ota.c:1360-1385`。

## 5. MCU：PC 接收循环、故障注入与代际

### 5.1 接收循环正常路径

1. 每轮先处理 CAN/PID 故障、启动节拍和 deadline，再用 `in_waiting` 读取当前全部字节；空闲时 `read(1)` 短阻塞。`tools/joytool/serial_page.py:4454-4507`。
2. 每批 RX 记录原始预览：格式 `RX<{len}B> {前16字节HEX}{…}`；未开始每批一条，开始后每 1s 最多一条。`tools/joytool/serial_page.py:4507-4516`。
3. XMODEM 阶段必须 `while buf` 而非等满整帧，因为 EOT/CAN 是单字节。未知帧头每次丢一字节重新对齐，不增加 bad、不记日志。`tools/joytool/serial_page.py:4589-4624`。
4. 有效数据包写文件、增加 bytes/pkts，然后经 `send_data_ack()` 回 ACK；重复包只走 ACK。`tools/joytool/serial_page.py:4695-4723`。
5. EOT 默认回 ACK，发 `STAT:完成 ...`，`DONE:ok`，关闭文件并返回。单个 CAN 即 `DONE:fail`。`tools/joytool/serial_page.py:4593-4617`。
6. 已开始传输后，只有“连续无数据”才启用 120s idle 超时；持续收到噪声会刷新 last_rx。超时报 `!! 传输中断 (120s 无数据)`。`tools/joytool/serial_page.py:4493-4507`；常量与断点续传余量 `tools/joytool/serial_page.py:50-53`。

### 5.2 六个故障注入的精确行为

| 故障 | PC 实际动作 | 对当前 ESP32 发送器的可预期结果 | 清除/恢复 | 证据 |
|---|---|---|---|---|
| CAN 中止 | 下一轮连续写两个 CAN，记录“故障注入：已发送双 CAN”，关文件并失败退出 | ESP32 在等 C/块 ACK/EOT ACK 时收到 CAN 都按非预期控制字双 CAN 中止 | 开始、关闭、完成时 reset | `tools/joytool/serial_page.py:4458-4465`；`components/net/xmodem/xmodem_transmitter.c:176-183`、`components/net/xmodem/xmodem_transmitter.c:248-256`、`components/net/xmodem/xmodem_transmitter.c:306-318` |
| 丢 ACK 至超时 | 所有数据 ACK 被吞，含重复包和“已超过声明大小”的包；每 1s 最多记一条丢弃日志；CRC/id/序号错误仍发 NACK | 每块 6s 超时后重发，最多五次重发，随后双 CAN；用户提前恢复 ACK 可让后续重发继续 | 再点“恢复 ACK”，或 reset | `tools/joytool/serial_page.py:4170-4178`、`tools/joytool/serial_page.py:4444-4452`；`components/net/xmodem/xmodem_transmitter.c:236-267` |
| MCU 重启/PID 干扰 | 清 RX buf，置 reboot_mode；每 0.5s 发 AT 0105 payload=06；此后收到的字节只预览，不进入解析，模式不会自行结束 | AT 帧首字节 41 是 XMODEM 非预期控制字，可触发双 CAN；PC 因丢弃后续 RX 不会消费后续 EOT/CAN，直至停止/超时 | 仅开始、关闭、完成时 reset；没有“自动恢复”按钮 | `tools/joytool/serial_page.py:4466-4475`、`tools/joytool/serial_page.py:4517-4519` |
| EOT 首次 NACK | 下一个 EOT 回 NACK，Event 随即清除；后续 EOT 正常 ACK | ESP32 重发 EOT；第二次被 ACK 则成功 | 触发一次即清；与持续 EOT 不 ACK 互斥 | `tools/joytool/serial_page.py:4184-4188`、`tools/joytool/serial_page.py:4595-4605`；`components/net/xmodem/xmodem_transmitter.c:306-314` |
| EOT 不 ACK | 每个 EOT 都吞 ACK，并继续循环；持续记录每条 EOT 丢弃日志 | 每 10s 重发 EOT，五次重试后双 CAN；若恢复，后续 EOT 可成功 | 再点“恢复 EOT ACK”，或 reset | `tools/joytool/serial_page.py:4190-4199`、`tools/joytool/serial_page.py:4602-4605`；`components/net/xmodem/xmodem_transmitter.c:291-320` |
| 下一包 NACK | 第一个通过 id 互补和 CRC 的包被 NACK，bad 加一，不写文件；序号检查之前执行，Event 随即清除 | ESP32 立即重发该块；重包再次通过后可继续 | 触发一次即清；无效 id/CRC 包走原生 NACK，不消耗此 Event | `tools/joytool/serial_page.py:4201-4203`、`tools/joytool/serial_page.py:4649-4668` |

六个 Event 和两个切换按钮文案在新一轮开始、关闭串口、DONE 后统一复位。`tools/joytool/serial_page.py:4205-4211`、`tools/joytool/serial_page.py:4267-4270`、`tools/joytool/serial_page.py:4352-4357`。

### 5.3 worker 代际与关闭语义

- 每次 `_xmodem_start` 都递增 `_xmodem_gen` 并把当前值传给 worker。`done(ok)` 只有 `my_gen == self._xmodem_gen` 才投递 DONE，防止快速“关闭→打开”后旧 worker 把新 worker UI 结束掉。`tools/joytool/serial_page.py:4314-4325`、`tools/joytool/serial_page.py:4386-4388`、`tools/joytool/serial_page.py:4403-4406`。
- **守卫只覆盖 DONE**：普通日志、STAT、FAULT:on 没有做代际判断，仍进入统一 XMSG 队列。`tools/joytool/serial_page.py:4332-4350`、`tools/joytool/serial_page.py:4403-4406`。
- 关闭串口先 set cancel，但不 join worker，随即 close、 `_xser=None`、 `_xmodem_running=False`；旧 worker 依靠串口异常或下一轮 cancel 退出。`tools/joytool/serial_page.py:4253-4270`。
- DONE 只结束接收，不关闭串口；端口仍显示已打开，停止和故障按钮禁用。再次接收需要关闭再打开。主动“停止接收/关闭串口”本身不发 CAN，对端只能按自己的 ACK/EOT 超时退出；只有 CAN 故障按钮会发双 CAN。`tools/joytool/serial_page.py:4253-4270`、`tools/joytool/serial_page.py:4352-4368`、`tools/joytool/serial_page.py:4458-4465`。

## 6. US673：桥接与 CIAS 帧

### 6.1 常量与命令字交叉确认

| 名称 | 值 | 方向/语义 | Python 证据 | ESP32 同协议证据 |
|---|---:|---|---|---|
| PT_ENTER_AID | 0F0B | PC→ESP32，进入原始透传，无 AT 响应 | `tools/joytool/serial_page.py:204-207` | `components/service/svc_at_uart/include/at_cmd_ids.h:117`；`components/service/svc_at_uart/src/at_factory.c:392-409` |
| CIAS_MAGIC | 5A5AA5A5 | 小端 u32，线上 `A5 A5 5A 5A` | `tools/joytool/serial_page.py:208` | `components/driver/drv_us673/include/drv_us673.h:96-99`；`components/driver/drv_us673/src/drv_us673_cias.c:67-71` |
| CIAS_VERSION | 0001 | 小端 u16，线上 `01 00` | `tools/joytool/serial_page.py:209` | `components/driver/drv_us673/src/drv_us673_cias.c:40-42`、`components/driver/drv_us673/src/drv_us673_cias.c:246-256` |
| CIAS_DEF_FILL | 12345678 | 小端 u32，普通/OTA 帧 fill | `tools/joytool/serial_page.py:210` | `components/driver/drv_us673/include/drv_us673.h:128-131`；`components/driver/drv_us673/src/drv_us673_cias.c:356-364` |
| OTA_START | 0501 | PC→US673 开始；US673→PC 同命令确认 | `tools/joytool/serial_page.py:212` | `components/driver/drv_us673/include/drv_us673.h:189-194`；`components/service/svc_iot_cloud/src/iot_us673_ota.c:501-535` |
| OTA_DATA | 0502 | PC→US673 数据帧 | `tools/joytool/serial_page.py:213` | `components/driver/drv_us673/include/drv_us673.h:192-194`；`components/service/svc_iot_cloud/src/iot_us673_ota.c:358-381` |
| OTA_SUCCESS | 0503 | US673→PC 最终成功 | `tools/joytool/serial_page.py:214`（变量名沿用 SUCESS 拼写） | `components/driver/drv_us673/include/drv_us673.h:194`；`components/service/svc_iot_cloud/src/iot_us673_ota.c:538-563` |
| OTA_FAIL | 050F | US673→PC 失败 | `tools/joytool/serial_page.py:215` | `components/driver/drv_us673/include/drv_us673.h:197`；`components/service/svc_iot_cloud/src/iot_us673_ota.c:343-348` |
| OTA_CHECKSUM_ERROR | 0513 | US673→PC 数据校验错，重发当前包 | `tools/joytool/serial_page.py:216` | `components/driver/drv_us673/include/drv_us673.h:198`；`components/service/svc_iot_cloud/src/iot_us673_ota.c:332-342` |
| OTA_DATA_OK | 0514 | US673→PC 数据 ACK，可带确认序号 | `tools/joytool/serial_page.py:217` | `components/driver/drv_us673/include/drv_us673.h:199-200`；`components/service/svc_iot_cloud/src/iot_us673_ota.c:299-330` |
| OTA_DATA_FINISH | 0515 | PC→US673 数据发完 | `tools/joytool/serial_page.py:218` | `components/driver/drv_us673/include/drv_us673.h:201`；`components/service/svc_iot_cloud/src/iot_us673_ota.c:538-547` |
| PT_PKT_SIZE | 1020B | 每帧有效固件数据；另有 4B seq，总 payload <=1024 | `tools/joytool/serial_page.py:219` | `components/service/svc_iot_cloud/src/iot_us673_ota.c:42-51`；线协议上限 `components/driver/drv_us673/include/drv_us673.h:25-28` |
| PT_RESP_TIMEOUT | 5s | START/每包响应超时 | `tools/joytool/serial_page.py:220` | `components/service/svc_iot_cloud/src/iot_us673_ota.c:44-49` |
| PT_FINISH_TIMEOUT | 120s | DATA_FINISH 后等待最终结果 | `tools/joytool/serial_page.py:221` | `components/service/svc_iot_cloud/src/iot_us673_ota.c:48-49` |
| PT_MAX_RETRY | 100 | 每包 for-range 总发送次数上限 | `tools/joytool/serial_page.py:222` | `components/service/svc_iot_cloud/src/iot_us673_ota.c:44-45`、`components/service/svc_iot_cloud/src/iot_us673_ota.c:425-448` |
| PT_MAX_SIZE | 2MiB | PC 本地文件上限 | `tools/joytool/serial_page.py:223`、`tools/joytool/serial_page.py:3711-3713` | 这是 PC 工具检查，不是从 ESP32 源码推出的 US673 硬件上限 |
| PT_EXIT_MAGIC | `5E 71 3D B0 0B E1 17 99` | 收尾退出桥接并重启 ESP32 | `tools/joytool/serial_page.py:224-226` | `components/driver/drv_us673/src/drv_us673.c:103-111`；`components/driver/drv_us673/src/drv_us673_cias.c:485-500` |

### 6.2 进入桥接的 AT 帧和双向链路

- 进入命令使用与 MCU 相同的 AT 帧格式：无 payload 的 0F0B，checksum 为全部前置字节累加和低 8 位。`tools/joytool/serial_page.py:3567-3574`。
- ESP32 的 AT 服务按高字节 0F 分发到工厂表，0F0B 映射 `handle_passthrough`。`components/service/svc_at_uart/src/at_uart_service.c:84-102`；`components/service/svc_at_uart/src/at_factory.c:55-67`。
- handler 忽略 payload/len，声学录音模式活动时只记警告并拒绝；正常情况下不发送 AT 响应。`components/service/svc_at_uart/src/at_factory.c:392-409`。
- 驱动在 TX 锁内再次拒绝：已桥接、US673 OTA 正在运行、正在跨模式切换、录音测试已预约；TX 锁不存在也无法进入。`components/driver/drv_us673/src/drv_us673_cias.c:457-470`。
- 成功进入后，ESP32 关闭全部 ESP 日志并替换 vprintf 为丢弃函数，初始化活动时间/退出匹配，置 bridge active，清空待发 CIAS 队列。`components/driver/drv_us673/src/drv_us673_cias.c:434-483`。
- USB→US673：USB RX 任务检测 raw_active 后直接调用 raw_sink，不再 AT 拼帧。`components/driver/drv_at_uart/src/drv_at_uart.c:1029-1068`；服务绑定 `components/service/svc_at_uart/src/at_uart_service.c:248-250`。
- US673→USB：CIAS RX 任务在桥接时不分帧，把原始字节交给 host sink，最终 `usb_serial_jtag_write_bytes(..., 100ms)`。`components/driver/drv_us673/src/drv_us673_cias.c:997-1017`、`components/driver/drv_us673/src/drv_us673_cias.c:1114-1149`；`components/driver/drv_at_uart/src/drv_at_uart.c:1490-1497`。
- PC 写完 0F0B 后不等进入确认，清响应队列和组帧缓冲，立即切 `_passthru_active=True`，等待 0.3s 再发 OTA_START。`tools/joytool/serial_page.py:3715-3726`。因此，对端拒绝桥接没有直接错误回包，只能表现为后续 START 超时。

### 6.3 CIAS 帧头与 checksum

CIAS 固定头 16B，所有多字节字段小端；Python 的打包格式是 `<IHHHHI`，与 ESP32 packed `cias_head_t` 一致。

| 偏移 | 大小 | 字段 | 值/算法 | 证据 |
|---|---:|---|---|---|
| 0 | 4 | magic | `5A5AA5A5`，线上 A5 A5 5A 5A | `tools/joytool/serial_page.py:3576-3580`；`components/driver/drv_us673/include/drv_us673.h:203-214` |
| 4 | 2 | checksum | payload 每字节累加和 & FFFF；空 payload 为 0 | `tools/joytool/serial_page.py:3576-3580`；`components/driver/drv_us673/src/drv_us673_cias.c:132-149` |
| 6 | 2 | type/cmd | 0501/0502/0515 等 | 同上 |
| 8 | 2 | len | payload 字节数，OTA 最大 1024 | `components/driver/drv_us673/src/drv_us673_cias.c:222-231` |
| 10 | 2 | version | 0001 | `components/driver/drv_us673/src/drv_us673_cias.c:246-256` |
| 12 | 4 | fill_data | 普通/OTA 为 12345678 | `components/driver/drv_us673/src/drv_us673_cias.c:356-364` |
| 16 | N | payload | START=size LE32；DATA=seq LE32 + data；FINISH 空 | `tools/joytool/serial_page.py:3729-3737`、`tools/joytool/serial_page.py:3746-3754`、`tools/joytool/serial_page.py:3782-3785` |

ESP32 发送端只在 len>0 时显式写 checksum；发送结构体先零初始化，因此空帧 checksum 也是 0。`components/driver/drv_us673/src/drv_us673_cias.c:246-265`、`components/driver/drv_us673/src/drv_us673_cias.c:329-335`。

**注释冲突以代码为准**：`components/driver/drv_us673/include/drv_us673.h:208` 的“帧头与负载校验值”注释不准确；实际发送和接收代码均只对 payload 求和，见 `components/driver/drv_us673/src/drv_us673_cias.c:258-263`、`components/driver/drv_us673/src/drv_us673_cias.c:923-940`。

### 6.4 PC 的 CIAS 接收/重组行为

- 主 reader 在 `_passthru_active` 时把所有 RX 交 `_pt_feed_cias`，不走文本行或 AT 解复用。`tools/joytool/serial_page.py:2689-2692`。
- 按小端 magic 搜索；magic 前杂字节丢弃。找不到 magic 时只保留末尾三字节，防止四字节 magic 跨读。`tools/joytool/serial_page.py:3582-3595`。
- 头不足 16B 或整帧不足 16+len 时留待下轮。`tools/joytool/serial_page.py:3595-3603`。
- `dl>2048` 被视为假 magic，丢一个字节重新找；注释同时写“合法载荷 <=1024”。`tools/joytool/serial_page.py:3597-3600`。
- 只把 0501、0514、0503、050F、0513、0515 六类响应放入队列；0502 和其他命令被消费但不投递。`tools/joytool/serial_page.py:3604-3608`。
- **现状警戒：PC 解析器没有校验 CIAS checksum、version 或 fill。** 它解出这些字段时使用 `_` 丢弃，且接收门槛是 2048，不是 ESP32 的 1024。对照：Python `tools/joytool/serial_page.py:3597-3608`；ESP32 长度检查 `components/driver/drv_us673/src/drv_us673_cias.c:882-906`、checksum 检查 `components/driver/drv_us673/src/drv_us673_cias.c:923-943`。
- 主串口读异常时，reader 关闭并置空串口、退出 CIAS 模式、清缓冲，发 disconnected 事件后走重连。`tools/joytool/serial_page.py:2670-2686`。

## 7. US673：OTA 完整流程、重试、取消与退出

### 7.1 启动与文件检查

1. `_lota_start` 前置条件见 2.4；通过后置 running、清 cancel、禁用开始/工具/连接、进度归 0，启动 daemon worker。`tools/joytool/serial_page.py:3637-3659`。
2. worker 一次性读完整文件；读失败、空文件、超过 2MiB 都直接 `_pt_finish(False, ...)`。`tools/joytool/serial_page.py:3700-3713`。
3. 文件选择器只提供过滤，不在启动时强制 `_ota.bin` 后缀；启动只检查路径存在，worker 再检查内容和大小。`tools/joytool/serial_page.py:3629-3651`、`tools/joytool/serial_page.py:3700-3713`。

### 7.2 OTA_START

- 发 0F0B、切 CIAS、等 0.3s 后，状态为 `OTA_START size={size}`。`tools/joytool/serial_page.py:3715-3730`。
- 最多三次，每次 payload 为 size LE32，等待 5s；只接受响应 cmd=0501，不解释其 payload。其他响应或超时进入下一次。`tools/joytool/serial_page.py:3731-3743`。
- 每次迭代前检查取消；三次都未确认则报 `OTA_START 无响应 (桥接/US673 未就绪)`。确认后显示 `US673 确认 OTA_START, 传输中…`。`tools/joytool/serial_page.py:3732-3744`。
- ESP32 的另一路 CIAS 发送流程也只要求 0501 确认，响应 payload 仅用于诊断日志。`components/service/svc_iot_cloud/src/iot_us673_ota.c:501-535`。

### 7.3 OTA_DATA、ACK 序号与重试

- 总包数 `ceil(size/1020)`，seq 从 0 开始；每包 payload=`seq LE32 + 本包数据`，末包自然短于 1020，不补填充。`tools/joytool/serial_page.py:3746-3754`。
- 每个 seq 最多执行 100 次“发送 + 等 5s”，不是首次外加 100 次重试。超时、0513、以及未单独处理的其他响应都会进入下一次发送；050F 立即失败。`tools/joytool/serial_page.py:3755-3778`。
- 收到 0514 即认为当前包成功。若 ACK payload 至少四字节，解析 LE32 ack；ack 与当前 seq 不同就直接 `seq=ack`，随后仍标记成功，出内层循环后再 `seq += 1`。少于四字节也接受但不调整。`tools/joytool/serial_page.py:3764-3770`、`tools/joytool/serial_page.py:3779`。
- ACK 序号没有范围检查：可能向前或向后调整；外层以调整后的 seq 重新切片，若 seq>=total 则进入 FINISH。ESP32 同协议实现同样只按 ack_seq 校准，不做额外边界检查。`tools/joytool/serial_page.py:3746-3754`、`tools/joytool/serial_page.py:3764-3780`；`components/service/svc_iot_cloud/src/iot_us673_ota.c:299-320`。
- 100 次仍无 ACK，报 `seq={seq} 重试 100 次失败`；中途取消报“已取消”。`tools/joytool/serial_page.py:3756-3778`。
- 每包成功后进度为 `int(min(seq*1020,size)*100/size)`；只更新进度条，不逐包写监视日志。`tools/joytool/serial_page.py:3779-3780`、`tools/joytool/serial_page.py:3614-3620`。
- `_pt_send_cias` 写异常只发状态 `!! 发送失败: {e}`，不返回失败、不抛出；调用方随后仍等响应/重试。`tools/joytool/serial_page.py:3666-3670`。
- 队列只在进入桥接前排空一次；每包重试前不额外清队列。`_pt_wait_resp` 取队列中的第一条响应，不在等待函数内按期望命令过滤。`tools/joytool/serial_page.py:3722-3725`、`tools/joytool/serial_page.py:3672-3682`。

### 7.4 DATA_FINISH 与最终状态

- 全部包 ACK 后只发一次空 payload 0515，状态 `发送 DATA_FINISH, 等待 US673 校验…`，最多等 120s；没有 FINISH 重试循环。`tools/joytool/serial_page.py:3782-3785`。
- 仅 0503 算成功：进度 100，状态 `US673 升级成功! 设备将重启`，`_pt_finish(True, ...)`。其他命令或 None 都算失败，状态 `升级失败/超时 (resp={hex或None})`。`tools/joytool/serial_page.py:3785-3790`。
- **取消最终等待的文案**：`_pt_wait_resp` 遇 cancel 返回 None，FINISH 后没有再单独判断 cancel，因此显示“升级失败/超时 (resp=None)”，不是“已取消”。`tools/joytool/serial_page.py:3672-3682`、`tools/joytool/serial_page.py:3782-3790`。
- ESP32 同协议流程也只在 0503 时置成功，FINISH 超时和其他响应都失败。`components/service/svc_iot_cloud/src/iot_us673_ota.c:538-564`。

### 7.5 取消检查点与收尾

| 时机 | 实际行为 | 证据 |
|---|---|---|
| 点“取消” | running 时 set Event，并在监视日志写 `=== 请求取消 US673 升级 ===`；按钮不立即禁用；不发送任何 CIAS 取消命令 | `tools/joytool/serial_page.py:3661-3664`；退出时另发魔术字 `tools/joytool/serial_page.py:3684-3693` |
| 文件读取/大小检查 | 尚未检查 cancel，文件错误优先直接失败 | `tools/joytool/serial_page.py:3700-3713` |
| 进入桥接后的 0.3s sleep | 不响应 cancel；睡完后在 START 迭代检查 | `tools/joytool/serial_page.py:3722-3734` |
| 每个 START 尝试前、每个 DATA 包外层和内层尝试前 | 报“已取消”并统一收尾 | `tools/joytool/serial_page.py:3732-3735`、`tools/joytool/serial_page.py:3749-3752`、`tools/joytool/serial_page.py:3756-3759` |
| 等响应 | 每 0.1s 轮询，可提前返回 None | `tools/joytool/serial_page.py:3672-3682` |
| FINISH 后 | 按失败/超时收尾，见 7.4 | `tools/joytool/serial_page.py:3782-3790` |
| `_pt_finish` 内 3s 等重启 | 不可取消，完成后才投递 done | `tools/joytool/serial_page.py:3684-3698` |

`_pt_finish(ok,msg)` 对成功、失败、取消、文件错误、进入桥接失败、透传异常统一执行：

1. 只要 `self.ser and self.connected`，就尝试写 8B 退出魔术字；写异常静默吞掉。即使文件错误发生在进入桥接之前，也走同一写魔术字逻辑。`tools/joytool/serial_page.py:3684-3693`、`tools/joytool/serial_page.py:3700-3713`。
2. 先投递最终 status；若 CIAS 模式仍 active，等待 3s，再退出 CIAS、清缓冲；期间 reader 继续吞掉过渡期裸字节。`tools/joytool/serial_page.py:3693-3697`。
3. 投递 done：running=False，开始/工具/连接恢复，取消禁用，监视日志写 `=== US673 串口透传升级结束 (成功|失败/中止) ===`。`tools/joytool/serial_page.py:3621-3627`。
4. 当前 LOTA 没有与 XModem `_xmodem_gen` 对应的代际守卫。状态与 done 仅由 running/cancel/UI 事件管理，见 `tools/joytool/serial_page.py:511-517`、`tools/joytool/serial_page.py:3610-3627`。

### 7.6 ESP32 退出桥接与 30s 看门狗

- PC→ESP32 的每个原始字节都经过跨分片魔术字匹配；完整匹配 `5E 71 3D B0 0B E1 17 99` 即 `esp_restart()`。失配时只按首字节重新建立匹配。`components/driver/drv_us673/src/drv_us673_cias.c:485-525`。
- 数据源顺序是先逐字节扫描退出魔术字，再写 UART2 并刷新活动时间；若完整匹配触发重启，以 `esp_restart` 的实际不返回语义结束该流程。`components/driver/drv_us673/src/drv_us673_cias.c:510-525`。
- 桥接中任何方向的非空数据都刷新 `s_bridge_last_us`；RX 无数据且距最近收发超过 30s，ESP32 自动重启退出桥接。`components/driver/drv_us673/src/drv_us673_cias.c:997-1017`；超时定义 `components/driver/drv_us673/include/drv_us673.h:273-280`。
- PC 侧若 USB 真掉线，reader 也会清 CIAS 模式并重组；若软重启后端口不掉线，则依靠 `_pt_finish` 的 3s 后主动切回文本。`tools/joytool/serial_page.py:2676-2686`、`tools/joytool/serial_page.py:3684-3698`。

### 7.7 ESP32 同协议发送侧的整轮重试与结果（不是 PC 的取消流程）

- ESP32 的另一路 `iot_us673_ota` 每轮内部同样是 1020B、100 次单包发送、5s 响应、120s 完成等待，但整轮最多尝试三次；第二、三轮前先对 US673 断电 300ms、上电并等 1s，再清旧响应。常量：`components/service/svc_iot_cloud/src/iot_us673_ota.c:42-72`；整轮循环：`components/service/svc_iot_cloud/src/iot_us673_ota.c:790-815`；重启与清响应：`components/service/svc_iot_cloud/src/iot_us673_ota.c:207-226`、`components/service/svc_iot_cloud/src/iot_us673_ota.c:566-600`。
- 每轮依次执行“找 us673_ota 分区 → START → DATA → FINISH”，任一步失败进入下一整轮；不是 Python 工具的行为叠加，Python 只在 START 内做三次尝试。`components/service/svc_iot_cloud/src/iot_us673_ota.c:566-600`；Python 对照 `tools/joytool/serial_page.py:3731-3743`。
- 三次整轮失败后，ESP32 反复尝试恢复当前运行分区启动项，直到成功，再上报失败、重启 US673、释放 OTA 通道、恢复配置并发结束事件。`components/service/svc_iot_cloud/src/iot_us673_ota.c:649-672`。
- 成功收到 0503 后，ESP32 最多三次完成本机待激活镜像激活；仍失败按失败收尾，成功则上报 SUCCESS，3s 后整机重启。`components/service/svc_iot_cloud/src/iot_us673_ota.c:616-647`。
- 对端响应队列深度为 20，单条只保存命令和最多 8B payload；回调只在 running 时接收六类命令，队列非阻塞投递。`components/service/svc_iot_cloud/src/iot_us673_ota.c:55-58`、`components/service/svc_iot_cloud/src/iot_us673_ota.c:74-80`、`components/service/svc_iot_cloud/src/iot_us673_ota.c:141-173`。
- 启动时重复 running 返回 `ESP_ERR_INVALID_STATE`；响应队列创建失败返回 `ESP_ERR_NO_MEM`；通道占用失败清 running；任务创建失败释放通道。`components/service/svc_iot_cloud/src/iot_us673_ota.c:676-771`。

## 8. 进度、日志与全部异常路径

### 8.1 MCU 进度和日志

- 主线程 `_drain_queue` 分发 XMSG；每帧调用 `_xmodem_tick`。有队列活动时 20ms，无活动但 MCU worker 运行时 100ms，完全空闲 200ms；每轮最多消费 2000 条队列项。`tools/joytool/serial_page.py:2815-2880`；常量 `tools/joytool/serial_page.py:47-58`。
- worker 只更新普通 int 计数器，主线程按包数/总包数刷新进度；总包数未知时进度条保持 0，状态仍显示包数/字节。`tools/joytool/serial_page.py:2793-2813`。
- STAT 里程碑：`收到 WRITE_OTA_START...`、`接收中...`、`完成...`；百分比变化才写一条进度日志，避免每包刷队列。`tools/joytool/serial_page.py:4336-4350`、`tools/joytool/serial_page.py:4568-4570`、`tools/joytool/serial_page.py:4709-4722`。
- 日志每行前缀 `[HH:MM:SS]`，超过 1500 行从头部裁剪，并自动滚到底。`tools/joytool/serial_page.py:4280-4293`；上限 `tools/joytool/serial_page.py:50`。
- 模式日志：`XMODEM-128 模式 (块 128B, 共 N 包)` 或 `XMODEM-1K 模式 (块 1024B, 共 N 包)`。`tools/joytool/serial_page.py:4631-4640`。
- 成功：状态 `接收完成 {pkts} 包 / {bytes} 字节`，日志包含 bad 数和文件名，并提示 `certutil -hashfile <file> SHA256`。失败：状态 `接收中止 ...`，保留部分文件。`tools/joytool/serial_page.py:4352-4368`。

### 8.2 MCU 异常路径逐项表

| 条件 | 日志/状态与退出动作 | 证据 |
|---|---|---|
| 未选端口 | `!! 未选择端口`，不打开、不起 worker | `tools/joytool/serial_page.py:4226-4230` |
| 串口枚举异常 | `list_ports()` 本身和 `_xrefresh_ports` 均无局部 try，异常向 Tk 回调传播，不写 XModem 日志 | `tools/joytool/serial_page.py:312-313`、`tools/joytool/serial_page.py:4213-4218` |
| 重复调用 `_xmodem_start` | running 已为 True 时静默 return，不另起 worker | `tools/joytool/serial_page.py:4296-4298` |
| 未打开时调用“停止接收” | 不执行任何动作 | `tools/joytool/serial_page.py:4327-4330` |
| 波特率非整数 | 静默回退 115200，不报错 | `tools/joytool/serial_page.py:4231-4234` |
| 串口打开异常 | `!! 打开 {port} 失败: {e}`，不写 `_xser` | `tools/joytool/serial_page.py:4235-4245` |
| 串口关闭异常 | close 异常被吞，仍清 `_xser`、running、端口状态和故障按钮 | `tools/joytool/serial_page.py:4253-4270` |
| 直接调用 start 但串口未开 | `!! 串口未打开` | `tools/joytool/serial_page.py:4296-4301` |
| logs 目录创建失败 | `_xmodem_start` 的 `os.makedirs` 没有局部 try，异常向 Tk 回调传播；`_xopen_logs_dir` 也只有 startfile 在 try 内 | `tools/joytool/serial_page.py:4302-4306`、`tools/joytool/serial_page.py:4272-4278` |
| 输出文件创建失败 | `!! 创建文件失败: {e}`，DONE:fail | `tools/joytool/serial_page.py:4408-4414` |
| 控制字/AT 写失败 | `!! 发送失败: {e}`，只记录，当前循环继续 | `tools/joytool/serial_page.py:4432-4442` |
| 串口读失败 | `!! 串口读失败: {e}`，跳出循环，关文件，DONE:fail | `tools/joytool/serial_page.py:4493-4499`、`tools/joytool/serial_page.py:4725-4728` |
| 初始/握手超过 60s | 报无 OTA 请求或未收到 XMODEM 首包，DONE:fail | `tools/joytool/serial_page.py:4420-4422`、`tools/joytool/serial_page.py:4476-4491` |
| 传输开始后的连续 120s 无数据 | `!! 传输中断 (120s 无数据)`，DONE:fail | `tools/joytool/serial_page.py:4500-4506` |
| 未预期 AT aid | 警告后继续，不直接失败 | `tools/joytool/serial_page.py:4585-4586` |
| 0801 payload 少于 4B | size=0、总包数未知，仍回接受；不拒绝短握手 | `tools/joytool/serial_page.py:4562-4574` |
| 8802 payload[0]=0 或缺失 | 不检查，仍切 XMODEM | `tools/joytool/serial_page.py:4575-4584` |
| 数据头不是 SOH/STX/EOT/CAN | 每次丢弃一字节重对齐，无 bad/日志 | `tools/joytool/serial_page.py:4593-4621` |
| 数据帧未收全 | 保留等待；started 仍 False 时受 60s deadline，已开始则受 120s idle | `tools/joytool/serial_page.py:4622-4630`、`tools/joytool/serial_page.py:4500-4506` |
| id 互补错误 | bad+1，`!! 包 {pid}: id 互补校验错, NACK`，不写盘 | `tools/joytool/serial_page.py:4649-4654` |
| CRC16 错误 | bad+1，显示收到值/计算值并 NACK，不写盘 | `tools/joytool/serial_page.py:4655-4662` |
| 首包 id 非 1 | 警告但接受为基准 | `tools/joytool/serial_page.py:4674-4680` |
| 序号跳变 | bad+1，显示 expect 并 NACK | `tools/joytool/serial_page.py:4681-4693` |
| 重复包 | 不写、不计数，ACK（除非丢 ACK 故障开启） | `tools/joytool/serial_page.py:4681-4682`、`tools/joytool/serial_page.py:4695-4723` |
| 对端 CAN | `!! 对端 CAN 中止`，关文件，DONE:fail | `tools/joytool/serial_page.py:4612-4617` |
| 本地 CAN 故障 | 发双 CAN，关文件，DONE:fail | `tools/joytool/serial_page.py:4458-4465` |
| 文件写入、关闭或其他未预料异常 | 外层 `!! 接收异常: {e}`，尝试关文件，DONE:fail；兜底 close 异常被吞 | `tools/joytool/serial_page.py:4725-4735` |
| 用户停止/关闭/应用 shutdown | set cancel、关串口；旧 worker 的下轮退出或读异常触发 DONE:fail，但代际不符时不污染新 UI | `tools/joytool/serial_page.py:4253-4270`、`tools/joytool/serial_page.py:3067-3084`、`tools/joytool/serial_page.py:4403-4406` |
| 打开 logs 目录失败 | `!! 打开目录失败: {e}` | `tools/joytool/serial_page.py:4272-4278` |

### 8.3 US673 状态与日志

所有 worker status 在升级页显示，同时进入监视日志 `>> US673: {status}`；bar 事件只改进度条。`tools/joytool/serial_page.py:3610-3620`。应覆盖的状态模板如下：

| 阶段 | 文案模板 | 证据 |
|---|---|---|
| 进入桥接 | `进入 US673 透传桥接…` | `tools/joytool/serial_page.py:3715-3718` |
| START | `OTA_START size={size}` | `tools/joytool/serial_page.py:3729-3730` |
| START 确认 | `US673 确认 OTA_START, 传输中…` | `tools/joytool/serial_page.py:3744` |
| FINISH | `发送 DATA_FINISH, 等待 US673 校验…` | `tools/joytool/serial_page.py:3782-3784` |
| 成功 | `US673 升级成功! 设备将重启` | `tools/joytool/serial_page.py:3786-3788` |
| 结束 | `=== US673 串口透传升级结束 (成功|失败/中止) ===` | `tools/joytool/serial_page.py:3621-3627` |

### 8.4 US673 异常路径逐项表

| 条件 | 状态/后续动作 | 证据 |
|---|---|---|
| 已运行 | 静默 return，不另起 worker | `tools/joytool/serial_page.py:3637-3639` |
| 编译/烧录运行 | `!! 有编译/烧录任务在运行, 请稍候` | `tools/joytool/serial_page.py:3640-3642` |
| 产测运行 | `!! 产测进行中, 请稍候` | `tools/joytool/serial_page.py:3643-3645` |
| 主串口未连接 | `!! 未连接, 无法升级 US673` | `tools/joytool/serial_page.py:3646-3648` |
| 未选文件或路径不存在 | `!! 请先选择 US673 固件 (*_ota.bin)` | `tools/joytool/serial_page.py:3649-3651` |
| 文件对话框取消 | 不修改已有路径或文件名标签 | `tools/joytool/serial_page.py:3629-3635` |
| 文件读取失败 | `读文件失败: {e}`，统一失败收尾 | `tools/joytool/serial_page.py:3700-3706` |
| 空文件 | `固件为空` | `tools/joytool/serial_page.py:3707-3710` |
| 超过 2MiB | `固件 {size}B 超上限 2097152B` | `tools/joytool/serial_page.py:3711-3713`；上限常量 `tools/joytool/serial_page.py:223` |
| 0F0B 写失败 | `进入桥接失败: {e}`，不进入 CIAS worker 主 try | `tools/joytool/serial_page.py:3715-3721` |
| 对端拒绝进入桥接 | 无 AT 响应；PC 仍切 CIAS，最终通常 START 无响应 | `components/service/svc_at_uart/src/at_factory.c:398-409`；`components/driver/drv_us673/src/drv_us673_cias.c:457-470`；`tools/joytool/serial_page.py:3722-3743` |
| START 三次未确认 | `OTA_START 无响应 (桥接/US673 未就绪)` | `tools/joytool/serial_page.py:3731-3743` |
| CIAS 写失败 | `!! 发送失败: {e}`，不直接终止，继续等/重试 | `tools/joytool/serial_page.py:3666-3670` |
| DATA 等响应超时 | 同一 seq 重试，最多 100 次发送 | `tools/joytool/serial_page.py:3755-3763` |
| DATA 收到 0513 | 同一 seq 重试 | `tools/joytool/serial_page.py:3771-3772` |
| DATA 收到其他非 ACK/非 FAIL 响应 | 没有专门日志，落回内层循环并重试 | `tools/joytool/serial_page.py:3760-3776` |
| DATA 收到 050F | `US673 报告 FAIL`，立即失败 | `tools/joytool/serial_page.py:3773-3775` |
| 100 次仍未 ACK | `seq={seq} 重试 100 次失败` | `tools/joytool/serial_page.py:3776-3778` |
| START/DATA 检查到取消 | `已取消`，统一收尾 | `tools/joytool/serial_page.py:3732-3735`、`tools/joytool/serial_page.py:3749-3752`、`tools/joytool/serial_page.py:3756-3759` |
| FINISH 超时/非 0503 | `升级失败/超时 (resp={hex或None})` | `tools/joytool/serial_page.py:3782-3790` |
| 其他透传异常 | `透传异常: {e}`，统一失败收尾 | `tools/joytool/serial_page.py:3791-3792` |
| 退出魔术字写失败 | 静默忽略，仍投递最终状态和 done | `tools/joytool/serial_page.py:3688-3698` |
| 主串口读异常/设备掉线 | reader 清 CIAS、发 disconnected 并自动重连；worker 后续写/等响应对应失败 | `tools/joytool/serial_page.py:2670-2686` |
| 桥接 30s 无双向数据 | ESP32 自动重启；PC 依实际 USB 掉线情况走 disconnected 或后续写/响应失败 | `components/driver/drv_us673/src/drv_us673_cias.c:997-1017`；`tools/joytool/serial_page.py:2670-2686` |
| 队列空 | 每 0.1s 继续直到超时或 cancel，不记每次空队列日志 | `tools/joytool/serial_page.py:3672-3682` |

### 8.5 ESP32 对端传输层异常路径补充

这些路径不是 Python UI 文案，但会决定 PC 实际看到的超时、CAN、8802 失败或无响应。

| 模块/条件 | 对端实际处理 | 证据 |
|---|---|---|
| AT 帧太短、帧头/版本错误、声明长度不符、checksum 错误 | 整帧丢弃，不分发；扫描阶段对坏版本/超长声明重新同步 | `components/driver/drv_at_uart/src/drv_at_uart.c:445-469`、`components/driver/drv_at_uart/src/drv_at_uart.c:478-517`、`components/driver/drv_at_uart/src/drv_at_uart.c:573-613` |
| AT RX 缓冲不足或占满 | 追加时丢弃溢出部分并告警；占满仍无可用帧则清空重来 | `components/driver/drv_at_uart/src/drv_at_uart.c:353-376`、`components/driver/drv_at_uart/src/drv_at_uart.c:919-929` |
| USB-JTAG 残帧约 1.5s 无后续 | 清空该残帧 | `components/driver/drv_at_uart/src/drv_at_uart.c:101-104`、`components/driver/drv_at_uart/src/drv_at_uart.c:954-965` |
| AT 发送短写 | 记录 `TX short write`，返回 False；原始发送不会伪装成功 | `components/driver/drv_at_uart/src/drv_at_uart.c:292-319` |
| AT/raw payload 超过 500 或 XMODEM 已独占 | 拒绝发送；XMODEM 期间已漏入队列的命令以空响应取消 | `components/driver/drv_at_uart/src/drv_at_uart.c:1167-1177`、`components/driver/drv_at_uart/src/drv_at_uart.c:1222-1255`、`components/driver/drv_at_uart/src/drv_at_uart.c:1295-1321` |
| USB-JTAG 驱动安装或接收任务创建失败 | 仅禁用 USB 镜像，不影响 UART1；不会提供第二条可用 USB 通道 | `components/driver/drv_at_uart/src/drv_at_uart.c:1588-1608` |
| XMODEM size=0、块长非 128/1024、上下文分配失败 | 创建发送器返回 NULL | `components/net/xmodem/xmodem_transmitter.c:62-82` |
| 空发送器句柄 | 状态查询记录并返回 UNKNOWN；process 记录并返回 -1 | `components/net/xmodem/xmodem_transmitter.c:52-59`、`components/net/xmodem/xmodem_transmitter.c:145-154` |
| 本地固件 open 或发送器创建失败 | 返回 ESP_FAIL；创建失败时关闭已打开 fd | `components/driver/drv_at_uart/src/drv_at_uart.c:788-815` |
| 流式回调为空或发送器创建失败 | 返回 ESP_FAIL | `components/driver/drv_at_uart/src/drv_at_uart.c:827-858` |
| 驱动未运行，或已经处于 XMODEM/已有 prepared 发送器 | prepare/prepare_stream 返回 `ESP_ERR_INVALID_STATE` | `components/driver/drv_at_uart/src/drv_at_uart.c:1354-1383`、`components/driver/drv_at_uart/src/drv_at_uart.c:1394-1426` |
| commit 时没有 prepared 发送器 | 记录错误，不切模式 | `components/driver/drv_at_uart/src/drv_at_uart.c:1433-1450` |
| abort 时尚未提交 | 销毁 prepared 发送器；已提交则由 RX 任务统一退出 | `components/driver/drv_at_uart/src/drv_at_uart.c:1452-1467` |
| 本地块源 lseek/read 失败 | 块源返回错误，发送器双 CAN 中止；末块短读仍补 CTRL_Z | `components/driver/drv_at_uart/src/drv_at_uart.c:722-755`；`components/net/xmodem/xmodem_transmitter.c:203-215` |
| 流式块源中止、下载失败、请求超过 1024B | 返回 BLOCK_ERROR，发送器双 CAN；数据未就绪则 PENDING，等到 60s 块超时 | `components/service/svc_iot_cloud/src/iot_xmodem_ota.c:318-385`；`components/net/xmodem/xmodem_transmitter.c:199-215` |
| XMODEM UART 短写 | 回调按 `ret==len` 设置 write_status；发送器在组帧末尾检查当前值，未成功则不进入 ACK 等待，并受 WRITE_BLOCK 的 60s 超时约束；各段写入之间没有累计短写标志 | `components/driver/drv_at_uart/src/drv_at_uart.c:684-690`；`components/net/xmodem/xmodem_transmitter.c:199-232` |
| CIAS 声明负载 >1024 | 丢弃该帧并重新找 magic；不会交给 OTA | `components/driver/drv_us673/src/drv_us673_cias.c:882-906` |
| CIAS payload checksum 不符 | 记录 calc/hdr 后丢弃并复位解析器，不分发 | `components/driver/drv_us673/src/drv_us673_cias.c:923-943` |
| CIAS 驱动未运行、桥接占用、静默期非白名单、OTA 无许可、payload 非法 | 发送直接拒绝；队列满时丢帧并告警 | `components/driver/drv_us673/src/drv_us673_cias.c:280-305`、`components/driver/drv_us673/src/drv_us673_cias.c:320-345` |
| CIAS RX 缓冲分配失败 | 记录 OOM 并挂起 RX 任务，后续无法收帧 | `components/driver/drv_us673/src/drv_us673_cias.c:1114-1125` |
| US673 上电 5s 未完成 050C+0516 握手 | 记录 ready timeout 并返回 False，不主动反复断电 | `components/driver/drv_us673/src/drv_us673_cias.c:528-568` |
| US673 OTA 静默的 UART 等待失败或三条控制帧未全部入队 | 撤销 OTA running；控制帧入队失败还清发送队列 | `components/driver/drv_us673/src/drv_us673_ota.c:90-133` |

## 9. 重写验收清单

### 9.1 MCU 必测项

- [ ] 第二路串口与监视口完全独立；打开即 worker，115200 默认、五种候选、非法输入回退、DTR/RTS=False。证据：`tools/joytool/serial_page.py:4226-4251`。
- [ ] AT 0801→8801(00)→0802→8802 顺序、BE 描述段和 sum8；0802 每 0.5s，XMODEM C 每 1s。证据：`tools/joytool/serial_page.py:4484-4488`、`tools/joytool/serial_page.py:4562-4584`。
- [ ] SOH 133B 与 STX 1029B、id 互补、CRC16/初始 0/高字节先发、FF→01、重复只 ACK、末块按 size 截断。证据：`tools/joytool/serial_page.py:4389-4392`、`tools/joytool/serial_page.py:4649-4723`。
- [ ] 六个故障逐一可触发，两个持续故障可恢复，EOT 两类互斥，下一包 NACK 只在 id/CRC 有效后消耗。证据：`tools/joytool/serial_page.py:4166-4211`、`tools/joytool/serial_page.py:4444-4475`、`tools/joytool/serial_page.py:4595-4605`、`tools/joytool/serial_page.py:4663-4668`。
- [ ] 对照 ESP32 的 6s 数据 ACK、60s C/块源、10s EOT 和五次重试行为，不把 PC 的 120s idle 误当成对端重试时间。证据：`components/net/xmodem/xmodem_transmitter.c:8-14`、`components/net/xmodem/xmodem_transmitter.c:166-200`、`components/net/xmodem/xmodem_transmitter.c:236-320`；`tools/joytool/serial_page.py:50-53`。
- [ ] 快速关闭→打开时旧 worker 不得 DONE 新 worker；普通旧日志未做代际过滤这一现状要有明确测试记录。证据：`tools/joytool/serial_page.py:4314-4325`、`tools/joytool/serial_page.py:4403-4406`。
- [ ] 成功/失败都保留输出文件；成功后提示外部 SHA-256，不能宣称 PC 已验证 MD5/CRC32。证据：`tools/joytool/serial_page.py:4352-4368`。
- [ ] 为 `hs=2` 不可达、8802 状态未检查这两个现状单独写行为测试或偏差说明，不能用注释替代代码事实。证据：`tools/joytool/serial_page.py:4429-4430`、`tools/joytool/serial_page.py:4532-4551`、`tools/joytool/serial_page.py:4572-4584`。

### 9.2 US673 必测项

- [ ] UI 的所有按钮、初始禁用、文件过滤、状态与完成提示齐全。证据：`tools/joytool/serial_page.py:3489-3565`。
- [ ] 0F0B 无响应进入桥接，PC 清队列/缓冲并等 0.3s；START 最多三次、每次 5s。证据：`tools/joytool/serial_page.py:3715-3744`。
- [ ] CIAS 16B 小端头、payload sum16、START size LE32、DATA seq LE32+<=1020B、FINISH 空。证据：`tools/joytool/serial_page.py:3567-3580`、`tools/joytool/serial_page.py:3729-3754`。
- [ ] 接收支持跨读 magic/帧头/帧体、杂字节重同步、六类响应入队；逐项决定是否保留 PC 当前“不验 checksum/version/fill、dl 容忍 2048”的兼容行为。证据：`tools/joytool/serial_page.py:3582-3608`。
- [ ] 每包 100 次总尝试、0513 重试、050F 失败、0514 可带 LE32 ack 且会调整 seq；不得误写为“ACK 序号必须相等”。证据：`tools/joytool/serial_page.py:3755-3780`。
- [ ] FINISH 仅一次、最长 120s，仅 0503 成功；取消 FINISH 等待显示失败/超时而非已取消。证据：`tools/joytool/serial_page.py:3782-3790`。
- [ ] 进入 worker 后的所有 `_pt_finish` 退出路径都尝试退出魔术字；active 时等 3s 再恢复文本，done 恢复按钮；魔术字写失败不阻止 done。启动前置检查直接 return，不经过 `_pt_finish`。证据：`tools/joytool/serial_page.py:3637-3651`、`tools/joytool/serial_page.py:3684-3698`、`tools/joytool/serial_page.py:3621-3627`。
- [ ] ESP32 双向裸转发、日志静默、30s 无数据重启、8B 魔术字跨分片匹配均有覆盖。证据：`components/driver/drv_us673/src/drv_us673_cias.c:434-525`、`components/driver/drv_us673/src/drv_us673_cias.c:997-1017`。
- [ ] 文件、连接、START、DATA、FINISH、取消、串口异常和透传异常每一路都产生对应最终状态并恢复 UI。证据：`tools/joytool/serial_page.py:3637-3792`。
