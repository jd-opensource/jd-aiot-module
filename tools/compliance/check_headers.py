#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
# SPDX-License-Identifier: GPL-2.0-only
#
# This file is part of the JoyInside ESP32-S3 firmware.
# See the LICENSE and NOTICE files in the project root for details.
"""开源合规检查脚本 / Open-source compliance checker.

用法 / Usage:
    python3 tools/compliance/check_headers.py            # 全量检查
    python3 tools/compliance/check_headers.py --quiet    # 只输出失败项

检查项 / Checks:
    1. 自研源文件均带 SPDX 版权头（GPL-2.0-only + JD.com, Inc.）
    2. 自研源文件不含 "All rights reserved"、内网域名/地址
    3. 第三方组件的许可证文件齐全
    4. NOTICE 覆盖全部随仓库分发的第三方组件
    5. 自研文件未声明与项目不一致的许可证（如 Apache-2.0）

退出码 / Exit code: 0 通过，1 失败。
"""

from __future__ import annotations

import argparse
import fnmatch
import os
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]

COPYRIGHT_HOLDER = "JD.com, Inc."
LICENSE_ID = "GPL-2.0-only"

# 自研目录（相对仓库根）
FIRST_PARTY_DIRS = [
    "main",
    "components/battery",
    "components/joyinside_log",
    "components/joyinside_util",
    "components/nimble_app",
    "components/wifi_manager",
    "components/xmodem",
    "components/xcp_client/src",
    "components/xcp_client/thirdparty/socket",
    "third_party/images",
    "tools",
]

# 第三方目录（相对仓库根），其中的文件保留上游许可证头
THIRD_PARTY_DIRS = [
    "components/cJSON",
    "components/uthash",
    "components/esp_cron",
    "components/esp_lcd_nv3022b",
    "components/sr_ringbuf",
    "components/xcp_client/thirdparty/ed25519",
    "components/xcp_client/thirdparty/curve25519",
    "managed_components",
]

SOURCE_SUFFIXES = {".c", ".h", ".cpp", ".hpp", ".cc", ".sh", ".py"}

# 随仓库分发的第三方文件（保留上游许可证头，不做 GPL 头检查）
EXEMPT_FILES = {
    "main/scheduler/utlist.h",  # uthash/utlist，BSD-1-Clause
}
SOURCE_NAMES = {"CMakeLists.txt"}

# 每个随仓库分发的第三方组件都必须在 NOTICE 中出现
REQUIRED_NOTICE_COMPONENTS = [
    "cJSON",
    "uthash",
    "esp_cron",
    "ccronexpr",
    "esp_lcd_nv3022b",
    "sr_ringbuf",
    "ed25519",
    "curve25519",
    "esp-sr",
    "av_processor",
]

# 必须存在的第三方许可证文件
REQUIRED_LICENSE_FILES = [
    "LICENSE",
    "components/cJSON/LICENSE",
    "components/uthash/LICENSE",
    "components/esp_cron/LICENSE.txt",
    "components/esp_cron/library/ccronexpr/LICENSE.txt",
    "components/xcp_client/thirdparty/ed25519/license.txt",
    "components/xcp_client/thirdparty/curve25519/include/curve25519_dh.h",
    "managed_components/espressif__esp-sr/LICENSE",
    "managed_components/jason-mao__av_processor/LICENSE",
    # 许可证全文目录
    "LICENSES/GPL-2.0-only.txt",
    "LICENSES/Apache-2.0.txt",
    "LICENSES/MIT.txt",
    "LICENSES/MIT-Unity.txt",
    "LICENSES/MIT-curve25519.txt",
    "LICENSES/BSD-1-Clause.txt",
    "LICENSES/Zlib.txt",
    "LICENSES/OpenSSL-SSLeay.txt",
    "LICENSES/Espressif-MIT.txt",
    "LICENSES/Espressif-Modified-MIT.txt",
]

FORBIDDEN_PATTERNS = [
    (re.compile(r"All rights reserved"), "'All rights reserved'（与 GPL-2.0 声明冲突）"),
    (re.compile(r"(?i)(secret|password|passwd|private[_-]?key|access[_-]?key)[a-z0-9_]*\s*[:=]\s*\"[0-9a-fA-F]{16,}\""),
     "疑似硬编码凭据（密钥/口令）"),
    (re.compile(r"BEGIN [A-Z ]*PRIVATE KEY"), "私钥内容"),
    (re.compile(r"coding\.jd\.com"), "内网域名 coding.jd.com"),
    (re.compile(r"\b(10|172\.(1[6-9]|2[0-9]|3[01])|192\.168)\.\d{1,3}\.\d{1,3}\b"),
     "内网 IP 地址"),
]

