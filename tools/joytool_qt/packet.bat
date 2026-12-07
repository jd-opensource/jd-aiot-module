@echo off
rem JOYTOOL Qt6 one-click build + package.
rem Uses scripts\build.ps1 (Release into build) and scripts\deploy.ps1 (collects Qt DLLs into dist\joytool).
setlocal
cd /d "%~dp0"

echo [1/2] Building Release into build\ ...
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\build.ps1" -Config Release
if errorlevel 1 goto :fail

echo [2/2] Packaging into dist\joytool ...
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\deploy.ps1"
if errorlevel 1 goto :fail

echo.
echo Done: %~dp0dist\joytool\joytool_qt.exe
echo Double-click that exe to test. Copy the whole dist\joytool folder to another machine.
if "%~1"=="" pause
exit /b 0

:fail
echo.
echo [X] Build or package failed, see the output above.
if "%~1"=="" pause
exit /b 1
