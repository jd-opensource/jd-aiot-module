# 贡献指南

> [English](#contributing-english) | 简体中文

感谢你关注 JoyInside ESP32-S3 固件！本文说明参与本项目的流程与约定。

---

## 1. 行为准则

参与本项目即表示你同意遵守 [行为准则](CODE_OF_CONDUCT.md)。请保持专业、友善、
就事论事的沟通方式。

## 2. 报告问题

- **功能缺陷 / 使用问题**：在仓库 Issues 中提交，请附上：
  - 固件版本（`main/version.h` 中的 `FIRM_VERSION`）与厂商配置（`configs/sdkconfig.*`）；
  - ESP-IDF 版本、编译命令与完整报错日志；
  - 复现步骤与期望行为；串口日志请用代码块包裹。
- **安全漏洞**：**不要**公开提交 Issue，请按 [安全策略](SECURITY.md) 私下报告。
- **许可证 / 合规问题**：请阅读 [开源合规说明](docs/compliance.md)，并在 Issue 中
  标注 `compliance` 标签。

## 3. 开发环境

```bash
# 1. 准备 ESP-IDF v5.5.x
. $IDF_PATH/export.sh

# 2. 克隆仓库
git clone <repo-url> joyinside-esp32s3-tk
cd joyinside-esp32s3-tk

# 3. 选择配置（以默认配置为例）
cp configs/sdkconfig.default sdkconfig

# 4. 编译
idf.py set-target esp32s3
idf.py build
```

详细步骤见 [快速开始](docs/quick-start.md)。

## 4. 分支与提交

| 分支 | 用途 |
|------|------|
| `main` | 稳定主线 |
| `v1.x.0` | 版本维护分支 |
| `feat/*`、`fix/*` | 功能 / 修复分支，合入后删除 |

提交信息沿用现有风格：`<type>(<scope>): <subject>`，例如：

```text
feat(uart_protocol): support COMBINATION property parse
fix(wifi_manager): change freertos timer to esp_timer
docs(compliance): add third-party inventory
```

常用 `type`：`feat`、`fix`、`docs`、`build`、`pref`（性能）、`chore`、`test`。

每个提交需带 DCO 签名：

```bash
git commit -s -m "fix(audio): correct frame length"
```

`Signed-off-by` 表示你确认自己有权提交该代码，并同意以 **GPL-2.0-only** 授权。

## 5. 代码规范

- C 代码使用 4 空格缩进、`snake_case` 命名；对外符号按模块加前缀
  （`joyinside_`、`xcp_`、`wifi_manager_` 等）；
- 头文件使用 `#ifndef __XXX_H__` 形式保护，公开接口需有 Doxygen 注释；
- 错误码统一使用 `joyinside_err_t` / `joyinside_err.h`；
- 日志使用 `joyinside_log_*` 宏，禁止直接 `printf` 到串口；
- 新增 `.c` 文件必须加入对应 `CMakeLists.txt` 的 `SRCS`；
- 新增 Kconfig 选项需在 `main/Kconfig.projbuild` 中给出默认值与帮助文本。

## 6. 许可证头与第三方代码

- 新增自研文件必须带 SPDX 头，可执行
  `python3 tools/compliance/add_license_headers.py` 自动补齐；
- 引入第三方代码前，请在 PR 中说明来源、版本与许可证，并把许可证全文放入
  `LICENSES/`、更新 `NOTICE` 与 `docs/third-party.md`；
- 修改 Apache-2.0 等第三方代码时，必须在被修改文件中加"Modified by JD.com, Inc."
  声明，并维护该组件的 `MODIFICATIONS.md`。

## 7. 文档

- 代码变更若影响接口、配置或流程，必须同步更新 `docs/` 下对应文档；
- 中文文档位于 `docs/`，英文镜像位于 `docs/en/`，两者需同步修改；
- 提交前运行死链检查（见 [开发指南](docs/development.md)）。

## 8. 提交前检查

```bash
# 合规检查（版权头 / 敏感信息 / 许可证文件 / NOTICE 覆盖）
python3 tools/compliance/check_headers.py

# 文档死链检查（脚本由 docs/development.md 提供）
python3 tools/docs/check_links.py

# 编译验证（至少一个厂商配置）
idf.py build
```

## 9. Pull Request 要求

- 一个 PR 只做一件事，附带变更说明与验证方式；
- 涉及硬件或音频效果的改动，请附测试记录（设备型号、固件配置、日志）；
- CI 必须通过（合规检查 + 构建）；
- 由至少一名维护者 Review 后合入。

---

# Contributing (English)

Thanks for your interest in the JoyInside ESP32-S3 firmware!

## Code of Conduct

By participating you agree to follow our [Code of Conduct](CODE_OF_CONDUCT.md).

## Reporting Issues

- **Bugs / usage questions**: open a GitHub Issue and include the firmware version
  (`FIRM_VERSION` in `main/version.h`), the vendor config used from `configs/`,
  your ESP-IDF version, build command, full logs, and reproduction steps.
- **Security vulnerabilities**: do **not** open a public issue. Follow
  [SECURITY.md](SECURITY.md).
- **Licensing / compliance**: read [docs/en/compliance.md](docs/en/compliance.md)
  and tag the issue with `compliance`.

## Development Setup

```bash
. $IDF_PATH/export.sh
git clone <repo-url> joyinside-esp32s3-tk && cd joyinside-esp32s3-tk
cp configs/sdkconfig.default sdkconfig
idf.py set-target esp32s3
idf.py build
```

See [Quick Start](docs/en/quick-start.md) for details.

## Branches and Commits

Use `<type>(<scope>): <subject>` commit messages (`feat`, `fix`, `docs`, `build`,
`pref`, `chore`, `test`) and sign off every commit:

```bash
git commit -s -m "fix(audio): correct frame length"
```

The `Signed-off-by` trailer certifies that you have the right to submit the code
under **GPL-2.0-only** (Developer Certificate of Origin 1.1).

## Coding Rules

- 4-space indentation, `snake_case`, module prefixes for public symbols.
- Public headers use include guards and Doxygen comments.
- Use `joyinside_err_t` error codes and `joyinside_log_*` logging macros.
- Register new source files in the matching `CMakeLists.txt`.

## License Headers and Third-Party Code

Every new first-party file needs an SPDX header; run
`python3 tools/compliance/add_license_headers.py`. When adding third-party code,
state its origin, version and license in the PR, add the license text to
`LICENSES/`, and update `NOTICE` plus `docs/third-party.md`. Modified upstream
files must carry a prominent modification notice.

## Documentation

Update the matching document under `docs/` (Chinese) and `docs/en/` (English)
whenever you change an interface, configuration or flow.

## Before You Submit

```bash
python3 tools/compliance/check_headers.py
python3 tools/docs/check_links.py
idf.py build
```

## Pull Requests

Keep one logical change per PR, describe how it was verified, and make sure CI
(compliance + build) passes. At least one maintainer review is required.

---

## 相关文档 / Related

- [行为准则](CODE_OF_CONDUCT.md)
- [安全策略](SECURITY.md)
- [开发指南](docs/development.md)
- [开源合规说明](docs/compliance.md)
- [文档导航](docs/index.md)