# 自研文件允许出现的许可证标识（第三方许可证头不得出现在自研文件中）
ALLOWED_LICENSE_IDS = {"GPL-2.0-only"}


def is_first_party_source(path: Path) -> bool:
    rel = path.relative_to(ROOT).as_posix()
    if any(rel == d or rel.startswith(d + "/") for d in THIRD_PARTY_DIRS):
        return False
    if not any(rel == d or rel.startswith(d + "/") for d in FIRST_PARTY_DIRS):
        return False
    if rel in EXEMPT_FILES:
        return False
    if path.suffix in SOURCE_SUFFIXES:
        return True
    return path.name in SOURCE_NAMES or fnmatch.fnmatch(path.name, "Kconfig*")


def iter_first_party_sources() -> list[Path]:
    files: list[Path] = []
    for d in FIRST_PARTY_DIRS:
        base = ROOT / d
        if not base.is_dir():
            continue
        for path in sorted(base.rglob("*")):
            if path.is_file() and is_first_party_source(path):
                files.append(path)
    # 顶层自研脚本与构建文件
    for name in ["build_all.sh", "merge_all.sh", "build_all.py", "CMakeLists.txt"]:
        p = ROOT / name
        if p.is_file():
            files.append(p)
    return files


def read_text(path: Path) -> str:
    return path.read_text(encoding="utf-8", errors="replace")


def check_headers(files: list[Path]) -> list[str]:
    errors: list[str] = []
    for path in files:
        rel = path.relative_to(ROOT).as_posix()
        text = read_text(path)
        head = "\n".join(text.splitlines()[:12])
        if LICENSE_ID not in head:
            errors.append(f"{rel}: 缺少 SPDX-License-Identifier: {LICENSE_ID}")
        if "SPDX-FileCopyrightText" not in head:
            errors.append(f"{rel}: 缺少 SPDX-FileCopyrightText")
        elif COPYRIGHT_HOLDER not in head:
            errors.append(f"{rel}: 版权主体应为 {COPYRIGHT_HOLDER}")
        for sid in re.findall(r"SPDX-License-Identifier:\s*([^\s*\n]+)", head):
            if sid not in ALLOWED_LICENSE_IDS:
                errors.append(f"{rel}: 自研文件声明了非预期许可证 {sid}")
    return errors


def check_forbidden(files: list[Path]) -> list[str]:
    errors: list[str] = []
    for path in files:
        rel = path.relative_to(ROOT).as_posix()
        # 合规工具自身包含规则关键字，跳过以免自检误报
        if rel.startswith("tools/compliance/"):
            continue
        for lineno, line in enumerate(read_text(path).splitlines(), 1):
            for pattern, desc in FORBIDDEN_PATTERNS:
                # 允许在第三方来源说明段落里出现域名，但源码中不允许
                if pattern.search(line):
                    errors.append(f"{rel}:{lineno}: 命中{desc}: {line.strip()[:80]}")
    return errors


def check_licenses() -> list[str]:
    errors: list[str] = []
    for rel in REQUIRED_LICENSE_FILES:
        if not (ROOT / rel).is_file():
            errors.append(f"缺少第三方许可证文件: {rel}")
    return errors


def check_notice() -> list[str]:
    errors: list[str] = []
    notice = ROOT / "NOTICE"
    if not notice.is_file():
        return ["缺少 NOTICE 文件"]
    text = read_text(notice).lower()
    for comp in REQUIRED_NOTICE_COMPONENTS:
        if comp.lower() not in text:
            errors.append(f"NOTICE 未列明第三方组件: {comp}")
    return errors


def main() -> int:
    parser = argparse.ArgumentParser(description="JoyInside open-source compliance checker")
    parser.add_argument("--quiet", action="store_true", help="仅输出失败项")
    args = parser.parse_args()

    files = iter_first_party_sources()
    sections = [
        ("SPDX 版权头", check_headers(files)),
        ("敏感/禁用内容", check_forbidden(files)),
        ("第三方许可证文件", check_licenses()),
        ("NOTICE 覆盖", check_notice()),
    ]

    total = 0
    for title, errors in sections:
        if errors:
            total += len(errors)
            print(f"\n[{title}] {len(errors)} 项失败")
            for err in errors:
                print(f"  - {err}")
        elif not args.quiet:
            print(f"[{title}] 通过")

    if total:
        print(f"\n合规检查失败：共 {total} 项。")
        return 1
    if not args.quiet:
        print(f"\n合规检查通过：{len(files)} 个自研文件。")
    return 0


if __name__ == "__main__":
    sys.exit(main())
