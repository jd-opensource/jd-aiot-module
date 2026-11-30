#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
# SPDX-License-Identifier: GPL-2.0-only
#
# This file is part of the JoyInside ESP32-S3 firmware.
# See the LICENSE and NOTICE files in the project root for details.

"""
本地编译 / 合并 / 打包脚本，替代 build_all.sh 与 merge_all.sh。

特点：
  - 仅依赖 Python 标准库，不需要 bash、zip、dd、tr。
  - 自动遍历 configs/sdkconfig.vendor.*，按
        sdkconfig.defaults + sdkconfig.vendor
    生成新的 sdkconfig 后编译。
  - 编译完成后按原 merge_all.sh 的偏移生成 16MB 整包、OTA 包并打 ZIP。
  - 脚本退出时（含异常 / Ctrl+C）恢复原始 sdkconfig.vendor / sdkconfig。

使用前请先进入 ESP-IDF 环境（确保命令行能执行 idf.py，且已设置 IDF_PATH）。

常用命令：
    python build_all.py                     # 编译全部厂商并打包
    python build_all.py --vendor haotaitai  # 只编译指定厂商，可重复指定
    python build_all.py --list              # 列出厂商配置
    python build_all.py --merge-only haotaitai
                                            # 只合并已有 build/ 产物，不编译
    python build_all.py --no-zip            # 编译全部，但不生成 ZIP

说明：
    --merge-only 的参数是产物目录名（厂商名中的 . 会转成 _）。
    例如木林森轨道插座：--merge-only mulinsen.tracksocket
"""

from __future__ import annotations

import argparse
import os
import re
import shlex
import shutil
import subprocess
import sys
import time
import zipfile
from pathlib import Path
from typing import Iterable, List, Optional, Sequence, Tuple


PROJECT_ROOT = Path(__file__).resolve().parent

CONFIGS_DIR = PROJECT_ROOT / "configs"
IMAGES_DIR = PROJECT_ROOT / "images"
BUILD_DIR = PROJECT_ROOT / "build"

VERSION_FILE = PROJECT_ROOT / "main" / "version.h"
SDKCONFIG_DEFAULTS = PROJECT_ROOT / "sdkconfig.defaults"
SDKCONFIG_VENDOR = PROJECT_ROOT / "sdkconfig.vendor"
SDKCONFIG = PROJECT_ROOT / "sdkconfig"
SDKCONFIG_OLD = PROJECT_ROOT / "sdkconfig.old"

BACKUP_SUFFIX = ".build_all.bak"
VENDOR_CONFIG_PREFIX = "sdkconfig.vendor."

FLASH_SIZE = 16 * 1024 * 1024
OTA_IMAGE_NAME = "jd-iot-s3_{version}_ota.bin"
ALL_IMAGE_NAME = "jd-iot-s3_{version}_all.bin"
ZIP_NAME = "jd-iot-s3_{version}_{vendor}.zip"

# 与原 merge_all.sh 保持一致的写入偏移
IMAGE_LAYOUT = (
    ("bootloader.bin", 0x000000),
    ("partition_table.bin", 0x008000),
    ("ota_data.bin", 0x01D000),
    ("app.bin", 0x020000),
    ("voice.bin", 0x820000),
    ("models.bin", 0xB20000),
)
IMAGE_OFFSETS = dict(IMAGE_LAYOUT)

# 各 bin 允许占用的区间，用于提前发现产物过大
IMAGE_LIMITS = {
    "bootloader.bin": 0x008000,
    "partition_table.bin": 0x009000,
    "ota_data.bin": 0x01F000,
    "app.bin": 0x420000,
    "voice.bin": 0xB20000,
    "models.bin": 0xE20000,
}


class BuildError(RuntimeError):
    """编译、合并或打包过程中的可读错误。"""


def _supports_color() -> bool:
    return sys.stdout.isatty() and os.environ.get("NO_COLOR") is None


