# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

> 本文件是**薄壳指路**,不内联架构。遵循用户全局 CLAUDE.md 的四载体分工(codegraph=结构 / memory=原子 gotcha / 知识库=成体系文档 / CLAUDE.md=纪律+指路),此处只给"代码在哪、怎么编、去哪看"。

## 代码位置(最重要)

`D:\Work\joyinside_demo\` **根目录就是 ESP-IDF 工程**(clean-room 重写,进行中):`main/` + `components/`(app_core/app_system/svc_*/drv_* + 复用件)+ sdkconfig/partitions.csv/voice。架构地图 + 进度锚 + 剩余工作见根目录 **`HANDOFF.md`**(单一入口,先读它;已合并原 Architecture.md + REFACTOR-TODO.md)。

`temp_code/` 是**旧代码,仅作重写参照,已 gitignore,重写完删除**——不要在它上面改代码。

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
- `temp_code/` 顶层脚本:`build_all.sh`(批量构建)、`merge_all.sh`(生成含 US673 固件的组合 OTA 包)。
- voice 提示音分区来自 SPIFFS:顶层 `CMakeLists.txt` 用 `CONFIG_VOICE_PATH`(定义于 `main/Kconfig.projbuild`,如 `"voice/default"`)。缺 `Kconfig.projbuild` → 该值为空 → `spiffs_voice_bin` 步骤报错。

## 双芯片固件 / OTA(发版必读)

`temp_code/` 顶层随附两份 US673 固件,**同版本、封装不同、不可互换**:

- `US673A6_..._<日期>.fw` — **整包固件**(引导+双 bank 完整镜像),首次量产/救砖,用芯片厂商串口烧录工具直烧。
- `US673A6_..._<日期>_byle_ota.bin` — **OTA 升级镜像**,不能当整包直烧;被 `merge_all.sh` 拼进组合 OTA 包,随 ESP32 经 CIAS 串口透传升级。
- **ESP32 与 US673 固件须成对同版本升级**,避免协议/命令字不匹配。

分支:`S3-2-Master`(激进主线,追新)/ `S3-2.0.X`(稳定候选,上量产)。**分区表随板型/分支不同**(AMOLED 分支重划过),动分区前先确认当前分支。

## 架构 / 坑 去哪看(懒加载,别预读)

**开工纪律**:新窗口/新任务**只读 `HANDOFF.md`** 一份就够了(架构+进度+剩余工作)。知识库文档(overview/lessons/设备初始化流程)是"卡住了才查"的 FAQ,**禁止开工时整份预读**——lessons 按顶部触发表关键词 **grep 只读命中小节**。结构事实走 codegraph,不翻文档。

工程的经验/流程文档**不在本仓库**,在独立知识库 `D:\Work\knowledge-base\projects\joyinside-esp32s3-tk\`:

- **卡住/排查/进风险区**(播放/音频/网络/并发/OTA/低功耗)时:扫 `lessons.md` **顶部触发表**,按关键词**只读命中小节**,无关的坑不要读。
- **排查开机/初始化/上云时序**:读 `设备初始化流程.md`。
- **符号位置/调用关系/签名**:走 codegraph(不在文档里找);**注意 `.codegraph/` 尚未初始化**,需要时先 `codegraph init -i`。
- **原子 gotcha/因果**:走 memory。

沉淀新经验写回知识库(`lessons.md` 并同步更新其顶部触发表),不要写进 `temp_code/ai_docs/`(已 gitignore)。
