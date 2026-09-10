# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

> 本文件是**薄壳指路**,不内联架构。遵循用户全局 CLAUDE.md 的四载体分工(codegraph=结构 / memory=原子 gotcha / 知识库=成体系文档 / CLAUDE.md=纪律+指路),此处只给"代码在哪、怎么编、去哪看"。

## 代码位置(最重要)

`D:\Work\joyinside-esp32s3-tk\` **根目录就是 ESP-IDF 工程**(clean-room 重写,进行中):`main/` + `components/`(app_core/app_system/svc_*/drv_* + 复用件)+ sdkconfig/partitions.csv/voice。


## 这是什么

`joyinside-esp32s3-tk`:ESP32-S3 主控 + **US673 独立语音协处理芯片**的 AI 音箱 / 有声书固件。ESP32-S3 负责联网、云端对话(WebSocket+TLS)、有声书 MP3 拉流;US673 负责本地唤醒(KWS)、音频编解码、放音。两者经 **UART2@1Mbps 上的 CIAS 协议**通信。

## 构建 / 烧录 / 看日志

ESP-IDF **v5.5.4**,target **esp32s3**。优先用 skills:`/build`、`/flash`、`/monitor`(flash/monitor 按 VID_303A 自动探测串口)。

手动跑 idf.py 时,**每次 PowerShell 调用都要先 dot-source 环境**(shell 状态不持久),且给足超时(600000ms):

```powershell
. 'C:\Espressif\tools\Microsoft.v5.5.4.PowerShell_profile.ps1'; idf.py build
```

编译成功标志 = `Project build complete.`。

- **主机单元测试无法在本机执行**:esp-clang 仅 cross,无 Windows host sysroot;本机也无 host gcc/mingw。会话内的验证终点 = `idf.py build` 变绿(Unity 测试可写、但只能上板跑)。
-  顶层脚本:`build_all.sh`(批量构建)、`merge_all.sh`(生成含 US673 固件的组合 OTA 包)。
-  voice 提示音分区来自 SPIFFS:顶层 `CMakeLists.txt` 硬编码 `spiffs_create_partition_image(voice voice/default_mp3 FLASH_IN_PROJECT)`,素材目录为 `voice/default_mp3/`。

## 双芯片固件 / OTA(发版必读)

- `US673A6_..._<日期>.fw` — **整包固件**(引导+双 bank 完整镜像),首次量产/救砖,用芯片厂商串口烧录工具直烧。
- `US673A6_..._<日期>_byle_ota.bin` — **OTA 升级镜像**,不能当整包直烧;被 `merge_all.sh` 拼进组合 OTA 包,随 ESP32 经 CIAS 串口透传升级。
- **ESP32 与 US673 固件须成对同版本升级**,避免协议/命令字不匹配。

分支:`S3-2-Master`(激进主线,追新)/ `S3-2.0.X`(稳定候选,上量产)。**分区表随板型/分支不同**(AMOLED 分支重划过),动分区前先确认当前分支。

## 架构 / 坑 去哪看(懒加载,别预读)

**开工纪律**:新窗口。知识库文档(overview/lessons/设备初始化流程)是"卡住了才查"的 FAQ,**禁止开工时整份预读**——lessons 按顶部触发表关键词 **grep 只读命中小节**。结构事实走 codegraph,不翻文档。

工程的经验/流程文档**不在本仓库**,在独立知识库 `D:\Work\knowledge-base\projects\joyinside-esp32s3-tk\`:

- **卡住/排查/进风险区**(播放/音频/网络/并发/OTA/低功耗)时:扫 `lessons.md` **顶部触发表**,按关键词**只读命中小节**,无关的坑不要读。
- **排查开机/初始化/上云时序**:读 `设备初始化流程.md`。
- **符号位置/调用关系/签名**:走 codegraph(不在文档里找);**注意 `.codegraph/` 尚未初始化**,需要时先 `codegraph init -i`。
- **原子 gotcha/因果**:走 memory。

## 全局编码与架构约束

以下规则适用于整个工程；US673 驱动只是当前最需要落实的区域。

1. **功能必须有模块边界**：新增公开 API、协议命令、持久状态、任务、队列、定时器或外部流程时，应放入职责匹配的独立模块。禁止把完整新功能继续堆进聚合大文件；US673 新功能使用 `drv_us673_<feature>.c`。不得借机搬迁无关旧代码。
2. **状态单一所有者**：每组可变状态只能由一个模块、一个明确执行上下文写入，并优先放在所属 `.c` 的私有 `static context`。其他模块通过语义 API、typed event 或只读快照访问；锁、`volatile` 和回调不能代替所有权。
3. **单一真值源**：同一事实不得同时保存在多个 flag、回调结果或跨层字段中；派生状态使用查询函数。修改已有双源状态时，只收敛本次触及的那一组。
4. **协议与业务分层**：UART、CIAS、HTTP、WebSocket、AT等协议层只做组/拆包、校验、长度检查、收发、日志和 `协议消息 -> 语义调用`；不得新增云、播放、录音、工厂等业务策略或直接推进业务状态机。
5. **控制面与数据面分离**：数据 handler 只做有界搬运、ring/queue游标、计数和背压，不改变模式、所有权或生命周期；控制 handler 负责 start/stop/reset/transition，不搬运大块数据。隔离职责不代表必须新增任务或 RTOS 队列。
6. **生命周期用枚举**：互斥阶段使用 `enum` 和集中 transition；禁止新增一组 `started/pending/done/stopping` 布尔值表达同一生命周期。bool 只表示彼此独立的能力或锁存事件。
7. **禁止条件汤**：业务分支内联最多引用两个状态事实；更多条件必须提炼为有业务名称的 predicate，或改为 `switch(state, event)`。同一业务条件出现两次即收口；参数和长度校验不受此限。
8. **不扩大共享状态**：功能私有状态不得进入公共 context、公共头或可变 `extern`。遵循本工程既有决定，不新建 `src/*_internal.h`；优先使用模块私有状态，确需跨 `.c` 时只暴露窄语义接口。
9. **依赖只向下**：driver 不得依赖 service/cloud/session/iot 业务模块；底层向上只报告语义事件，不持有上层业务对象。
10. **最小修改豁免**：既有行为的小修可以原地修改，但必须同时满足：不新增公开 API、协议命令、持久状态、任务、队列或定时器；不扩大跨层访问；不改变状态所有者。任一条件不满足，按新功能建立模块。禁止因规则而过度重构邻近代码。

评审出现以下任一项应退回：新功能继续增长聚合大文件；同一状态出现第二写入者；协议层新增业务策略；多个 bool 拼生命周期；数据 handler 修改 owner/mode；功能私有状态进入公共 context；控制帧和大块流数据新增无优先级竞争且没有背压说明。

提交或交付说明必须写清：状态所有者、控制入口、数据路径、协议映射和失败恢复。验证至少包含 `git diff --check` 与对应工程构建；新增协议或状态转换还需提供测试或可复现实机步骤。

沉淀新经验写回知识库(`lessons.md` 并同步更新其顶部触发表),不要写进 `ai_docs/`(已 gitignore)。
