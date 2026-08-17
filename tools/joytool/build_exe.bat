@echo off
setlocal
cd /d "%~dp0"

echo ============================================
echo   Build JOYTOOL standalone EXE (PyInstaller)
echo   Only this build machine needs Python; the exe
echo   runs on PCs without Python installed.
echo ============================================
echo.

where python >nul 2>nul
if errorlevel 1 (
    echo [X] python not found. Install Python 3.8+ and add it to PATH.
    pause
    exit /b 1
)

echo [1/3] Installing/updating deps: pyinstaller + pyserial + requests + websocket-client + pygame ...
python -m pip install --upgrade pyinstaller pyserial requests websocket-client pygame
if errorlevel 1 (
    echo [X] dependency install failed
    pause
    exit /b 1
)
echo.

if not exist "%~dp0app.ico" (
    echo [X] app.ico not found
    pause
    exit /b 1
)

echo [2/3] Packaging (onefile, no console window, icon + default commands.json) ...
python -m PyInstaller --noconfirm --clean --onefile --windowed --name JOYTOOL --icon "%~dp0app.ico" --add-data "%~dp0app.ico;." --add-data "%~dp0commands.json;." --hidden-import serial.tools.list_ports_windows --hidden-import websocket --hidden-import requests --hidden-import pygame --distpath "%~dp0dist" --workpath "%~dp0build_pyi" --specpath "%~dp0build_pyi" "%~dp0main.py"
if errorlevel 1 (
    echo [X] packaging failed
    pause
    exit /b 1
)
echo.

echo [3/3] Done. Standalone app: %~dp0dist\JOYTOOL.exe
echo.
echo   Distribute a SINGLE exe: just send dist\JOYTOOL.exe.
echo   On first run it auto-creates commands.json next to itself (editable,
echo   persistent); logs\ and credentials.json are also created next to the exe.
echo   Note: Build/Flash/Factory buttons need a local ESP-IDF environment; on a
echo   PC without IDF only log viewing / serial send-receive / JOYINSIDE work.
echo   Intermediate files are in build_pyi\ and can be deleted.
echo.
pause
