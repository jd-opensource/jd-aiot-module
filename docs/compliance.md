# 开源合规说明

> [English](en/compliance.md) | 简体中文

本文说明 JoyInside ESP32-S3 固件（以下简称"本项目"）的开源许可证、第三方组件义务、
敏感信息处理方式，以及发布前必须完成的合规检查。本文面向项目维护者、法务审核人员
和二次开发者。

---

## 1. 许可证

| 项目 | 内容 |
|------|------|
| 项目许可证 | **GNU General Public License v2.0 only**（`GPL-2.0-only`） |
| 许可证全文 | [`LICENSE`](../LICENSE)、[`LICENSES/GPL-2.0-only.txt`](../LICENSES/GPL-2.0-only.txt) |
| 版权主体 | `JD.com, Inc.` |
| 版权年份 | 2025-2026（以各文件 SPDX 头为准） |
| SPDX 标识 | `GPL-2.0-only` |

> **注意**：本项目不使用 "or later"（`GPL-2.0-or-later`）表述。若未来需要放宽到
> GPL-3.0，必须由版权方（JD.com, Inc.）统一决策并更新全部文件头、`LICENSE` 与
> `NOTICE`，不能由第三方单方面变更。

### 1.1 文件头规范

所有由本项目原创的源文件（`.c` / `.h` / `.sh` / `.py` / `CMakeLists.txt` /
`Kconfig*`）必须在文件顶部包含 SPDX 头：

```c
/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */
```

脚本类文件使用 `#` 注释，Windows 批处理使用 `REM`。新增文件可通过
`tools/compliance/add_license_headers.py` 自动补齐，提交前用
`tools/compliance/check_headers.py` 校验。

### 1.2 第三方文件的处理原则

- **不得**在第三方文件上添加 GPL-2.0 头，也不得删除其原有版权与许可证声明；
- 第三方组件目录（`components/cJSON`、`components/uthash`、`components/esp_cron`、
  `components/esp_lcd_nv3022b`、`components/sr_ringbuf`、
  `components/xcp_client/thirdparty/*`、`managed_components/*`）保持上游许可证头；
- 对 Apache-2.0 组件的修改，必须在被修改文件中加入醒目的"已修改"声明，
  并在该组件目录下维护 `MODIFICATIONS.md`（参考 `components/esp_cron/MODIFICATIONS.md`）。

---

## 2. 许可证兼容性分析与已知风险

> 本节是技术层面的合规风险提示，不构成法律意见。正式对外发布前应由法务复核。

### 2.1 主要风险：Apache-2.0 依赖与 GPL-2.0 的组合

本项目静态链接了多个 Apache-2.0 组件：

| 组件 | 许可证 | 来源 |
|------|--------|------|
| ESP-IDF v5.5.x | Apache-2.0（部分组件为 BSD/MIT） | 构建时依赖 |
| `espressif/esp_codec_dev` | Apache-2.0 | 构建时依赖 |
| `espressif/esp_websocket_client` | Apache-2.0 | 构建时依赖 |
| `espressif/gmf_ai_audio`、`esp_audio_codec` 等 GMF 组件 | Apache-2.0 | 构建时依赖 |
| `espressif/button` | Apache-2.0 | 构建时依赖 |
| `components/esp_cron`（含 ccronexpr） | Apache-2.0 | 仓库内 |
| `components/esp_lcd_nv3022b` | Apache-2.0 | 仓库内 |

自由软件基金会（FSF）的立场是 **Apache-2.0 与 GPL-2.0 不兼容**（Apache-2.0 的专利
终止条款与 indemnity 条款构成了 GPL-2.0 §7 之外的额外限制）。因此"整个固件以
GPL-2.0 分发"在法律上存在争议。

**可选的处理方式**（需法务决策）：

