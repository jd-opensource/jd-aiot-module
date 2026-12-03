# core/model 日志缓冲与音频（media）模块说明

## 1. 职责与边界

| 文件 | 职责 | 线程约束 |
|---|---|---|
| `core/model/log_buffer.h/.cpp` | 日志行存储、等级过滤位、搜索命中与跳转、暂停缓冲、自动跟随、批量取出 | 只在界面线程用，不自带线程/定时器/锁 |
| `core/model/wav.h/.cpp` | 写 WAV（44 字节头 + 追加帧 + 关闭回填长度）、读 WAV 头（容错截断） | 只在录音线程或界面线程用 |
| `core/model/pcm.h/.cpp` | 四声道抽两路、双→单混音、整数线性插值重采样、音量曲线 dB、录音质量统计 | 纯函数 + 只含计数的小对象，不共享 |

三个文件都只用 QtCore，不引用 QtWidgets（`CMakeLists.txt` 配置阶段会扫 `core/` 拦截）。

## 2. 公开接口

### log_buffer

- 类型：`LogLevel`（Verbose/Debug/Info/Warn/Error/Raw/Monitor）、`LogLevelFlag` + `LogLevelFilter`、`LogLine`。
- 自由函数：`parseLogLevel`、`levelLetter`、`levelLabel`、`levelColor`。
- `LogBuffer`：`append/appendBatch`、`takeVisibleBatch`、`setLevelFilter/levelFilter`、
  `setSearch/searchTerm/isOnlyMatch/matchCount/matchPosition/searchNext`、
  `setPaused/isPaused/pausedCount`、`setAutoScroll/isAutoScrollOn/isAtBottom/jumpToBottom/jumpToTop`、
  `totalCount/visibleCount/pendingCount/droppedCount`、`setCapacity/capacity`、`lineAt`、`clear`。
- `kBatchLines = 200`：每批默认上限，见 §4 第 1 条的差异记录。

### wav

- `WavInfo`：声道数、位宽字节数、采样率、audioFormat、data 声明长度、可读长度、截断标记。
- `WavWriter`：`open/writeFrames/close`，另有 `isOpen/dataBytes/frameCount/channels/sampleWidth/sampleRate`。
- `WavReader`：`open/info/readPcmData`。

### pcm

- 常量：`kWireChannels=4`、`kWireSampleBytes=2`、`kSampleRate=16000`、`kSampleWidth=2`、`kChannels=2`、
  `kVolumeCurveLog=1`、`kVolumeCurveCustom=2`、`kVolumeSteps=101`。
- 函数：`extractStereoFromWire`、`mixStereoToMono`、`resampleLinear`、`volumeCurveDbPoints`。
- `PcmStats`：`reset/countIncomplete/addFrame/isComplete/rms/seconds` 与 11 个统计字段。

## 3. 源码依据（逐条可回查）

| 行为 | 出处 |
|---|---|
| 等级字母/全称/颜色、默认只关 VERBOSE | serial_page.py:64-77; serial_page.py:582 |
| 三种行首等级标记、识别不出归 RAW | serial_page.py:256-259; serial_page.py:316-327 |
| 工具提示 MON 恒显示、不受等级与搜索过滤 | serial_page.py:2907-2915; logview.py:485-487; logview.py:510-512 |
| 追加先入缓冲、按帧批量搬入并按条件过滤 | logview.py:111-132; logview.py:468-500 |
| 命中数全量重扫、序号 1 起、跳转环绕 | logview.py:174-196; logview.py:518-528 |
| 过滤条件变化后重建可见集合、贴底保持 | logview.py:154-172; logview.py:502-516 |
| 暂停期间只暂存、恢复按到达顺序补入 | serial_page.py:2882-2890; serial_page.py:2964-2971 |
| 清屏连暂停缓冲与匹配计数一起清 | serial_page.py:2973-2976 |
| WAV 头字段（2 声道 / 16bit / 16000Hz）与追加帧 | audio_record_controller.py:1080-1083; audio_record_controller.py:1156-1162 |
| 读头字段（声道/位宽/采样率/帧数） | audio_record_controller.py:1309-1317 |
| 四声道取前两路、丢弃后两路 | audio_record_controller.py:1146-1155 |
| 整数线性插值重采样与输出样本数四舍五入 | audio_record_controller.py:1378-1400 |
| 峰值/平方和/削波（≥32767）/完整性判定 | audio_record_controller.py:1175-1191; audio_record_controller.py:1252-1268 |
| 音量曲线 0~100 档位 dB（档位 0 记 -70dB、对数型 log1p、自定义型线性插值） | serial_page.py:1616-1660 |

