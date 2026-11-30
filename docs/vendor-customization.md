# 多厂商定制

> [English](en/vendor-customization.md) | 简体中文

本工程通过 `sdkconfig.defaults`（公共默认配置）与 `configs/sdkconfig.vendor.*`（厂商覆盖配置）合并生成 `sdkconfig`，再结合 `main/` 中的 `#ifdef CONFIG_VENDOR_XXX` 条件编译实现厂商差异化。本文列出各厂商的真实差异、定制点代码位置，以及新增厂商必须同步修改的文件与目录。

---

## 1. 差异化机制

三层结构：

1. **Kconfig 选择**：[`main/Kconfig.projbuild`](../main/Kconfig.projbuild) 中的 `choice VENDOR_CHOICE` 定义全部厂商选项，每个选项 `select` 对应的 ESP-SR 唤醒词模型；同一文件里的 `config VOICE_PATH` 按厂商给出语音资源目录默认值。
2. **覆盖配置**：`configs/sdkconfig.vendor.<厂商标识>` 只保存与默认配置不同的项（至少包含 `CONFIG_VENDOR_<X>=y` 与 `CONFIG_VOICE_PATH`）。
3. **条件编译**：C 代码中用 `#ifdef CONFIG_VENDOR_<X>` 实现音量曲线、近唤醒参数、ASR 过滤等行为差异。

`configs/` 下共 16 套配置，厂商标识即 `sdkconfig.vendor.` 之后的部分；标识中含 `.` 的表示"厂商 + 产品"细分型号，产物目录与 ZIP 名中会把 `.` 替换为 `_`。

---

## 2. 厂商一览

下表的 `CONFIG_VENDOR_*`、唤醒词模型与 `CONFIG_VOICE_PATH` 均取自 `configs/sdkconfig.vendor.*` 实际内容（`Kconfig` 的 `select` 与 `VOICE_PATH` 默认值用于生成这些值，覆盖文件中的显式赋值优先）。

| 配置文件 | 厂商标识（产物名） | `CONFIG_VENDOR_*` | 唤醒词模型 | `CONFIG_VOICE_PATH` |
|----------|-------------------|-------------------|------------|---------------------|
| `sdkconfig.vendor.default` | `default` | `VENDOR_DEFAULT` | `SR_WN_WN9_NIHAODONGDONG_TTS2` | `voice/default` |
| `sdkconfig.vendor.tongshijie` | `tongshijie` | `VENDOR_TONGSHIJIE` | `WN9_NIHAODONGDONG_TTS2` + `WN9L_XIAO3TONG2XIAO3TONG2` | `voice/tongshijie` |
| `sdkconfig.vendor.meiling` | `meiling` | `VENDOR_MEILING` | `SR_WN_WN9_NIHAODONGDONG_TTS2` | `voice/meiling` |
| `sdkconfig.vendor.demo` | `demo` | `VENDOR_DEMO` | `SR_WN_WN9_NIHAODONGDONG_TTS2` | `voice/demo` |
| `sdkconfig.vendor.zhihuashi` | `zhihuashi` | `VENDOR_ZHIHUASHI` | `SR_WN_WN9_NIHAODONGDONG_TTS2` | `voice/default` |
| `sdkconfig.vendor.xiangshan` | `xiangshan` | `VENDOR_XIANGSHAN` | `SR_WN_WN9_NIHAODONGDONG_TTS2` | `voice/default` |
| `sdkconfig.vendor.huida.toilet` | `huida_toilet` | `VENDOR_HUIDA_TOILET`（马桶） | `SR_WN_WN9_NIHAODONGDONG_TTS2` | `voice/40309` |
| `sdkconfig.vendor.huida.showerhead` | `huida_showerhead` | `VENDOR_HUIDA_SHOWERHEAD`（花洒） | `SR_WN_WN9_NIHAODONGDONG_TTS2` | `voice/default` |
| `sdkconfig.vendor.ailishite` | `ailishite` | `VENDOR_AILISHITE` | `SR_WN_WN9_NIHAODONGDONG_TTS2` | `voice/40309` |
| `sdkconfig.vendor.haotaitai` | `haotaitai` | `VENDOR_HAOTAITAI` | `SR_WN_WN9L_XIAO3HAO3XIAO3HAO3V1` | `voice/haotaitai` |
| `sdkconfig.vendor.leshi.floorlamp` | `leshi_floorlamp` | `VENDOR_LEISHI_FLOORLAMP`（落地灯） | `SR_WN_WN9_NIHAODONGDONG_TTS2` | `voice/default` |
| `sdkconfig.vendor.huipu.desklamp` | `huipu_desklamp` | `VENDOR_HUIPU_DESK_LAMP`（台灯） | `SR_WN_WN9_NIHAODONGDONG_TTS2` | `voice/default` |
| `sdkconfig.vendor.mulinsen.tracksocket` | `mulinsen_tracksocket` | `VENDOR_MULINSEN_TRACK_SOCKET`（轨道插座） | `SR_WN_WN9_NIHAODONGDONG_TTS2` | `voice/default` |
| `sdkconfig.vendor.docox.mirror` | `docox_mirror` | `VENDOR_DOCOX_COSMETIC_MIRROR`（化妆镜） | `WN10_MO2JING4MO2JING4` + `WN10_NI3HAO3DONG1DONG1` | `voice/default` |
| `sdkconfig.vendor.lufu.mattress` | `lufu_mattress` | `VENDOR_LUFU_MATTRESS`（床垫） | `SR_WN_WN9_NIHAODONGDONG_TTS2` | `voice/40309` |
| `sdkconfig.vendor.tiankang.mattress` | `tiankang_mattress` | `VENDOR_TIANKANG_MATTRESS`（床垫） | `SR_WN_WN9_NIHAODONGDONG_TTS2` | `voice/default` |

