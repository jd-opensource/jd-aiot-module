# 安全策略 / Security Policy

> 简体中文 | [English](#security-policy-english)

## 支持的版本

| 版本 | 安全更新 |
|------|----------|
| 1.7.x | ✅ 支持 |
| 1.6.x 及更早 | ❌ 不再维护 |

## 报告漏洞

**请勿通过公开 Issue、讨论区或 PR 披露安全问题。**

推荐方式：

1. 使用仓库的 **Security → Report a vulnerability**（GitHub Private Security
   Advisory）私下提交；
2. 若无法使用该渠道，请先通过仓库 Issue 联系维护者，仅说明"需要私下安全通道"，
   不要在 Issue 中透露漏洞细节；
3. 报告中请包含：受影响版本、硬件与配置、复现步骤、影响评估、可能的修复建议。

## 响应流程

| 阶段 | 目标时间 |
|------|----------|
| 确认收到 | 3 个工作日内 |
| 初步评估与定级 | 7 个工作日内 |
| 修复与披露协调 | 依据严重程度，通常 30 天内 |

修复发布后，我们会在 CHANGELOG 与 Release Notes 中致谢报告者（除非你要求匿名）。

## 范围

**在范围内**

- 固件本身的漏洞：内存越界、空指针、整数溢出、竞态、栈溢出；
- 鉴权与密钥处理：JWT/HMAC 校验、设备密钥存储、BLE 配网 TLS 会话；
- 远程攻击面：WSS 云端消息解析、UART 协议帧解析、XModem OTA、HTTP 下载；
- 敏感信息泄露：凭据硬编码、日志泄露密钥、调试接口暴露。

**不在范围内**

- 需要物理接触设备且需要拆机/调试器才能利用的问题（除非可导致密钥提取）；
- 第三方组件（ESP-IDF、ESP-SR、cJSON 等）自身的漏洞——请直接报告给上游，
  我们会在依赖升级时跟进；
- 依赖用户自行配置的弱口令、开放网络等环境问题；
- 社会工程学与拒绝服务（除非影响量产的固件稳定性）。

## 安全开发要求

- 禁止在仓库中提交真实设备私钥、AccessKey、证书私钥（参考
  [开源合规说明](docs/compliance.md) 第 3 节）；
- 解析外部输入（WSS、UART、HTTP）必须做长度与类型校验；
- 新增依赖需评估其安全维护状态；
- 修复安全问题后，在 CHANGELOG 中以 `Security` 分类记录。

## 披露政策

我们遵循**协调披露**原则：在修复版本发布前，请勿公开漏洞细节。我们承诺在
修复版本发布后 90 天内完成公开披露，并与报告者协商致谢方式。

---

# Security Policy (English)

## Supported Versions

| Version | Security fixes |
|---------|----------------|
| 1.7.x | ✅ Supported |
| 1.6.x and earlier | ❌ End of life |

## Reporting a Vulnerability

**Do not disclose security issues through public issues, discussions or pull
requests.**

Please use the repository's **Security → Report a vulnerability** (GitHub
Private Security Advisory). If that channel is unavailable, contact the
maintainers through the issue tracker only to request a private channel — never
include vulnerability details in a public issue.

Include the affected version, hardware and configuration, reproduction steps,
impact assessment, and any suggested fix.

## Response Targets

| Stage | Target |
|-------|--------|
| Acknowledgement | 3 business days |
| Triage and severity | 7 business days |
| Fix and coordinated disclosure | typically within 30 days, depending on severity |

Reporters are credited in the CHANGELOG and release notes unless anonymity is
requested.

## Scope

**In scope:** memory corruption, null dereference, integer overflow, races and
stack overflows in the firmware; authentication and key handling (JWT/HMAC, BLE
provisioning TLS); remote attack surface (WSS message parsing, UART framing,
XModem OTA, HTTP download); credential leakage.

**Out of scope:** issues requiring physical disassembly (unless they lead to key
extraction); vulnerabilities in third-party components (report upstream; we
follow up through dependency updates); environment issues such as weak user
passwords; social engineering and pure denial of service.

## Coordinated Disclosure

We follow coordinated disclosure. Please do not publish details before a fixed
release is available. We aim to publish an advisory within 90 days of the fix.

---

## 相关文档 / Related

- [开源合规说明](docs/compliance.md)
- [贡献指南](CONTRIBUTING.md)
- [文档导航](docs/index.md)