## 4. 与源码/任务书的差异（按 resolved / still_open / conflict 三档）

1. **conflict：每批行数**。任务书要求「≤200 行/批」；Python 第一代实际每帧上限是
   `serial_page.py:49` 的 `MAX_PER_TICK = 2000` 与 `logview.py:30` 的 `MAX_PER_TICK = 4000`，两处不同，
   没有 200。实现取接口约定值 `kBatchLines = 200` 作默认，并把上限做成 `takeVisibleBatch(maxLines)` 参数，
   上层可按自己帧率传值；单测覆盖 199/200/201 边界。**结论：以任务书接口值为默认，源码值记录在注释里。**
2. **conflict：MON 命中计数两条路径不一致**。增量收行路径（`logview.py:485-487` 先 `continue`）不计 MON，
   全量重扫（`logview.py:524-527`）会计入。实现按原实现复刻：`countIncrementalMatch` 跳过 MON，
   `rebuildMatches` 统计 MON。单测 `searchIncrementalSkipsMonitorMatch` 与 `searchRebuildCountsMonitorMatch`
   断言同一批行的命中数从 1 变 2，即基线 FB-082 的疑似缺陷。
3. **resolved：行数上限**。`logview.py` 本身不裁行（FB-089 的 `total` 含全部行）；
   本模块默认 `capacity=0`（不淘汰），容量由调用方按需设置，淘汰策略为删最旧行并计入 `droppedCount`。
4. **still_open：双→单混音**。`mixStereoToMono` 在 Python 源码里没有对应实现——录音固定双声道、
   播放只接受单声道，源码从不做混音。本函数是任务书要求的「PCM16 单/双声道转换」接口，
   实现取左右算术平均，**未与任何原实现对照，属未确认行为**，当前无调用点。
5. **still_open：dB↔线性倍数**。源码只有「模组最大增益 14602 对应 -1.00dB」这一条注释
   （serial_page.py:760、serial_page.py:1606），没有 dB 与倍数之间的换算式。为不新增基线外功能，
   本模块只实现源码里真实存在的 `volumeCurveDbPoints`（曲线档位→dB），**没有** dB↔倍数函数。

## 5. 单测（4 个可执行、43 个用例，全部在 `tests/`）

| 文件 | 用例数 | 覆盖 |
|---|---|---|
| `tests/test_log_buffer_basic.cpp` | 11 | 空状态、追加与批量、199/200/201 边界、容量淘汰与丢弃计数、清屏、等级解析三格式、字母/全称/颜色、默认过滤位、暂停补入顺序、自动跟随与贴底、越界取行 |
| `tests/test_log_buffer_filter.cpp` | 10 | 等级位组合、MON 恒显示、大小写不敏感、MON 命中两条路径差异、仅匹配隐藏、跳转环绕、无命中返回 false、重建后贴底或回顶、暂停行按过滤补入 |
| `tests/test_wav_file.cpp` | 8 | 44 字节头逐字段、追加后关闭回填长度、读回样本、非 WAVE 拒收、缺 data 块拒收、data 截断容错、非 PCM 格式拒收、非法参数与未打开写入 |
| `tests/test_pcm_convert.cpp` | 14 | 四声道抽两路、长度不合规拒收、双→单混音、升/降采样长度与端点、同采样率原样、非法采样率、对数/自定义曲线形状、类型 0 返回空、峰值/削波/均方根、完整性六条件、秒数折算、坏帧长度 |

WAV 用例用 `QTemporaryDir` 写真实文件再读回校验，不用桩。

## 6. 构建与验证

```
$env:PATH="C:\msys64\ucrt64\bin;$env:PATH"
$src="D:\Work\joyinside-esp32s3-tk\tools\joytool_qt"
$b="$src\build\core-model-media"
cmake -S $src -B $b -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_MAKE_PROGRAM=C:\msys64\ucrt64\bin\ninja.exe
cmake --build $b
ctest --test-dir $b -R "test_log_buffer|test_wav_file|test_pcm_convert" --output-on-failure
```

2026-12-03 实测：构建通过；上述 4 个用例全绿（100% tests passed, 4/4）。
同目录 `test_protocol_at`、`test_protocol_fmt` 由 core-protocol owner 负责，当时各有用例失败，与本模块无关。