说明：

- `Kconfig.projbuild` 中 `VENDOR_TIANKANG_MATTRESS` 的 `VOICE_PATH` 默认值是 `voice/40619`，但发布的 `configs/sdkconfig.vendor.tiankang.mattress` 显式写了 `CONFIG_VOICE_PATH="voice/default"`，**以覆盖文件为准**，即该型号实际打包 `voice/default`。
- 覆盖文件中列出的 `# CONFIG_VENDOR_XXX is not set` 条目数量各文件不一致（部分文件是早期增量留下的历史条目）；`choice` 只允许一个 `=y`，缺省的"未设置"行不影响结果，但新增厂商时建议以 `configs/sdkconfig.vendor.default` 为模板，保留完整的一组"未设置"行。
- `CONFIG_JOYINSIDE_LCD_NV3002B_ENABLE` 在 Kconfig 里默认就是 `y`，`demo` 的覆盖文件显式保留 `=y`、其余厂商显式写 `is not set`；但 `main.c` 中的 LCD 初始化整块被 `#if 0` 关闭，该选项当前不影响实际行为。`default` 与 `tiankang.mattress` 额外带 `# CONFIG_CODEC_UAC_SUPPORT is not set`（该符号在 `Kconfig.projbuild` 里被显式定义，仅用于让依赖解析拿到确定值，不要打开）。

### 2.1 差异维度速查

