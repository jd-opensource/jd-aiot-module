#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
# SPDX-License-Identifier: GPL-2.0-only
#
# This file is part of the JoyInside ESP32-S3 firmware.
# See the LICENSE and NOTICE files in the project root for details.
"""中英文文档一致性检查 / Bilingual documentation checker.

用法 / Usage:
    python3 tools/docs/check_bilingual.py

检查项 / Checks:
    1. docs/ 下每篇中文文档都存在 docs/en/ 同名英文镜像；
    2. docs/en/ 下没有多余文件；
    3. 中英文文档的代码块数量一致；
    4. 英文镜像不含中文正文（语言切换行、专有名词除外）；
    5. 中文文档首行有语言切换链接，英文镜像首行有回链。
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
DOCS = ROOT / "docs"
DOCS_EN = DOCS / "en"

# 允许出现在英文文档中的中文（语言切换、产品名、厂商名）
ALLOWED_CJK = [
    "简体中文",
    "你好，东东",
    "你好东东",
    "小好小好",
    "小童小童",
    "魔镜魔镜",
    "艾力斯特",
    "添康",
]

CJK_RE = re.compile(r"[\u4e00-\u9fff]")
CODE_FENCE_RE = re.compile(r"```.*?```", re.S)
INLINE_CODE_RE = re.compile(r"`[^`\n]*`")


def zh_docs() -> list[Path]:
    return sorted(p for p in DOCS.glob("*.md") if p.is_file())


def fence_count(text: str) -> int:
    return sum(1 for line in text.splitlines() if line.strip().startswith("```"))


def strip_allowed(text: str) -> str:
    for token in ALLOWED_CJK:
        text = text.replace(token, "")
    return text


def main() -> int:
    errors: list[str] = []
    en_docs = {p.name for p in DOCS_EN.glob("*.md")} if DOCS_EN.is_dir() else set()
    zh = zh_docs()

    for path in zh:
        en_path = DOCS_EN / path.name
        if not en_path.is_file():
            errors.append(f"缺少英文镜像: docs/en/{path.name}")
            continue

        zh_text = path.read_text(encoding="utf-8")
        en_text = en_path.read_text(encoding="utf-8")

        if fence_count(zh_text) != fence_count(en_text):
            errors.append(
                f"代码块数量不一致: docs/{path.name}={fence_count(zh_text)} "
                f"docs/en/{path.name}={fence_count(en_text)}"
            )

        zh_head = "\n".join(zh_text.splitlines()[:6])
        if "[English]" not in zh_head:
            errors.append(f"docs/{path.name}: 标题后缺少 [English] 语言切换链接")

        en_head = "\n".join(en_text.splitlines()[:6])
        if "[简体中文]" not in en_head:
            errors.append(f"docs/en/{path.name}: 标题后缺少 [简体中文] 回链")

        # 英文镜像正文不应残留中文（代码块与行内代码中的原文/字符串除外）
        body = "\n".join(en_text.splitlines()[6:])
        body = CODE_FENCE_RE.sub("", body)
        body = INLINE_CODE_RE.sub("", body)
        match = CJK_RE.search(strip_allowed(body))
        if match:
            line_no = body[: match.start()].count("\n") + 2
            errors.append(f"docs/en/{path.name}:{line_no}: 英文镜像含中文: {match.group(0)}")

    extra = en_docs - {p.name for p in zh}
    for name in sorted(extra):
        errors.append(f"多余的英文文档: docs/en/{name}（没有对应中文文档）")

    if errors:
        print(f"中英文文档检查失败（{len(errors)} 项）：")
        for err in errors:
            print(f"  - {err}")
        return 1

    print(f"中英文文档检查通过：{len(zh)} 篇文档均具备英文镜像。")
    return 0


if __name__ == "__main__":
    sys.exit(main())
