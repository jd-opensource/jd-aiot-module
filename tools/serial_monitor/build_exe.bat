@echo off
setlocal
cd /d "%~dp0"

echo ============================================
echo   Build SerialMonitor standalone EXE (PyInstaller)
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

echo [1/2] Installing/updating deps: pyinstaller + pyserial + pillow ...
python -m pip install --upgrade pyinstaller pyserial pillow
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

echo [2/2] Packaging (onefile, no console window, icon + default commands.json) ...
python -m PyInstaller --noconfirm --clean --onefile --windowed --name SerialMonitor --icon "%~dp0app.ico" --add-data "%~dp0app.ico;." --add-data "%~dp0commands.json;." --hidden-import serial.tools.list_ports_windows --distpath "%~dp0dist" --workpath "%~dp0build_pyi" --specpath "%~dp0build_pyi" "%~dp0serial_monitor.py"
if errorlevel 1 (
    echo [X] packaging failed
    pause
    exit /b 1
)
echo.

echo [OK] Done. Standalone app: %~dp0dist\SerialMonitor.exe
echo.
echo   Distribute a SINGLE exe: just send dist\SerialMonitor.exe.
echo   On first run it auto-creates commands.json next to itself (editable,
echo   persistent). logs\ is also created next to the exe.
echo   Note: the Build/Flash buttons need a local ESP-IDF environment; on a
echo   PC without IDF only the log viewing / serial send-receive works.
echo   Intermediate files are in build_pyi\ and can be deleted.
echo.
pause