1. **保持现状 + 明确范围**：声明项目原创代码采用 GPL-2.0-only，第三方组件仍按其
   自身许可证分发，`NOTICE` 与 `LICENSES/` 完整列明。这是业界常见做法，但并未消除
   组合层面的解释风险。
2. **改用 Apache-2.0**：与 ESP-IDF 生态及全部 Apache-2.0 依赖一致，兼容性最清晰。
   需要版权方统一决策并替换 `LICENSE`、全部 SPDX 头。
3. **双许可证**：原创代码同时提供 GPL-2.0-only 与 Apache-2.0，由使用者选择，可缓解
   下游集成障碍，但不能消除 GPL 分支自身的组合问题。

在法务给出结论前，**对外发布必须同时附带 `NOTICE` 和 `LICENSES/` 目录**，不得只
提供 `LICENSE`。

### 2.2 Espressif 限制性许可证

以下组件使用 Espressif 自有许可证，含**使用领域限制**（仅限 Espressif 产品）：

| 组件 | 许可证 | 限制 |
|------|--------|------|
| `managed_components/espressif__esp-sr` | Espressif MIT | 仅授权在 Espressif 产品上使用 |
| `components/sr_ringbuf` | Espressif MIT | 同上 |
| `managed_components/jason-mao__av_processor` | Espressif Modified MIT | 仅限 Espressif 产品，禁止为非 Espressif 产品再分发 |
| `shootao/esp_elastic_pcm_buffer` | Espressif Modified MIT | 同上 |

这类"领域限制"同样不属于 GPL 兼容的自由许可证。由于本项目目标硬件为 ESP32-S3
（Espressif 产品），**在 Espressif 硬件上使用不受影响**；但：

- 不得把本固件移植到非 Espressif 芯片后继续分发包含上述组件的二进制；
- 若需要支持非 Espressif 硬件，必须移除或替换这些组件，并重新评估许可证。

### 2.3 其他注意事项

- **OpenSSL/SSLeay 许可证**：`components/xcp_client/thirdparty/curve25519/source/sha512.c`
  源自 OpenSSL，含广告条款（要求保留 acknowledgement）。本项目已在 `NOTICE` 中保留
  相应声明。
- **商标**：`JD`、`JoyInside` 等标识是 JD.com, Inc. 的商标。GPL-2.0 不授予商标许可，
  二次分发时不得暗示官方背书。
- **音频资源**：`voice/` 下标明厂商提供的提示音版权归各厂商，见
  [`voice/README.md`](../voice/README.md)。

---

## 3. 敏感信息与凭据处理

开源发布前已完成以下清理：

| 项目 | 处理方式 |
|------|----------|
| 示例设备长期私钥（`components/xcp_client/src/xcp_demo.h` 的 `DEVICELTSK`） | 已替换为占位符，凭据需从 JoyInside 控制台重新申请 |
| 产品凭据（`main/joyinside/params.h` 的 APPID / AccessKey） | 已删除，改为通过 UART `0x0201` / `setpid` / NVS 下发 |
| 默认产品凭据（`main/main.c` 的 `ACCESSKEY_ID` / `ACCESSKEY_SECRET` / `DEV_PID`） | 已清空并加保护：未配置时不写入任何凭据 |
| 颜色网关签名密钥（`main/xiot_cloud/color_request.c`、`public_config.c`） | 已移除；未配置时颜色请求直接返回错误，不影响主流程 |
| 测试设备证书/私钥/token（`main/dev_info/dev_info.c` 的 `TEST` 分支） | 已清空为占位符 |
| 内网域名 `coding.jd.com` 子模块引用（`components/xcp_client/.gitmodules`） | 已删除该文件 |
| 内网测试服务器 IP | 已替换为示例域名或 `127.0.0.1` |
| 个人开发机地址（`main/audio/udp_sender.c`） | 已改为回环地址占位 |

**提交前自查**（建议加入 CI）：