def _enable_windows_ansi() -> bool:
    """在 Windows 控制台启用 ANSI 转义序列；失败时返回 False。"""
    if os.name != "nt":
        return True
    try:
        import ctypes

        kernel32 = ctypes.windll.kernel32
        handle = kernel32.GetStdHandle(-11)  # STD_OUTPUT_HANDLE
        mode = ctypes.c_uint32()
        if not kernel32.GetConsoleMode(handle, ctypes.byref(mode)):
            return False
        return bool(kernel32.SetConsoleMode(handle, mode.value | 0x0004))
    except Exception:
        return False


_COLOR = _supports_color()
if _COLOR and not _enable_windows_ansi():
    _COLOR = False

_GREEN = "\033[0;32m"
_YELLOW = "\033[1;33m"
_RED = "\033[0;31m"
_RESET = "\033[0m"


def _paint(text: str, color: str) -> str:
    if not _COLOR:
        return text
    return f"{color}{text}{_RESET}"


def info(message: str) -> None:
    print(f"{_paint('[INFO]', _GREEN)} {message}", flush=True)


def warn(message: str) -> None:
    print(f"{_paint('[WARN]', _YELLOW)} {message}", flush=True)


def error(message: str) -> None:
    print(f"{_paint('[ERROR]', _RED)} {message}", file=sys.stderr, flush=True)


def format_command(command: Sequence[str]) -> str:
    if os.name == "nt":
        return subprocess.list2cmdline(list(command))
    return shlex.join(command)


def atomic_copy(source: Path, target: Path) -> None:
    """先复制到同目录临时文件，再原子替换，避免失败时留下半个目标文件。"""
    temporary = target.with_name(f"{target.name}.tmp")
    try:
        shutil.copy2(source, temporary)
        os.replace(temporary, target)
    finally:
        try:
            temporary.unlink()
        except OSError:
            pass


# ---------------------------------------------------------------------------
# 配置 / 版本
# ---------------------------------------------------------------------------


def get_version() -> str:
    try:
        text = VERSION_FILE.read_text(encoding="utf-8", errors="replace")
    except OSError as exc:
        raise BuildError(f"无法读取版本文件 {VERSION_FILE}: {exc}") from exc

    match = re.search(r'^\s*#\s*define\s+FIRM_VERSION\s+"([^"]+)"', text, re.MULTILINE)
    if not match:
        raise BuildError(f"未在 {VERSION_FILE} 中找到 FIRM_VERSION")
    return match.group(1)


def vendor_from_config(config_path: Path) -> str:
    name = config_path.name
    if not name.startswith(VENDOR_CONFIG_PREFIX):
        raise BuildError(f"不支持的厂商配置文件名: {name}")
    vendor = name[len(VENDOR_CONFIG_PREFIX):]
    if not vendor:
        raise BuildError(f"无法从文件名解析厂商名称: {name}")
    return vendor


def merge_name_from_vendor(vendor: str) -> str:
    return vendor.replace(".", "_")


def normalize_vendor_arg(value: str) -> str:
    """允许传 demo、sdkconfig.vendor.demo 或 configs/sdkconfig.vendor.demo。"""
    name = Path(value).name
    if name.startswith(VENDOR_CONFIG_PREFIX):
        name = name[len(VENDOR_CONFIG_PREFIX):]
    return name


def discover_vendor_configs() -> List[Path]:
    if not CONFIGS_DIR.is_dir():
        return []

    configs = []
    for path in sorted(CONFIGS_DIR.glob(f"{VENDOR_CONFIG_PREFIX}*")):
        if not path.is_file():
            continue
        if path.name.endswith(".bak"):
            continue
        configs.append(path)
    return configs


