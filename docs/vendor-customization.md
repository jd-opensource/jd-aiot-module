# 多厂商定制

本工程通过 `configs/` 目录下的多套 `sdkconfig` 与 `main/` 中的 `#ifdef CONFIG_VENDOR_XXX` 条件编译实现厂商差异化。本文说明各厂商配置的差异、定制点的代码位置，以及新增厂商的步骤。

---

## 1. 厂商配置一览

`configs/` 下共 13 套配置，文件名即厂商标识：

| 配置文件 | 厂商 | 产品 | 唤醒词 | 语音资源 |
|----------|------|------|--------|----------|
| `sdkconfig.default` | 默认 | — | 你好，东东 | `voice/default` |
| `sdkconfig.haotaitai` | 好太太 | — | 好太太 / 小好小好 | `voice/haotaitai` |
| `sdkconfig.tongshijie` | 童视界 | — | 小童小童 | `voice/tongshijie` |
| `sdkconfig.meiling` | 美菱 | — | 你好，东东 | `voice/meiling` |
| `sdkconfig.xiangshan` | 香山 | — | 你好，东东 | `voice/default` |
| `sdkconfig.ailishite` | 艾力斯特 | — | 你好，东东 | `voice/default` |
| `sdkconfig.zhihuashi` | 芝华仕 | — | 你好，东东 | `voice/default` |
| `sdkconfig.huida.toilet` | 惠达 | 马桶 | 你好，东东 | `voice/40309` |
| `sdkconfig.huida.showerhead` | 惠达 | 花洒 | 你好，东东 | `voice/default` |
| `sdkconfig.huipu.desklamp` | 惠浦 | 台灯 | 你好，东东 | `voice/default` |
| `sdkconfig.leshi.floorlamp` | 乐视 | 落地灯 | 你好，东东 | `voice/default` |
| `sdkconfig.mulinsen.tracksocket` | 木林森 | 轨道插座 | 你好，东东 | `voice/default` |
| `sdkconfig.demo` | Demo 板 | — | 你好，东东 | `voice/demo` |

各配置的 `CONFIG_VENDOR_*` 与 `CONFIG_VOICE_PATH` 对应关系由 [`main/Kconfig.projbuild`](../main/Kconfig.projbuild) 定义。

### 1.1 配置差异对照

| 配置 | `CONFIG_VOICE_PATH` | LCD | 全双工 | 其他 |
|------|---------------------|-----|--------|------|
| `default` | `voice/default` | — | 关 | 基准配置 |
| `haotaitai` | `voice/haotaitai` | — | **开** | 深化唤醒词过滤 |
| `tongshijie` | `voice/tongshijie` | — | **开** | 双唤醒词模型 |
| `meiling` | `voice/meiling` | — | 关 | 独立音量曲线；启动时校验 `voice_exit_0.wav` |
| `xiangshan` | `voice/default` | — | 关 | 对话超时延长至 **2 分钟** |
| `demo` | `voice/demo` | **开** | 关 | 编译按键驱动；跳过全量属性通知 |
| 其余 | `voice/default` | — | 关 | 各自音量曲线 / RMS 阈值 |

---

## 2. 差异化定制点

厂商差异分散在以下几处，修改前先确认是否已有对应厂商的分支。

### 2.1 唤醒词模型

唤醒词由 Kconfig 的 `VENDOR_CHOICE` 选择，每个厂商 `select` 对应的 ESP-SR 模型：

```text
config VENDOR_HAOTAITAI
    bool "haotaitai vendor, wakeup word is haotaitai."
    select SR_WN_WN9_NIHAODONGDONG_TTS2
    select SR_WN_WN9L_XIAO3HAO3XIAO3HAO3V1
```

| 模型选项 | 唤醒词 |
|----------|--------|
| `SR_WN_WN9_NIHAODONGDONG_TTS2` | 你好，东东 |
| `SR_WN_WN9L_XIAO3TONG2XIAO3TONG2` | 小童小童 |
| `SR_WN_WN9L_XIAO3HAO3XIAO3HAO3V1` | 小好小好 |