| 维度 | 有厂商分支的位置 | 涉及厂商 |
|------|------------------|----------|
| 唤醒词模型 | `main/Kconfig.projbuild` 的 `select` | 仅 `tongshijie`、`haotaitai`、`docox.mirror` 与默认不同 |
| 语音资源目录 | `configs/*` 的 `CONFIG_VOICE_PATH` | `tongshijie`、`meiling`、`demo`、`haotaitai`、`huida.toilet`、`ailishite`、`lufu.mattress` |
| 音量曲线 | [`board.c`](../main/hardware/board.c) `default_volume_maps[]` | `meiling`、`tongshijie`、`xiangshan`、`ailishite`、`huida.toilet`、`zhihuashi`、`huida.showerhead`、`leshi.floorlamp` |
| 近唤醒 RMS 参数 | [`rms_config.c`](../main/prox_wakeup/rms_config/rms_config.c) | `huida.toilet`、`huipu.desklamp`、`mulinsen.tracksocket` |
| 对话超时 | [`main.c`](../main/main.c) `CHAT_TIMEOUT` | `xiangshan`（2 分钟） |
| 语音资源自修复 | [`main.c`](../main/main.c) `flash_mount_init()` | `meiling`（重写 `/v/d/voice_exit_0.wav`） |
| ASR 谐音过滤 | [`joyinside.c`](../main/joyinside/joyinside.c) | `haotaitai`、`tongshijie` |
| 停止对话语义 | [`protocol.c`](../main/uart_protocol/protocol.c) `protocol_audio_stop()` | `meiling`（不触发 `audio_chat_exit`） |
| 测试设备信息 | [`main.c`](../main/main.c) `set_default_product_info()` | `demo`（或定义 `USE_TEST_PID`） |
| 周期性全量属性请求 | [`cloud.c`](../main/xiot_cloud/cloud.c) `req_notify_all()` | `demo`（跳过 `0x0307` 请求） |
| 播放 EQ | [`audio.c`](../main/audio/audio.c) `audio_init()` | `demo`（启用 EQ，滤波器列表当前为空） |

---

## 3. 唤醒词模型

唤醒词由 `VENDOR_CHOICE` 的 `select` 决定，`select` 的模型会自动出现在生成的 `sdkconfig` 中，无需在覆盖文件里重复写 `CONFIG_SR_WN_*`。

| 模型选项 | 唤醒词（按 Kconfig prompt 描述） | 使用厂商 |
|----------|-------------------------------|----------|
| `SR_WN_WN9_NIHAODONGDONG_TTS2` | 你好，东东 | 除 `haotaitai`、`docox.mirror` 外的全部厂商 |
| `SR_WN_WN9L_XIAO3TONG2XIAO3TONG2` | 小童小童 | `tongshijie`（与"你好，东东"并存，双唤醒词） |
| `SR_WN_WN9L_XIAO3HAO3XIAO3HAO3V1` | 小好小好 | `haotaitai`（仅此一个） |
| `SR_WN_WN10_MO2JING4MO2JING4` | 魔镜魔镜 | `docox.mirror`（与"你好，东东"并存） |
| `SR_WN_WN10_NI3HAO3DONG1DONG1` | 你好，东东 | `docox.mirror` |

选中的模型在编译时打包为 `build/srmodels/srmodels.bin`，烧录到 `model` 分区（偏移 `0xB20000`）。注意 `tongshijie` 与 `docox.mirror` **同时** `select` 了两个模型，`model` 分区（3MB）需要同时容纳这两个唤醒词模型。

`haotaitai` 的配置注释里写了 `wakeup word is haotaitai`，但 `select` 的实际模型是"小好小好"，以 `select` 为准。

---

## 4. 语音资源

`CONFIG_VOICE_PATH` 指向的目录被 `CMakeLists.txt` 打成 `voice` 分区的 SPIFFS 镜像：

```cmake
spiffs_create_partition_image(voice ${CONFIG_VOICE_PATH} FLASH_IN_PROJECT)
```

目录结构为 `voice/<厂商标识>/d/*.wav`，运行时挂载到 `/v`，播放路径统一为 `file://v/d/<文件名>.wav`。

