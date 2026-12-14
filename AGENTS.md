# joyinside-esp32s3-tk 项目规则

## 1. 工程概况
- ESP-IDF v5.5.4 工程（target `esp32s3`），核心目录：`main/`、`components/`、`sdkconfig`、`partitions.csv`、`voice/`。
- 双芯片分工：ESP32-S3 负责联网、WebSocket/TLS 云端对话与有声书 MP3 拉流；US673 负责本地唤醒、音频编解码与放音；两者通过 UART2 1 Mbps 的 CIAS 协议通信。
- 工程处于 clean-room 重写阶段，新增功能必须遵守模块边界，不得继续向聚合大文件堆叠。

## 2. 构建、烧录与验证
- 优先使用 `/esp32-build`、`/esp32-flash`、`/esp32-monitor` skills。
- 手动执行 `idf.py` 时，每次新 PowerShell 会话必须先加载环境：
  ```powershell
  . 'C:\Espressif\tools\Microsoft.v5.5.4.PowerShell_profile.ps1'; idf.py build
  ```
- 成功标志：`Project build complete.`。本机无 Windows host C/C++ 单测链，会话内通常以构建通过为验证终点（Unity 测试需上板）。
- 批量构建与组合 OTA：`build_all.sh`、`merge_all.sh`；`voice` 分区由顶层 `CMakeLists.txt` 从 `voice/default_mp3/` 自动打包。

## 3. 双芯片固件与发布红线
- `US673A6_..._<日期>.fw`：完整固件（含引导与双 bank），仅用于量产首烧、救砖或厂商工具直烧。
- `US673A6_..._<日期>_byle_ota.bin`：ESP32 经 CIAS 透传的 OTA 镜像，严禁当作完整固件直烧。
- ESP32 与 US673 固件必须配套升级；涉及分区或发布操作前，必须现场核对当前分支、板型与分区表。

## 4. 知识库按需读取
- 知识库位于 `D:\Work\knowledge-base\projects\joyinside-esp32s3-tk\`，**禁止会话开头整份预读**。
- 排查播放、音频、网络、并发、OTA 或低功耗问题前，先读 `lessons.md` 顶部触发表，仅按命中关键词读取对应小节；开机/上云时序读 `设备初始化流程.md`。
- 新踩坑经验沉淀到 `lessons.md` 并同步触发表，不写入已被忽略的 `ai_docs/`。

## 5. 架构约束
1. **模块边界**：新增公开 API、协议命令、写入 Flash 的状态、任务、队列、定时器或完整外部流程，放入职责匹配的独立模块（US673 新功能放 `drv_us673_<feature>.c`），不借机重构无关旧代码。
2. **状态所有权**：每组可变状态仅由单一模块与单一明确执行上下文写入，优先放在所属 `.c` 的私有 `static context`；跨模块通过语义 API、typed event 或只读快照访问。
3. **单一真值源**：同一事实不存多份 flag 或跨层副本，派生状态用查询函数；改动已有双源状态时只收敛本次触及的一组。
4. **协议与业务分层**：UART、CIAS、HTTP、WebSocket、AT 层只做组拆包、校验、收发与消息到语义调用映射，不承载云、播放、录音或工厂策略。
5. **控制面与数据面分离**：数据 handler 只做有界搬运、游标/计数与背压；控制 handler 管 start/stop/reset/transition（分离职责不代表必须新增任务或队列）。
6. **状态表达**：互斥生命周期用枚举和集中 transition，禁止多个 `started/pending/done/stopping` 布尔拼接；内联条件超过两个状态事实时提取具名谓词。
7. **控制共享范围**：私有状态不进公共 context/公共头/可变 `extern`；不新建 `src/*_internal.h`，跨文件仅暴露窄语义接口。
8. **依赖向下**：driver 不依赖 service/cloud/session/iot 等上层模块，底层仅向上报告语义事件。
9. **小修豁免**：既有行为小修可原地改，但一旦涉及新增公开 API、协议命令、写入 Flash 状态、任务/队列/定时器或改变状态所有者，必须按模块边界拆分。

> **退回红线**：继续膨胀聚合大文件 / 状态出现第二写入者 / 协议层塞业务策略 / 多 bool 拼生命周期 / 数据 handler 改 owner 或生命周期 / 私有状态进公共 context / 控制帧与流数据竞争却无优先级和背压说明。

## 6. 代码与交付约定
- **显式判断返回值**：`esp_err_t` 一律用 `== ESP_OK` / `!= ESP_OK`，严禁 `if (!func())`（`ESP_OK == 0`，回归案见 `7c5044d7`）；`int` 用 `==`/`!= 0`；仅 `bool` 可用 `!`。
- 修改后至少跑 `git diff --check` 与工程构建；涉及模块/协议/并发/生命周期时，交付说明须写清状态所有者、控制入口、数据路径与失败恢复。
