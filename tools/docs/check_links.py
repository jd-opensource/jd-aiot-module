#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
# SPDX-License-Identifier: GPL-2.0-only
#
# This file is part of the JoyInside ESP32-S3 firmware.
# See the LICENSE and NOTICE files in the project root for details.
"""Markdown 死链检查 / Markdown link checker.

用法 / Usage:
    python3 tools/docs/check_links.py
    python3 tools/docs/check_links.py --include-third-party

检查 docs/、docs/en/、根目录 Markdown 以及自研组件 README 中的相对链接。
外部链接（http/https/mailto）不检查；图片链接同样校验文件是否存在。
第三方目录（managed_components、components/cJSON 等）默认跳过。
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]

SKIP_DIRS = {
    "managed_components",
    "build",
    "images",
    ".git",
    ".github",
    "components/cJSON",
    "components/uthash",
    "components/esp_cron/test",
    "components/esp_cron/examples",
    "components/esp_cron/library",
    "components/xcp_client/thirdparty",
}

LINK_RE = re.compile(r"\[[^\]]*\]\(([^)\s]+)\)")
CODE_FENCE_RE = re.compile(r"```.*?```", re.S)
INLINE_CODE_RE = re.compile(r"`[^`\n]*`")


def iter_markdown(include_third_party: bool) -> list[Path]:
    files: list[Path] = []
    for path in sorted(ROOT.rglob("*.md")):
        rel = path.relative_to(ROOT).as_posix()
        if any(rel == d or rel.startswith(d + "/") for d in SKIP_DIRS):
            if not include_third_party:
                continue
        files.append(path)
    return files


def strip_code(text: str) -> str:
    text = CODE_FENCE_RE.sub("", text)
    return INLINE_CODE_RE.sub("", text)


def check_file(path: Path) -> list[str]:
    errors: list[str] = []
    rel = path.relative_to(ROOT).as_posix()
    text = strip_code(path.read_text(encoding="utf-8", errors="replace"))
    for target in LINK_RE.findall(text):
        if target.startswith(("http://", "https://", "mailto:", "#")):
            continue
        target = target.split("#", 1)[0]
        if not target:
            continue
        target = target.replace("%20", " ")
        resolved = (path.parent / target).resolve()
        try:
            resolved.relative_to(ROOT.resolve())
        except ValueError:
            errors.append(f"{rel}: 链接跳出仓库: {target}")
            continue
        if not resolved.exists():
            errors.append(f"{rel}: 死链 -> {target}")
    return errors


def main() -> int:
    parser = argparse.ArgumentParser(description="Markdown link checker")
    parser.add_argument("--include-third-party", action="store_true",
                        help="同时检查第三方目录中的 Markdown")
    args = parser.parse_args()

    files = iter_markdown(args.include_third_party)
    errors: list[str] = []
    for path in files:
        errors.extend(check_file(path))

    if errors:
        print(f"检查 {len(files)} 个 Markdown 文件，发现 {len(errors)} 个死链：")
        for err in errors:
            print(f"  - {err}")
        return 1

    print(f"检查 {len(files)} 个 Markdown 文件，未发现死链。")
    return 0


if __name__ == "__main__":
    sys.exit(main())