| 资源目录 | 文件数 | 使用厂商 |
|----------|--------|----------|
| `voice/default` | 15 | `default`、`zhihuashi`、`xiangshan`、`huida.showerhead`、`leshi.floorlamp`、`huipu.desklamp`、`mulinsen.tracksocket`、`docox.mirror`、`tiankang.mattress` |
| `voice/40309` | 15 | `huida.toilet`、`ailishite`、`lufu.mattress` |
| `voice/haotaitai` | 15 | `haotaitai` |
| `voice/meiling` | 16 | `meiling`（多一个 `voice_exit_0.wav`） |
| `voice/tongshijie` | 15 | `tongshijie` |
| `voice/demo` | 15 | `demo` |
| `voice/40619` | 15 | 当前无厂商配置指向（Kconfig 中 `VENDOR_TIANKANG_MATTRESS` 的默认值指向此处，已被覆盖文件改成 `voice/default`） |
| `voice/bak` | 0 | 空目录，无引用 |

`voice/default/d/` 的 15 个文件：

| 文件 | 代码中的使用情况 |
|------|------------------|
| `I_comeon.wav` | 唤醒后首轮应答（`main.c`） |
| `I_here1.wav` / `I_here2.wav` | 对话中再次唤醒的应答，优先 `I_here2`（`main.c`） |
| `s.wav` | 短提示音（`audio.c`） |
| `voice_exit.wav` / `voice_exit_%d.wav` | 退出对话提示音（`audio.c`，按提示编号拼接） |
| `please_connect.wav` | 启动 BLE 配网时播放（`main.c`） |
| `config_connecting.wav` | 收到配网数据后播放（`ble.c`） |
| `wifi_connecting.wav` | Wi-Fi 连接中（`main.c`） |
| `wifi_connect_failed.wav` | 联网/云端失败、配网超时（`main.c`） |
| `net_connect_success.wav` | 联网成功（`main.c`） |
| `reset.wav` | 恢复出厂提示（`main.c`） |
| `I_comeon_wakeup.wav` | 仓库内保留，**当前代码未引用** |
| `bye.wav`、`please_config.wav`、`voice_close.wav` | 仓库内保留，**当前代码未引用** |

注意事项：

- `main.c` 里 `I_here1.wav` 分支的实际查找路径写的是 `/v/d/I_here.wav`（少一个 `1`），该兜底分支永远走不到；`I_here2.wav` 存在时不受影响。
- `voice/40619/d/` 中文件名 `I_comeom_wakeup.wav` 拼写有误（且该目录当前无厂商引用）；该文件与其它目录的 `I_comeon_wakeup.wav` 一样，代码并未使用。
- `voice/` 目录不被 `.gitignore` 忽略，语音资源随仓库提交；但仓库内还有一个残留软链 `voice/voice -> default`，没有被任何配置引用。
- 播放失败时日志会出现 `Not the I_here and I_here2 wav files` 或文件打开错误，排查时先确认该厂商 `CONFIG_VOICE_PATH` 是否与实际提交目录一致。

---

## 5. 音量曲线

### 5.1 编译期曲线

音量曲线定义在 [`board.c`](../main/hardware/board.c) 的 `default_volume_maps[]`，按厂商分 `#elifdef` 分支，把 11 个音量档位映射到 dB 值。各分支实测值（单位 dB）：