选中的模型在编译时打包为 `srmodels.bin`，烧录到 `model` 分区。

### 2.2 语音资源目录

`CONFIG_VOICE_PATH` 指定打包进 `voice` 分区的资源目录，目录结构为 `voice/<厂商>/d/*.wav`：

| 文件 | 用途 |
|------|------|
| `I_comeon.wav` | 唤醒应答 |
| `I_comeon_wakeup.wav` | 唤醒词命中应答 |
| `please_config.wav` | 提示配网 |
| `please_connect.wav` | 提示连接 |
| `config_connecting.wav` | 配网中 |
| `net_connect_success.wav` | 联网成功 |
| `wifi_connecting.wav` | Wi-Fi 连接中 |
| `wifi_connect_failed.wav` | Wi-Fi 连接失败 |
| `voice_close.wav` / `voice_exit.wav` | 退出对话 |
| `bye.wav` / `reset.wav` / `s.wav` | 其他提示音 |

播放路径形如 `file://v/d/xxx.wav`（`/v` 为 voice 分区挂载点）。

### 2.3 音量曲线

音量曲线定义在 [`board.c`](../main/hardware/board.c) 的 `default_volume_maps[]`，按厂商分 `#ifdef` 分支，把 11 个音量档位（1、10、20…100）映射到 dB 值：

```c
static esp_codec_dev_vol_map_t default_volume_maps[] = {
#ifdef CONFIG_VENDOR_MEILING
    { .vol = 100, .db_value = -05.90},
    ...
#elifdef CONFIG_VENDOR_XIANGSHAN
    ...
#else
    /* 默认曲线 */
#endif
};
```

运行期也可由云端或 MCU 通过 UART `0x0204` 下发自定义曲线（`board_output_set_volume_map()`），三种类型：

| 类型 | 值 | 说明 |
|------|-----|------|
| `VOLUME_MAP_TYPE_DEFAULT` | 0 | 使用代码内置曲线 |
| `VOLUME_MAP_TYPE_LOGARITHMIC_FUNCTION` | 1 | 参数 `min`/`max`/`k` 描述的曲线 |
| `VOLUME_MAP_TYPE_CUSTOM` | 2 | 直接给出 11 档 dB 值（单位 0.01 dB） |

下发的曲线会持久化到 KV `vol_m`。

### 2.4 麦克风增益

默认增益 `BOARD_INPUT_DEFAULT_GAIN = 34.0`（[`board.c`](../main/hardware/board.c)），可被云端下发的 `mic_g` 覆盖，持久化到 KV `mic_g`。

### 2.5 RMS 阈值（就近唤醒）

就近唤醒的 RMS 能量换算参数定义在 [`rms_config.c`](../main/prox_wakeup/rms_config/rms_config.c)，按厂商分分支：

| 厂商 | `param1` | `param2` | 初始化写入 |
|------|----------|----------|-----------|
| 惠达马桶 | 298000 | 49118 | 是 |
| 惠浦台灯 | 23000 | 80880 | 是 |
| 木林森轨道插座 | 17000 | 100165 | 是 |
| 其他 | 100000 | 0 | 否 |

`fcun_type` 为 `RMS_FUNC_TYPE_LINEAR`(1) 或 `RMS_FUNC_TYPE_PARABOLIC`(2)。`rms_config_get_init_enable_state()` 决定是否在启动时把该参数写入 KV `mic_r`。

### 2.6 其他代码级差异

