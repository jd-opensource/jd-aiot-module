#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
# SPDX-License-Identifier: GPL-2.0-only
#
# This file is part of the JoyInside ESP32-S3 firmware.
# See the LICENSE and NOTICE files in the project root for details.
"""为自研源文件补齐 SPDX 版权头 / Add SPDX headers to first-party sources.

该脚本是幂等的：已有 SPDX-License-Identifier 的文件会被跳过。
仅处理自研目录；第三方组件目录（cJSON、uthash、esp_cron、sr_ringbuf、
esp_lcd_nv3022b、xcp_client/thirdparty、managed_components）不会被改动。

用法 / Usage:
    python3 tools/compliance/add_license_headers.py --dry-run
    python3 tools/compliance/add_license_headers.py
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from check_headers import (  # noqa: E402
    COPYRIGHT_HOLDER,
    LICENSE_ID,
    iter_first_party_sources,
    read_text,
)

C_HEADER = f"""/*
 * SPDX-FileCopyrightText: 2025-2026 {COPYRIGHT_HOLDER}
 * SPDX-License-Identifier: {LICENSE_ID}
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */
"""

HASH_HEADER = f"""# SPDX-FileCopyrightText: 2025-2026 {COPYRIGHT_HOLDER}
# SPDX-License-Identifier: {LICENSE_ID}
#
# This file is part of the JoyInside ESP32-S3 firmware.
# See the LICENSE and NOTICE files in the project root for details.
"""

REM_HEADER = f"""REM SPDX-FileCopyrightText: 2025-2026 {COPYRIGHT_HOLDER}
REM SPDX-License-Identifier: {LICENSE_ID}
REM
REM This file is part of the JoyInside ESP32-S3 firmware.
REM See the LICENSE and NOTICE files in the project root for details.
"""


def header_for(path: Path) -> str:
    suffix = path.suffix.lower()
    if suffix in {".c", ".h", ".cpp", ".hpp", ".cc"}:
        return C_HEADER
    if suffix == ".bat":
        return REM_HEADER
    return HASH_HEADER


def insertion_index(lines: list[str]) -> int:
    """跳过 shebang、编码声明与空行，找到插入位置。"""
    idx = 0
    if lines and lines[0].startswith("#!"):
        idx = 1
    while idx < len(lines):
        line = lines[idx]
        if not line.strip():
            idx += 1
            continue
        if idx > 0 and lines[idx - 1].startswith("#!") and "coding" in line:
            idx += 1
            continue
        break
    return idx


def main() -> int:
    parser = argparse.ArgumentParser(description="Add SPDX headers to first-party sources")
    parser.add_argument("--dry-run", action="store_true", help="只打印将修改的文件")
    args = parser.parse_args()

    changed = 0
    for path in iter_first_party_sources():
        text = read_text(path)
        if "SPDX-License-Identifier" in text:
            continue
        lines = text.splitlines(keepends=True)
        idx = insertion_index(lines)
        header = header_for(path)
        new_text = "".join(lines[:idx])
        if new_text and not new_text.endswith("\n"):
            new_text += "\n"
        new_text += header
        if idx < len(lines) and lines[idx].strip():
            new_text += "\n"
        new_text += "".join(lines[idx:])
        # 去掉文件开头多余空行（保留一个空行分隔）
        new_text = new_text.lstrip("\n")
        rel = path.relative_to(Path(__file__).resolve().parents[2]).as_posix()
        if args.dry_run:
            print(f"would update {rel}")
        else:
            path.write_text(new_text, encoding="utf-8")
            print(f"updated {rel}")
        changed += 1

    print(f"{'would change' if args.dry_run else 'changed'} {changed} file(s)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