| 分支 | 1 | 10 | 20 | 30 | 40 | 50 | 60 | 70 | 80 | 90 | 100 |
|------|---|---|---|---|---|---|---|---|---|----|-----|
| 默认（`#else`） | -30.00 | -16.94 | -13.01 | -10.61 | -9.08 | -7.81 | -6.78 | -5.90 | -5.14 | -4.48 | -3.88 |
| `VENDOR_TONGSHIJIE` | -30.00 | -16.94 | -13.01 | -10.61 | -9.08 | -7.81 | -6.78 | -5.90 | -5.14 | -4.60 | -3.00 |
| `VENDOR_MEILING` | -30.00 | -17.95 | -14.32 | -12.20 | -10.70 | -9.53 | -8.57 | -7.77 | -7.07 | -6.45 | -5.90 |
| `VENDOR_XIANGSHAN` | -30.00 | -20.94 | -17.01 | -15.61 | -12.08 | -10.81 | -9.78 | -8.90 | -7.14 | -6.60 | -5.00 |
| `VENDOR_AILISHITE` | -30.00 | -20.94 | -17.01 | -15.61 | -13.08 | -12.81 | -11.78 | -10.90 | -9.14 | -8.60 | -7.00 |
| `VENDOR_HUIDA_TOILET` | -15.00 | -10.94 | -7.01 | -5.61 | -3.08 | -1.81 | -0.78 | 0.90 | 1.14 | 1.60 | 2.00 |
| `VENDOR_ZHIHUASHI` | -30.00 | -28.94 | -27.01 | -25.61 | -23.08 | -21.81 | -20.78 | -19.90 | -18.14 | -17.60 | -16.00 |
| `VENDOR_HUIDA_SHOWERHEAD` | -30.00 | -16.94 | -13.01 | -10.61 | -9.08 | -8.00 | -7.00 | -6.50 | -6.14 | -5.68 | -5.00 |
| `VENDOR_LEISHI_FLOORLAMP` | -30.00 | -16.94 | -13.01 | -10.61 | -8.08 | -5.00 | -6.00 | -6.50 | -7.14 | -8.68 | -9.00 |

读表要点：

- `VENDOR_HUIDA_TOILET` 是唯一带正 dB 的分支（大功率功放），且 1 档只到 -15 dB，与其他分支的 -30 dB 静音档差异明显。
- `VENDOR_ZHIHUASHI` 整体比其他分支低约 12 dB，末档只有 -16 dB，属刻意压低。
- `VENDOR_LEISHI_FLOORLAMP` 曲线非单调：50 档（-5.00）反而比 60~100 档响亮，调整时注意听感。
- `VENDOR_MEILING` 源码里第 6、7 项的 `.vol` 都写成 `50`（期望是 40 与 50），上表按行序把 -9.53 记在 50 档、-10.70 记在 40 档；实际代码里 40 档取不到值，需要时请修 `board.c`。
- 未在表中列出的厂商（`default`、`demo`、`huipu.desklamp`、`mulinsen.tracksocket`、`docox.mirror`、`lufu.mattress`、`tiankang.mattress`）都走默认曲线。

### 5.2 运行期下发曲线

云端或 MCU 可通过 UART `0x0204`（`PROTOCOL_CMD_AUDIO_PARAMS_REQ`）下发，`board_output_set_volume_map()` 应用后持久化到 KV `vol_m`。三种类型（`main/hardware/board.h`）：

| 类型 | 值 | 载荷 |
|------|-----|------|
| `VOLUME_MAP_TYPE_DEFAULT` | 0 | 无附加数据，回退到编译期曲线 |
| `VOLUME_MAP_TYPE_LOGARITHMIC_FUNCTION` | 1 | `max` / `min` / `k` 三个 int32 大端 |
| `VOLUME_MAP_TYPE_CUSTOM` | 2 | 11 个 int32 大端 dB 值（单位 0.01 dB） |

---

## 6. 麦克风增益与近唤醒阈值

### 6.1 麦克风增益

默认增益 `BOARD_INPUT_DEFAULT_GAIN = 34.0`（[`main.c`](../main/main.c) `read_init_info()`），可用 KV `mic_g` 覆盖；UART `0x0204` 的 `mic_gain` 字段以 **0.01** 为单位下发（`i_gain / 100.0`），非 0 时立即生效并写回 KV。

### 6.2 近唤醒 RMS 参数

参数定义在 [`rms_config.c`](../main/prox_wakeup/rms_config/rms_config.c)：

| 分支 | `fcun_type` | `param1` | `param2` | `param3` |
|------|-------------|----------|----------|----------|
| `VENDOR_HUIDA_TOILET` | `RMS_FUNC_TYPE_LINEAR`(1) | 298000 | 49118 | 0 |
| `VENDOR_HUIPU_DESK_LAMP` | `RMS_FUNC_TYPE_LINEAR`(1) | 23000 | 80880 | 0 |
| `VENDOR_MULINSEN_TRACK_SOCKET` | `RMS_FUNC_TYPE_LINEAR`(1) | 17000 | 100165 | 0 |
| 其他 | `RMS_FUNC_TYPE_LINEAR`(1) | 100000 | 0 | 0 |

