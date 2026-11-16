# 项目工作指引

## 1. 工程概况
- 当前目录是 `joyinside-esp32s3-tk` 的 ESP-IDF 工程根目录，主要内容为 `main/`、`components/`、`sdkconfig`、`partitions.csv` 和 `voice/`。
- ESP32-S3 负责联网、WebSocket/TLS 云端对话和有声书 MP3 拉流；US673 负责本地唤醒、音频编解码和放音；两者通过 UART2 1 Mbps 的 CIAS 协议通信。
- 工程仍在 clean-room 重写阶段，新增实现必须遵守现有模块边界，不得继续向聚合大文件堆叠完整功能。

## 2. 构建、烧录与日志
- 使用 ESP-IDF v5.5.4，target 为 `esp32s3`；优先使用 `/build`、`/flash`、`/monitor` skills。
- 手动运行 `idf.py` 时，每次 PowerShell 调用都必须先加载环境，并为构建预留足够超时：

```powershell
. 'C:\Espressif\tools\Microsoft.v5.5.4.PowerShell_profile.ps1'; idf.py build
```

- 构建成功标志为 `Project build complete.`。
- 本机没有可用的 Windows host C/C++ 测试工具链；Unity 测试可编写，但需上板运行。会话内通常以 ESP-IDF 构建通过作为验证终点。
- `build_all.sh` 用于批量构建；`merge_all.sh` 用于生成包含 US673 固件的组合 OTA 包。
- voice 分区由顶层 `CMakeLists.txt` 的 `spiffs_create_partition_image(voice voice/default_mp3 FLASH_IN_PROJECT)` 生成，素材位于 `voice/default_mp3/`。

## 3. 双芯片固件与发布
- `US673A6_..._<日期>.fw` 是包含引导和双 bank 的完整固件，仅用于首次量产、救砖或厂商工具直烧。
- `US673A6_..._<日期>_byle_ota.bin` 是由 ESP32 经 CIAS 透传的 OTA 镜像，不能作为完整固件直烧。
- ESP32 与 US673 固件必须配套升级，避免协议和命令字不匹配。
- 分区和发布操作前必须检查当前分支、板型和分区表，不依赖提示词中记录的历史分支状态。

## 4. 资料按需读取
- 禁止在会话开始时整份预读知识库。知识库位于 `D:\Work\knowledge-base\projects\joyinside-esp32s3-tk\`。
- 排查播放、音频、网络、并发、OTA 或低功耗问题时，先查看 `lessons.md` 顶部触发表，再按关键词只读命中小节。
- 排查开机、初始化或上云时序时，读取 `设备初始化流程.md`。
- 符号位置、函数签名和调用关系使用 codegraph；原子 gotcha 和历史因果使用 memory；不要在知识库中代替代码结构检索。
- 项目代码和文档描述存储行为时必须使用直白用语：NVS 数据写“写入 Flash”“从 Flash 读取”或“Flash 中保存的设置”，Python 工具的 JSON 数据写“保存到文件”或“从文件读取”。

## 5. 架构约束
1. **模块边界**：新增公开 API、协议命令、写入 Flash 的状态、任务、队列、定时器或完整外部流程时，放入职责匹配的独立模块。US673 新功能使用 `drv_us673_<feature>.c`；不得借机迁移无关旧代码。
2. **状态所有权**：每组可变状态只能由一个模块和一个明确执行上下文写入，优先放在所属 `.c` 的私有 `static context`。其他模块只能通过语义 API、typed event 或只读快照访问。
3. **单一真值源**：同一事实不得同时保存于多个 flag、回调结果或跨层字段；派生状态使用查询函数。修改已有双源状态时，只收敛本次触及的一组。
4. **协议与业务分层**：UART、CIAS、HTTP、WebSocket 和 AT 层只负责组拆包、校验、长度检查、收发、日志及“协议消息到语义调用”的映射，不承载云、播放、录音或工厂业务策略。
5. **控制面与数据面分离**：数据 handler 只做有界搬运、ring/queue 游标、计数和背压；控制 handler 管理 start、stop、reset 和 transition。分离职责不等于必须新增任务或 RTOS 队列。
6. **状态表达**：互斥生命周期使用枚举和集中 transition，不新增多个 `started/pending/done/stopping` 布尔值拼接状态。业务分支内联最多引用两个状态事实；更复杂条件提炼为有业务名称的 predicate 或状态事件转换。
7. **控制共享范围**：功能私有状态不得进入公共 context、公共头或可变 `extern`；不新建 `src/*_internal.h`，确需跨文件时只暴露窄语义接口。
8. **依赖向下**：driver 不依赖 service、cloud、session 或 iot 等上层业务模块；底层只向上报告语义事件，不持有上层业务对象。
9. **小修豁免**：既有行为的小修可原地完成，但不得新增公开 API、协议命令、写入 Flash 的状态、任务、队列或定时器，不得扩大跨层访问或改变状态所有者。否则按模块边界实现，但不得扩大到无关重构。

出现以下任一情况应退回方案：新功能继续增长聚合大文件；状态出现第二写入者；协议层新增业务策略；多个 bool 拼接生命周期；数据 handler 改变 owner、mode 或生命周期；私有状态进入公共 context；控制帧与大块流数据竞争却没有优先级和背压说明。

## 6. 验证与交付
- 修改后至少执行 `git diff --check` 和对应工程构建；新增协议或状态转换时，还需提供测试或可复现实机步骤。
- 涉及模块、协议、并发或生命周期时，交付说明必须写清状态所有者、控制入口、数据路径、协议映射和失败恢复；简单局部修改无需机械套用该模板。
- 新经验写入知识库 `lessons.md`，并同步更新其顶部触发表；不要写入已被忽略的 `ai_docs/`。

## 7. 代码约定

- **`esp_err_t` 返回值一律用 `== ESP_OK` / `!= ESP_OK` 判断，禁止 `if (!func())`**：`ESP_OK` 的值为 0，取反会把成功判成失败（反过来真失败会被当成成功），编译器不会报警。回归案例见 `7c5044d7`：写 PID 在空片上永远回 FAIL。
- 写返回值判断前先确认被判断函数的返回类型：`esp_err_t` 只用 `==`/`!= ESP_OK`，`bool` 才允许 `!`，`int` 用 `==`/`!= 0`。