def select_configs(configs: Iterable[Path], wanted: Sequence[str]) -> List[Path]:
    if not wanted:
        return list(configs)

    normalized = {normalize_vendor_arg(item).casefold() for item in wanted}
    selected = []
    for config_path in configs:
        vendor = vendor_from_config(config_path)
        merge_name = merge_name_from_vendor(vendor)
        keys = {
            vendor.casefold(),
            merge_name.casefold(),
            config_path.name.casefold(),
            str(config_path).replace("\\", "/").casefold(),
        }
        if keys & normalized:
            selected.append(config_path)
    return selected


def enabled_vendor_symbol(config_path: Path) -> Optional[str]:
    try:
        text = config_path.read_text(encoding="utf-8", errors="replace")
    except OSError as exc:
        raise BuildError(f"无法读取厂商配置 {config_path}: {exc}") from exc

    for line in text.splitlines():
        match = re.match(r"^\s*(CONFIG_VENDOR_[A-Z0-9_]+)=y\s*$", line)
        if match:
            return match.group(1)
    return None


# ---------------------------------------------------------------------------
# ESP-IDF
# ---------------------------------------------------------------------------


def resolve_idf_py(explicit: Optional[str]) -> Path:
    candidate = explicit or os.environ.get("IDF_PY")

    if candidate:
        path = Path(candidate).expanduser()
        if path.is_file():
            return path.resolve()
        found = shutil.which(candidate)
        if found:
            return Path(found).resolve()
        raise BuildError(f"--idf-py 指定的文件不存在: {candidate}")

    names = ("idf.py.exe", "idf.py") if os.name == "nt" else ("idf.py",)
    for name in names:
        found = shutil.which(name)
        if found:
            return Path(found).resolve()

    idf_path = os.environ.get("IDF_PATH")
    if idf_path:
        fallback = Path(idf_path) / "tools" / "idf.py"
        if fallback.is_file():
            return fallback.resolve()

    raise BuildError(
        "未找到 idf.py。请先进入 ESP-IDF 终端（Windows 可用 ESP-IDF PowerShell），"
        "或设置 IDF_PATH，或通过 --idf-py 指定 idf.py 路径。"
    )


class Idf:
    def __init__(self, idf_py: Path) -> None:
        self.idf_py = idf_py
        self.env = os.environ.copy()

        # 如果只是找到了 IDF_PATH/tools/idf.py，但环境里没有 IDF_PATH，则补上
        if not self.env.get("IDF_PATH") and idf_py.parent.name == "tools":
            inferred = idf_py.parent.parent
            if (inferred / "tools" / "idf.py").is_file():
                self.env["IDF_PATH"] = str(inferred)

    def _command(self, args: Sequence[str]) -> List[str]:
        suffix = self.idf_py.suffix.lower()

        if suffix == ".py":
            # Unix 下优先直接执行；Windows 下用当前 Python 解释器
            if os.name != "nt" and os.access(self.idf_py, os.X_OK):
                return [str(self.idf_py), *args]
            return [sys.executable, str(self.idf_py), *args]
        if suffix in (".bat", ".cmd"):
            return ["cmd", "/c", str(self.idf_py), *args]
        return [str(self.idf_py), *args]

    def run(self, *args: str) -> int:
        command = self._command(args)
        info(f"执行: {format_command(command)}")
        try:
            result = subprocess.run(
                command,
                cwd=str(PROJECT_ROOT),
                env=self.env,
            )
        except OSError as exc:
            raise BuildError(
                f"无法执行 {self.idf_py}。请确认已进入 ESP-IDF 环境。"
            ) from exc
        return result.returncode


# ---------------------------------------------------------------------------
# 原始配置备份 / 恢复
# ---------------------------------------------------------------------------