换算公式（`get_fitting_rms()`，仅支持线性，抛物线类型"暂没有产品支持"并返回 `INVALID_RMS`）：

```text
拟合值 = param1 * rms + param2 / 100.0
```

即 `param1` 是斜率、`param2` 是截距（单位 0.01）。日志里 `param2`/`param3` 均按 `/100.0` 打印。

`rms_config_get_init_enable_state()` 只对上述三个分支返回 `true`，其唯一作用是在 `read_init_info()` 中决定 KV `nw`（`JOYINSIDE_KV_NEAEBY_WAKEUP`）读取失败时**近唤醒默认开**；它**不写** KV `mic_r`。启动时若 KV `mic_r` 存在，会覆盖编译期参数；`0x0204` 下发新参数时才会写回 `mic_r`。

---

## 7. 单轮 / 多轮对话

对话行为由 KV 与云端属性控制，**代码中没有厂商级的"单轮/多轮"默认值**（旧版文档所述"童视界、好太太默认开启全双工"在代码中不存在，`read_init_info()` 里没有对应分支）：

| 行为 | 控制项 | 默认值 | 说明 |
|------|--------|--------|------|
| 全双工（可打断） | KV `fd`（`JOYINSIDE_KV_CHAT_FULL_DUPLEX`）；云端属性 `SRV_JOYINSIDE_PROP_FULL_DUPLEX_ID`（piid 10） | `false` | 关闭时 ASR `IS_FINAL` 后立即停止采集（`chat_capture_set(false)`） |
| 连续对话窗口 | KV `pd`（`jOYINSIDE_KV_CHAT_PERSISTENT_DIALOGUE`）；云端属性 `SRV_JOYINSIDE_PROP_PERSISTENT_DIALOGUE_ID`（piid 11） | 15 秒 | `persistent_dialogue > 0` 时超时不退出，继续等待下一轮；`<= 0` 视为单轮 |
| 对话超时 | `CHAT_TIMEOUT`（[`main.c`](../main/main.c)） | 15 秒 | `VENDOR_XIANGSHAN` 覆盖为 2 分钟（`2*60*1000`） |

厂商相关的只有：`xiangshan` 的超时时长、`meiling` 在收到 UART 停止播放指令时不走 `audio_chat_exit()`（即不主动退出对话状态）、`demo` 跳过周期性全量属性请求。其余厂商的对话形态完全由云端配置决定。

---

## 8. 新增厂商 checklist

以新增"示例厂商 `example`"为例，以下文件/目录需同步修改（前 3 项为必需，其余按需）：

### 8.1 必需项

1. **[`main/Kconfig.projbuild`](../main/Kconfig.projbuild)**
   - 在 `choice VENDOR_CHOICE` 内加入：

     ```text
     config VENDOR_EXAMPLE
         bool "example vendor, wakeup word is nihaodongdong"
         select SR_WN_WN9_NIHAODONGDONG_TTS2
     ```

   - 在 `config VOICE_PATH` 的 `default` 列表中补一行（放在最后那条无条件 `default "voice/default"` 之前）：

     ```text
     default "voice/example" if VENDOR_EXAMPLE
     ```

2. **`configs/sdkconfig.vendor.example`**（新建）
   - 以 `configs/sdkconfig.vendor.default` 为模板，把 `CONFIG_VENDOR_DEFAULT=y` 改为 `# CONFIG_VENDOR_DEFAULT is not set` + `CONFIG_VENDOR_EXAMPLE=y`，并确认：

     ```text
     CONFIG_VOICE_PATH="voice/example"
     ```

   - 其他与默认配置相同的项可省略；`select` 出来的唤醒词模型不要重复写。

