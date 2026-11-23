@echo off

REM SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
REM SPDX-License-Identifier: GPL-2.0-only
REM
REM This file is part of the JoyInside ESP32-S3 firmware.
REM See the LICENSE and NOTICE files in the project root for details.

REM Build audio_tool.py into a standalone single-file exe (bundled Python).
REM Requires: pip install pyinstaller
cd /d "%~dp0"
python -m PyInstaller --onefile --windowed --name audio_tool --distpath dist --workpath build_pyi --specpath build_pyi audio_tool.py
echo.
echo Done: dist\audio_tool.exe
pause