class ConfigBackup:
    """备份原始 sdkconfig.vendor / sdkconfig，退出时恢复。"""

    def __init__(self) -> None:
        self.active = False

    def __enter__(self) -> "ConfigBackup":
        if not SDKCONFIG_DEFAULTS.is_file():
            raise BuildError(f"未找到 {SDKCONFIG_DEFAULTS.name}，无法生成 sdkconfig")

        # 兼容上次被强制中断后留下的备份
        vendor_backup = Path(f"{SDKCONFIG_VENDOR}{BACKUP_SUFFIX}")
        sdkconfig_backup = Path(f"{SDKCONFIG}{BACKUP_SUFFIX}")

        if vendor_backup.is_file():
            warn(f"发现上次运行残留的备份，恢复 {SDKCONFIG_VENDOR.name}")
            try:
                os.replace(vendor_backup, SDKCONFIG_VENDOR)
            except OSError as exc:
                raise BuildError(
                    f"恢复上次残留的 {SDKCONFIG_VENDOR.name} 备份失败: {exc}"
                ) from exc
        if sdkconfig_backup.is_file():
            warn(f"发现上次运行残留的备份，恢复 {SDKCONFIG.name}")
            try:
                os.replace(sdkconfig_backup, SDKCONFIG)
            except OSError as exc:
                raise BuildError(
                    f"恢复上次残留的 {SDKCONFIG.name} 备份失败: {exc}"
                ) from exc

        if not SDKCONFIG_VENDOR.is_file():
            raise BuildError(
                f"未找到 {SDKCONFIG_VENDOR.name}，请先从 configs/ 复制一份厂商配置"
            )

        try:
            atomic_copy(SDKCONFIG_VENDOR, vendor_backup)
            info(f"已备份原始 {SDKCONFIG_VENDOR.name}")

            if SDKCONFIG.is_file():
                atomic_copy(SDKCONFIG, sdkconfig_backup)
                info(f"已备份原始 {SDKCONFIG.name}")
        except OSError as exc:
            raise BuildError(f"备份原始配置失败: {exc}") from exc

        self.active = True
        return self

    def __exit__(self, exc_type, exc_value, traceback) -> None:
        if not self.active:
            return

        # 删除本次生成的 sdkconfig
        for path in (SDKCONFIG, SDKCONFIG_OLD):
            try:
                path.unlink()
            except FileNotFoundError:
                pass
            except OSError as exc:
                warn(f"删除 {path.name} 失败: {exc}")

        vendor_backup = Path(f"{SDKCONFIG_VENDOR}{BACKUP_SUFFIX}")
        sdkconfig_backup = Path(f"{SDKCONFIG}{BACKUP_SUFFIX}")

        if vendor_backup.is_file():
            try:
                os.replace(vendor_backup, SDKCONFIG_VENDOR)
                info(f"已恢复原始 {SDKCONFIG_VENDOR.name}")
            except OSError as exc:
                error(f"恢复 {SDKCONFIG_VENDOR.name} 失败: {exc}")

        if sdkconfig_backup.is_file():
            try:
                os.replace(sdkconfig_backup, SDKCONFIG)
                info(f"已恢复原始 {SDKCONFIG.name}")
            except OSError as exc:
                error(f"恢复 {SDKCONFIG.name} 失败: {exc}")


# ---------------------------------------------------------------------------
# 编译单个厂商
# ---------------------------------------------------------------------------


def clean_build_dir(idf: Idf) -> None:
    if not BUILD_DIR.exists():
        return

    info("清理构建目录 (idf.py fullclean)...")
    return_code = idf.run("fullclean")
    if return_code == 0:
        return

    warn("idf.py fullclean 失败，直接删除 build 目录")
    try:
        shutil.rmtree(BUILD_DIR)
    except OSError as exc:
        raise BuildError(f"删除 build 目录失败: {exc}") from exc