3. **`voice/example/d/`（新建语音资源目录）**
   - 至少提供与 `voice/default/d/` 同名的 15 个 wav，否则对应提示音会播放失败：

     ```bash
     cp -r voice/default voice/example
     # 替换 voice/example/d/ 下的 wav 内容（保持文件名不变）
     ```

### 8.2 可选项（需要专属行为时）

| 文件 | 改动 |
|------|------|
| [`main/hardware/board.c`](../main/hardware/board.c) | 在 `default_volume_maps[]` 的 `#else` 之前插入 `#elifdef CONFIG_VENDOR_EXAMPLE` 分支（11 档 dB） |
| [`main/prox_wakeup/rms_config/rms_config.c`](../main/prox_wakeup/rms_config/rms_config.c) | 插入 `#elifdef CONFIG_VENDOR_EXAMPLE` 的 RMS 参数；如需默认开启近唤醒，同步改 `rms_config_get_init_enable_state()` 与 `rms_config_printf_vendor()` |
| [`main/joyinside/joyinside.c`](../main/joyinside/joyinside.c) | 在 ASR 文本处理处增加唤醒词谐音过滤（参考 `haotaitai`/`tongshijie` 分支） |
| [`main/audio/audio.c`](../main/audio/audio.c) | 如需 EQ 或专属播放参数 |

> `#elifdef` 链是有顺序的：新分支必须插到 `#else` 之前，否则永不命中；多个分支同时成立时只有第一个生效，因此同一个 `sdkconfig` 里只能有一个 `CONFIG_VENDOR_*=y`。

### 8.3 验证

```bash
# 生成并检查配置
cp configs/sdkconfig.vendor.example sdkconfig.vendor
rm -f sdkconfig sdkconfig.old
idf.py fullclean
idf.py reconfigure
grep -E "CONFIG_VENDOR_EXAMPLE=y|CONFIG_VOICE_PATH=" sdkconfig

# 或用脚本只编这一个厂商（脚本会校验上述两项）
python build_all.py --vendor example
```

`build_all.py` 会额外校验生成后的 `sdkconfig` 中确实出现 `CONFIG_VENDOR_EXAMPLE=y`，缺失即判定失败——这能挡住"Kconfig 忘了加选项"或"覆盖文件厂商名拼错"两类低级错误。

编译通过后再确认：

- [ ] 启动日志中的唤醒词模型加载正常（`srmodels` 与 `select` 一致）
- [ ] 各提示音播放正常（`voice/example/d/` 与播放路径匹配）
- [ ] 音量档位听感符合预期（默认曲线是否够用）
- [ ] 启用近唤醒时，RMS 阈值与麦克风灵敏度匹配
- [ ] 文档同步：本文 §2 厂商表、[构建与发布](build-and-release.md) 的厂商清单

### 8.4 命名与产物约定

- 厂商标识只允许小写字母、数字与 `.`；`.` 表示"厂商 + 型号"细分，产物目录与 ZIP 名会把 `.` 转成 `_`（如 `huida.toilet` → `huida_toilet`）。
- 新增 `configs/sdkconfig.vendor.*` 会被 `build_all.sh`、`build_all.py` 自动纳入批量构建，无需修改脚本。
- 语音目录名不必等于厂商标识（`huida.toilet` 复用 `voice/40309` 即可），只有 `CONFIG_VOICE_PATH` 决定打包内容。

---

## 9. 相关文档

- [构建与发布](build-and-release.md) — 版本号管理、批量构建、合并整包与产线烧录
- [快速开始](quick-start.md) — 构建烧录基础流程与控制台命令
- [启动与配网流程](boot-and-provisioning.md) — 上电初始化、状态机与 BLE 配网
- [UART 协议规范](uart-protocol.md) — `0x0204` 音频参数下发格式
- [Components 组件 API](components.md) — `board` 与音量曲线接口

---

*文档版本：v1.7.19 · 最后更新：2026-11-23*
