@echo off
REM Build audio_tool.py into a standalone single-file exe (bundled Python).
REM Requires: pip install pyinstaller
cd /d "%~dp0"
python -m PyInstaller --onefile --windowed --name audio_tool --distpath dist --workpath build_pyi --specpath build_pyi audio_tool.py
echo.
echo Done: dist\audio_tool.exe
pause