def validate_sdkconfig(config_path: Path) -> None:
    if not SDKCONFIG.is_file():
        raise BuildError("idf.py reconfigure 后未生成 sdkconfig")

    text = SDKCONFIG.read_text(encoding="utf-8", errors="replace")
    lines = text.splitlines()

    expected = enabled_vendor_symbol(config_path)
    if expected and f"{expected}=y" not in {line.strip() for line in lines}:
        raise BuildError(
            f"生成的 sdkconfig 中未找到 {expected}=y，厂商配置可能未生效"
        )

    info("当前 sdkconfig 中的厂商配置:")
    for line in lines:
        stripped = line.strip()
        if re.match(r"^CONFIG_VENDOR_[A-Z0-9_]+=y$", stripped):
            print(f"  {stripped}", flush=True)
        elif stripped.startswith("CONFIG_VOICE_PATH="):
            print(f"  {stripped}", flush=True)


def build_one(config_path: Path, idf: Idf, version: str, make_zip: bool) -> Path:
    vendor = vendor_from_config(config_path)
    merge_name = merge_name_from_vendor(vendor)
    started = time.monotonic()

    info("=" * 60)
    info(f"开始构建配置: {vendor}")
    info(f"  默认配置: {SDKCONFIG_DEFAULTS.name}")
    info(f"  厂商配置: {config_path.relative_to(PROJECT_ROOT)}")

    try:
        atomic_copy(config_path, SDKCONFIG_VENDOR)
    except OSError as exc:
        raise BuildError(
            f"复制厂商配置失败: {config_path} -> {SDKCONFIG_VENDOR}"
        ) from exc
    info(f"已应用厂商配置到 {SDKCONFIG_VENDOR.name}")

    # 删除旧 sdkconfig，强制按 defaults + vendor 重新生成
    for path in (SDKCONFIG, SDKCONFIG_OLD):
        try:
            path.unlink()
        except FileNotFoundError:
            pass

    clean_build_dir(idf)

    info("生成新的 sdkconfig...")
    if idf.run("reconfigure") != 0:
        raise BuildError(f"生成 sdkconfig 失败: {vendor}")

    validate_sdkconfig(config_path)

    info("执行构建...")
    if idf.run("build") != 0:
        raise BuildError(f"构建失败: {vendor}")

    all_image, ota_image = merge_build(version, merge_name)

    zip_path = None
    if make_zip:
        zip_path = create_zip(version, merge_name)

    elapsed = time.monotonic() - started
    info(f"配置 {vendor} 完成，用时 {elapsed:.1f}s")
    info(f"  合并整包: {all_image.relative_to(PROJECT_ROOT)}")
    info(f"  OTA 包:   {ota_image.relative_to(PROJECT_ROOT)}")
    if zip_path:
        info(f"  ZIP 包:   {zip_path.relative_to(PROJECT_ROOT)}")
    return all_image


# ---------------------------------------------------------------------------
# 合并 / 打包（替代 merge_all.sh）
# ---------------------------------------------------------------------------


def artifact_paths() -> List[Tuple[Path, str]]:
    return [
        (BUILD_DIR / "bootloader" / "bootloader.bin", "bootloader.bin"),
        (BUILD_DIR / "partition_table" / "partition-table.bin", "partition_table.bin"),
        (BUILD_DIR / "ota_data_initial.bin", "ota_data.bin"),
        (BUILD_DIR / "joyinside-demo.bin", "app.bin"),
        (BUILD_DIR / "voice.bin", "voice.bin"),
        (BUILD_DIR / "srmodels" / "srmodels.bin", "models.bin"),
    ]


