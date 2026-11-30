# 文档导航

> [English](en/index.md) | 简体中文

本页是 JoyInside ESP32-S3 固件（v1.7.19）的全部文档入口，按 **入门 / 架构与协议 /
模块 API / 升级与运维 / 定制与发布 / 合规与贡献** 六组组织。所有链接均指向仓库内真实
存在的文件；相对路径以 `docs/` 为基准，指向仓库根目录时使用 `../`。

---

## 1. 概述

| 我想… | 从这里开始 |
|-------|-----------|
| 第一次编译、烧录、听设备说话 | [快速开始](quick-start.md) |
| 弄清项目是什么、包含哪些能力 | [关于 JoyInside](about-joyinside.md) |
| 理解上电到云端就绪的完整流程 | [启动与配网流程](boot-and-provisioning.md) |
| 查某个函数怎么调 | [API 参考](api-reference.md) |
| 现场设备出问题 | [FAQ](faq.md) |
| 提交代码或改文档 | [开发指南](development.md) |

文档正文为简体中文，英文镜像位于 `docs/en/`，与中文文档一一对应；修改任一侧内容时
请同步更新另一侧。每篇文首有语言切换行，文末标注文档版本与最后更新日期。

---

## 2. 入门

| 文档 | 内容 | 适合读者 |
|------|------|----------|
| [快速开始](quick-start.md) | 环境要求、硬件引脚、分区表、`idf.py` 构建烧录、`joyinside>` 控制台命令、自检步骤 | 首次接触本项目 |
| [关于 JoyInside](about-joyinside.md) | 项目定位、分层架构、核心特性、版本历史 | 评估 / 了解项目 |
| [启动与配网流程](boot-and-provisioning.md) | 上电 → 设备信息检查 → BLE 配网 → WiFi → 云端就绪的状态机与时序、失败排查 | 集成方、测试 |

---

## 3. 架构与协议

| 文档 | 内容 |
|------|------|
| [音频管线](audio-pipeline.md) | ES7210 采集 → AFE（唤醒/VAD/AEC/NS/AGC）→ OPUS 编码 → WSS 上行；下行 TTS/MP3 → 解码 → 播放；采样率/帧长/码率常量与提示音仲裁 |
| [UART 协议规范](uart-protocol.md) | 帧格式、全部命令字、载荷布局、物模型 TLV、产测指令 |
| [AI 云连接指南](Joyinside.md) | `main/joyinside/` 各文件职责、鉴权参数、WSS 建链与消息收发全流程 |
| [就近唤醒](prox-wakeup.md) | UDP 仲裁与 RMS 阈值、多设备竞争处理、BLE 就近唤醒路径 |

---

## 4. 模块 API

| 文档 | 内容 |
|------|------|
| [API 参考](api-reference.md) | 全项目公开接口速查与覆盖统计 |
| [Main 应用层 API](main.md) | `main/` 下全部模块的接口说明与示例 |
| [Components 组件 API](components.md) | `components/` 下全部模块的接口说明与示例 |
| [日志模块](log.md) | 分级日志、hex dump、自定义输出与级别控制 |
| [工具库](util.md) | KV、事件总线、定时器、环形缓冲 |
| [定时器与调度](scheduler.md) | 设备定时器、倒计时、调度器任务模型与并发约束 |
| [定时闹钟](cron-alarm.md) | cron 表达式、闹钟持久化与本地播放流程 |

---

## 5. 升级与运维

| 文档 | 内容 |
|------|------|
| [模组 OTA](OTA.md) | `main/ota/` 的 HTTP 下载、MD5 校验与 A/B 分区升级 |
| [MCU 固件升级](MCU_OTA.md) | 模组经 UART 向 MCU 下发固件的协商与 XModem 传输 |
| [调试工具](debug-tools.md) | UDP 双路录音与上位机、时延探针、任务/内存/Socket 监控、控制台命令 |
| [FAQ](faq.md) | 构建 / 烧录 / 配网 / 云连接 / 音频 / OTA / 性能 / 合规 27 个真实问题 |

---

## 6. 定制与发布

| 文档 | 内容 |
|------|------|
| [多厂商定制](vendor-customization.md) | 厂商差异对照、新增厂商步骤、语音资源与唤醒词、音量曲线 |
| [构建与发布](build-and-release.md) | 版本号、批量构建 `configs/*`、合并固件、产线烧录 |

---

## 7. 合规与贡献

| 文档 | 内容 |
|------|------|
| [开源合规说明](compliance.md) | 许可证、义务、兼容性风险与发布检查单 |
| [第三方组件清单](third-party.md) | SBOM：组件、版本、许可证与上游地址 |
| [开发指南](development.md) | 开发环境、代码风格、新增模块步骤、日志与错误码规范、提交与分支流程、检查命令 |
| [README](../README.md) | 项目总览、构建流程、目录结构与文档地图 |
| [CONTRIBUTING](../CONTRIBUTING.md) | 贡献流程、代码规范、PR 要求、DCO 签名 |
| [SECURITY](../SECURITY.md) | 安全漏洞的报告渠道与处理流程 |
| [CODE_OF_CONDUCT](../CODE_OF_CONDUCT.md) | 社区行为准则 |
| [CHANGELOG](../CHANGELOG.md) | 版本变更记录（Keep a Changelog 格式） |
| [NOTICE](../NOTICE) | 第三方组件版权与许可证声明 |

---

## 8. 按角色的阅读顺序

| 角色 | 建议顺序 |
|------|----------|
| 新加入的固件工程师 | 快速开始 → 启动与配网流程 → 开发指南 → 音频管线 → 调试工具 |
| 云端 / 协议对接方 | Joyinside → UART 协议规范 → API 参考 → FAQ |
| 硬件与声学调试 | 快速开始（引脚与分区）→ 音频管线 → 调试工具 → 就近唤醒 |
| 厂商定制与交付 | 多厂商定制 → 构建与发布 → OTA → MCU 固件升级 |
| 合规与法务审核 | 开源合规说明 → 第三方组件清单 → NOTICE → CHANGELOG |

---

## 9. 使用约定

1. **链接有效性**：所有文档链接都由 `python3 tools/docs/check_links.py` 校验，提交前
   必须通过；新增文档后同步更新本页。
2. **中英同步**：中文正文在 `docs/`，英文镜像在 `docs/en/`，两者由
   `python3 tools/docs/check_bilingual.py` 校验一一对应与代码块数量一致。
3. **代码一致性**：文档中的函数签名、宏、文件路径均与源码逐字一致；若发现不一致，
   以源码为准并按 [开发指南](development.md) 提 PR 修正。
4. **版本标注**：每篇文末标注文档版本与最后更新日期，发版时随 `main/version.h` 一并更新。

---

## 相关文档

- [快速开始](quick-start.md)
- [关于 JoyInside](about-joyinside.md)
- [开发指南](development.md)
- [FAQ](faq.md)
- [开源合规说明](compliance.md)
- [第三方组件清单](third-party.md)
- [贡献指南](../CONTRIBUTING.md)
- [安全策略](../SECURITY.md)

---

*文档版本：v1.7.19 · 最后更新：2026-11-23*