| 位置 | 差异 |
|------|------|
| [`main.c`](../main/main.c) `CHAT_TIMEOUT` | 香山把对话超时从 15 秒改为 2 分钟 |
| [`main.c`](../main/main.c) `read_init_info()` | 童视界、好太太默认开启全双工 |
| [`main.c`](../main/main.c) `flash_mount_init()` | 美菱启动时校验 `/v/d/voice_exit_0.wav` 并内嵌资源重写 |
| [`main.c`](../main/main.c) `app_main()` | Demo 板调用 `set_default_product_info()` 写入测试信息 |
| [`joyinside.c`](../main/joyinside/joyinside.c) | 好太太、童视界对 ASR 结果做唤醒词的深化过滤（如「消耗消耗」「晓彤晓彤」等谐音） |
| [`audio.c`](../main/audio/audio.c) | Demo 板启用 EQ 滤波器（当前滤波器列表为空） |
| [`cloud.c`](../main/xiot_cloud/cloud.c) | Demo 板跳过周期性全量属性通知 |

---

## 3. 新增厂商步骤

以新增「示例厂商 `example`」为例：

### 3.1 添加 Kconfig 选项

在 [`main/Kconfig.projbuild`](../main/Kconfig.projbuild) 的 `VENDOR_CHOICE` 中增加：

```text
config VENDOR_EXAMPLE
    bool "example vendor, wakeup word is nihaodongdong"
    select SR_WN_WN9_NIHAODONGDONG_TTS2
```

并在 `config VOICE_PATH` 的 default 列表中补充：

```text
default "voice/example" if VENDOR_EXAMPLE
```

### 3.2 准备语音资源

复制一份基线资源并替换提示音：

```bash
cp -r voice/default voice/example
# 替换 voice/example/d/ 下的 wav 文件
```

> 语音资源随仓库提交（`voice/` 未被 `.gitignore` 忽略），新增目录需一并提交。

### 3.3 生成配置基线

复制默认配置并改厂商选项：

```bash
cp configs/sdkconfig.default configs/sdkconfig.example
```

然后在 `configs/sdkconfig.example` 中：

```text
CONFIG_VENDOR_DEFAULT=n
CONFIG_VENDOR_EXAMPLE=y
CONFIG_VOICE_PATH="voice/example"
CONFIG_SR_WN_WN9_NIHAODONGDONG_TTS2=y
```

### 3.4 按需添加差异化代码

如果该厂商需要专属行为，在对应位置加入分支：

```c
#ifdef CONFIG_VENDOR_EXAMPLE
    /* 示例厂商专属逻辑 */
#endif
```

常见位置见 §2.6。**注意** `#elifdef` 链（如 `board.c` 的音量曲线、`rms_config.c` 的 RMS 参数）需要把新分支插入到 `#else` 之前。

### 3.5 验证

```bash
cp configs/sdkconfig.example sdkconfig
idf.py fullclean && idf.py build
```

确认：

- [ ] 编译无警告/错误
- [ ] 启动日志中的唤醒词模型加载正常
- [ ] 提示音播放正常（资源路径与分区内容匹配）
- [ ] 音量档位听感符合预期
- [ ] 若启用就近唤醒，RMS 阈值与麦克风灵敏度匹配

---

## 4. 批量构建

[`build_all.sh`](../build_all.sh) 会遍历 `configs/` 下所有配置逐个编译打包：

```bash
./build_all.sh
```

脚本行为：

1. 备份当前 `sdkconfig`
2. 逐个复制 `configs/sdkconfig.*` 覆盖 `sdkconfig`
3. `idf.py clean` + `idf.py build`
4. 调用 `merge_all.sh` 生成合并固件
5. 打包为 `images/{版本号}/{厂商}/jd-iot-s3_{版本号}_{厂商}.zip`
6. 恢复原始 `sdkconfig`

> 脚本依赖 bash（Windows 下用 Git Bash），并需要 `zip`、`dd`、`tr` 等命令。新增厂商配置后会被自动纳入构建，无需修改脚本。

产物与分区偏移详见 [构建与发布](build-and-release.md)。

---

## 5. 相关文档

- [构建与发布](build-and-release.md) — 版本号管理、合并固件与产线烧录
- [快速开始](quick-start.md) — 构建烧录基础流程
- [UART 协议规范](uart-protocol.md) — `0x0204` 音频参数下发格式
- [Components 组件 API](components.md) — `board` 与音量曲线接口