def merge_build(version: str, merge_name: str) -> Tuple[Path, Path]:
    artifacts = artifact_paths()
    missing = [(path, name) for path, name in artifacts if not path.is_file()]
    if missing:
        details = "\n".join(f"  - {name}: {path}" for path, name in missing)
        raise BuildError(f"构建产物不完整，缺少:\n{details}")

    output_dir = IMAGES_DIR / version / merge_name
    if output_dir.exists():
        shutil.rmtree(output_dir)
    output_dir.mkdir(parents=True, exist_ok=True)

    copied: List[Tuple[Path, str, int]] = []
    for source, name in artifacts:
        target = output_dir / name
        shutil.copy2(source, target)
        size = target.stat().st_size
        offset = IMAGE_OFFSETS[name]
        copied.append((target, name, offset))
        info(f"复制 {name}: {size} bytes")

    ota_path = output_dir / OTA_IMAGE_NAME.format(version=version)
    app_source = BUILD_DIR / "joyinside-demo.bin"
    shutil.copy2(app_source, ota_path)

    # 校验每个 bin 不超过自己的分区范围
    for path, name, offset in copied:
        limit = IMAGE_LIMITS[name]
        end = offset + path.stat().st_size
        if end > limit:
            raise BuildError(
                f"{name} 大小超出预留空间: 结束地址 0x{end:X} > 0x{limit:X}"
            )

    all_path = output_dir / ALL_IMAGE_NAME.format(version=version)
    info("创建 16MB 整包...")
    try:
        with all_path.open("wb") as image:
            chunk = b"\xFF" * (1024 * 1024)
            for _ in range(FLASH_SIZE // len(chunk)):
                image.write(chunk)

            for path, name, offset in copied:
                data = path.read_bytes()
                image.seek(offset)
                image.write(data)
                info(f"  写入 {name} @ 0x{offset:06X}")
    except OSError as exc:
        raise BuildError(f"创建合并整包失败: {exc}") from exc

    if all_path.stat().st_size != FLASH_SIZE:
        raise BuildError(
            f"合并整包大小异常: {all_path.stat().st_size} != {FLASH_SIZE}"
        )

    info(f"合并整包创建完成: {all_path}")
    return all_path, ota_path


def create_zip(version: str, merge_name: str) -> Path:
    output_dir = IMAGES_DIR / version / merge_name
    if not output_dir.is_dir():
        raise BuildError(f"产物目录不存在，无法打包: {output_dir}")

    zip_path = IMAGES_DIR / version / ZIP_NAME.format(version=version, vendor=merge_name)
    try:
        zip_path.unlink()
    except FileNotFoundError:
        pass

    info(f"创建 ZIP 包: {zip_path.name}")
    try:
        with zipfile.ZipFile(zip_path, "w", compression=zipfile.ZIP_DEFLATED) as archive:
            archive.write(output_dir, arcname=merge_name)
            for path in sorted(output_dir.rglob("*")):
                if path == output_dir:
                    continue
                arcname = f"{merge_name}/{path.relative_to(output_dir).as_posix()}"
                archive.write(path, arcname=arcname)
    except OSError as exc:
        raise BuildError(f"创建 ZIP 包失败: {exc}") from exc

    info(f"ZIP 包创建完成: {zip_path}")
    return zip_path


# ---------------------------------------------------------------------------
# 入口
# ---------------------------------------------------------------------------


def parse_args(argv: Optional[Sequence[str]] = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="本地编译、合并并打包 JoyInside 固件（替代 build_all.sh / merge_all.sh）。",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=(
            "示例:\n"
            "  python build_all.py\n"
            "  python build_all.py --vendor haotaitai\n"
            "  python build_all.py --merge-only mulinsen.tracksocket\n"
        ),
    )
    parser.add_argument(
        "--vendor",
        "-v",
        action="append",
        metavar="NAME",
        help="只编译指定厂商，可重复指定；NAME 可带或不带 sdkconfig.vendor. 前缀",
    )
    parser.add_argument(
        "--merge-only",
        nargs="?",
        const="default",
        metavar="NAME",
        help="只合并已有 build/ 产物，不执行 idf.py；NAME 缺省为 default",
    )
    parser.add_argument(
        "--list",
        action="store_true",
        help="列出所有厂商配置后退出",
    )
    parser.add_argument(
        "--show-version",
        action="store_true",
        help="打印固件版本号后退出",
    )
    parser.add_argument(
        "--no-zip",
        action="store_true",
        help="编译完成后不生成 ZIP",
    )
    parser.add_argument(
        "--idf-py",
        metavar="PATH",
        help="idf.py 路径；默认从 PATH / IDF_PATH 查找",
    )
    return parser.parse_args(argv)


def print_vendor_list(configs: Sequence[Path]) -> None:
    info(f"找到 {len(configs)} 个厂商配置:")
    for config_path in configs:
        vendor = vendor_from_config(config_path)
        info(f"  {vendor:<28} {config_path.relative_to(PROJECT_ROOT)}")


def run_merge_only(name: str, version: str) -> int:
    merge_name = merge_name_from_vendor(normalize_vendor_arg(name))
    try:
        all_image, ota_image = merge_build(version, merge_name)
    except (BuildError, OSError) as exc:
        error(str(exc))
        return 1

    info(f"合并完成: {all_image.relative_to(PROJECT_ROOT)}")
    info(f"OTA 包:  {ota_image.relative_to(PROJECT_ROOT)}")
    return 0


def main(argv: Optional[Sequence[str]] = None) -> int:
    args = parse_args(argv)
    configs = discover_vendor_configs()

    if args.list:
        if not configs:
            error(f"未找到厂商配置: {CONFIGS_DIR / (VENDOR_CONFIG_PREFIX + '*')}")
            return 1
        print_vendor_list(configs)
        return 0

    try:
        version = get_version()
    except BuildError as exc:
        error(str(exc))
        return 1

    if args.show_version:
        print(version)
        return 0

    if args.merge_only is not None:
        if args.vendor:
            error("--merge-only 不能与 --vendor 同时使用")
            return 1
        return run_merge_only(args.merge_only, version)

    if not configs:
        error(f"未找到厂商配置: {CONFIGS_DIR / (VENDOR_CONFIG_PREFIX + '*')}")
        return 1

    selected = select_configs(configs, args.vendor or [])
    if not selected:
        error("没有匹配的厂商配置，可用配置如下:")
        print_vendor_list(configs)
        return 1

    try:
        idf_py = resolve_idf_py(args.idf_py)
    except BuildError as exc:
        error(str(exc))
        return 1

    info(f"工程目录: {PROJECT_ROOT}")
    info(f"固件版本: {version}")
    info(f"idf.py:  {idf_py}")
    if not os.environ.get("IDF_PATH"):
        warn("未检测到 IDF_PATH，若 idf.py 执行失败，请先进入 ESP-IDF 终端")
    if not (PROJECT_ROOT / "CMakeLists.txt").is_file():
        error("未找到 CMakeLists.txt")
        return 1

    idf = Idf(idf_py)
    failures: List[Tuple[str, str]] = []
    success_count = 0
    total_started = time.monotonic()

    try:
        with ConfigBackup():
            for index, config_path in enumerate(selected, start=1):
                vendor = vendor_from_config(config_path)
                info(f"[{index}/{len(selected)}] 准备构建 {vendor}")
                try:
                    build_one(
                        config_path=config_path,
                        idf=idf,
                        version=version,
                        make_zip=not args.no_zip,
                    )
                except BuildError as exc:
                    error(str(exc))
                    failures.append((vendor, str(exc)))
                except OSError as exc:
                    error(f"{vendor} 构建失败: {exc}")
                    failures.append((vendor, str(exc)))
                else:
                    success_count += 1
    except KeyboardInterrupt:
        error("用户中断")
        return 130
    except BuildError as exc:
        error(str(exc))
        return 1

    total_elapsed = time.monotonic() - total_started
    info("=" * 60)
    info(f"构建完成，成功 {success_count}/{len(selected)}，总用时 {total_elapsed:.1f}s")

    if failures:
        error("失败的配置:")
        for vendor, reason in failures:
            error(f"  - {vendor}: {reason}")
        return 1

    info("所有配置构建成功")
    return 0


if __name__ == "__main__":
    sys.exit(main())
