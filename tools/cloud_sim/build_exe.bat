@echo off
setlocal
cd /d "%~dp0"

echo ============================================
echo   Build JOYINSIDE Simulator standalone EXE (PyInstaller)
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

echo [1/3] Installing/updating deps: pyinstaller + requests + websocket-client + pygame ...
python -m pip install --upgrade pyinstaller requests websocket-client pygame
if errorlevel 1 (
    echo [X] dependency install failed
    pause
    exit /b 1
)
echo.

if not exist "%~dp0app.ico" (
    echo [*] app.ico not found, generating icon ...
    python "%~dp0make_icon.py"
)

echo [2/3] Packaging (onefile, no console window, icon) ...
python -m PyInstaller --noconfirm --clean --onefile --windowed --name JoyInsideSimulator --icon "%~dp0app.ico" --add-data "%~dp0app.ico;." --hidden-import websocket --hidden-import requests --hidden-import pygame --distpath "%~dp0dist" --workpath "%~dp0build_pyi" --specpath "%~dp0build_pyi" "%~dp0cloud_sim.py"
if errorlevel 1 (
    echo [X] packaging failed
    pause
    exit /b 1
)
echo.

echo [OK] Done. Standalone app: %~dp0dist\JoyInsideSimulator.exe
echo.
echo   Distribute a SINGLE exe: just send dist\JoyInsideSimulator.exe.
echo   On first run it auto-creates credentials.json and mp3\ next to itself.
echo   Note: mp3\ (TTS synthesis output) is created next to the exe.
echo   Intermediate files are in build_pyi\ and can be deleted.
echo.
pause