```bash
# 1. 全量合规检查（版权头 / 敏感内容 / 许可证文件 / NOTICE 覆盖）
python3 tools/compliance/check_headers.py

# 2. 手工扫描常见凭据关键字
grep -rniE "(password|secret|api[_-]?key|access[_-]?key|private[_-]?key)" \
     --include='*.c' --include='*.h' --include='*.py' --include='*.sh' \
     main components tools | grep -viE "key_(len|size|id|type)|#define"
```

**禁止**提交：

- 真实产品的 PID、AccessKey、AccessKey Secret、设备私钥、证书私钥；
- 内网地址、内部工单号、未公开的产品代号；
- `sdkconfig`、`sdkconfig.old` 等包含本地路径或个人配置的生成文件（已在 `.gitignore` 中忽略）。

---

## 4. 分发义务

### 4.1 源码分发

- 保留 `LICENSE`、`NOTICE`、`LICENSES/` 及全部第三方版权头；
- 保留 `components/esp_cron/MODIFICATIONS.md` 等修改声明；
- 若修改了本项目代码，需在显著位置说明修改内容与日期（GPL-2.0 §2(a)）。

### 4.2 二进制分发（固件）

GPL-2.0 要求随二进制提供**对应的完整源码**（§3）。除此之外：

1. 随固件提供 `NOTICE` 与 `LICENSES/` 中的全部许可证文本；
2. 提供构建时依赖的准确版本清单（`dependencies.lock`，见下节）；
3. 若固件中包含 Espressif 限制性许可组件，产品必须基于 Espressif 芯片；
4. 在设备说明书或关于页面提供获取源码的方式（仓库地址或许可方提供的书面要约）。

### 4.3 版本锁定

`dependencies.lock` 默认被 `.gitignore` 忽略，但**发布版本的源码包必须包含它**，
以便第三方组件版本可复现、可审计：

```bash
idf.py reconfigure        # 生成 dependencies.lock
git add -f dependencies.lock
```

---

## 5. 贡献者流程

- 接受贡献前，贡献者需确认其有权提交该代码，并同意以 GPL-2.0-only 授权；
- 提交信息中注明代码来源；引入第三方代码必须在 PR 中说明许可证并提供许可证文本；
- 详细流程见 [`CONTRIBUTING.md`](../CONTRIBUTING.md)。

---

## 6. 发布检查单

发布（尤其是对外二进制发布）前逐项确认：

- [ ] `python3 tools/compliance/check_headers.py` 通过
- [ ] `NOTICE` 已包含本次新增/升级的全部第三方组件
- [ ] `LICENSES/` 中具备对应许可证全文
- [ ] `dependencies.lock` 已用 `git add -f` 纳入发布包
- [ ] `docs/third-party.md` 的版本表与实际依赖一致
- [ ] 无真实凭据、内网地址、个人隐私信息
- [ ] 第三方组件的修改声明（`MODIFICATIONS.md`）已更新
- [ ] `README`、`CHANGELOG` 中的版本号与 `main/version.h` 一致
- [ ] 法务已确认 §2 中的许可证兼容性结论

---

## 7. 合规工具

| 工具 | 用途 |
|------|------|
| `tools/compliance/check_headers.py` | 校验 SPDX 头、敏感内容、许可证文件、`NOTICE` 覆盖 |
| `tools/compliance/add_license_headers.py` | 为新增自研文件补齐 SPDX 头（幂等） |
| `.github/workflows/compliance.yml` | CI 中自动执行合规检查 |

---

## 8. 第三方组件

完整的组件清单、版本、许可证与上游地址见 [`third-party.md`](third-party.md)。

---

## 相关文档

- [第三方组件清单](third-party.md)
- [构建与发布](build-and-release.md)
- [贡献指南](../CONTRIBUTING.md)
- [安全策略](../SECURITY.md)
- [文档导航](index.md)

---

*文档版本：v1.7.19 · 最后更新：2026-11-23*
