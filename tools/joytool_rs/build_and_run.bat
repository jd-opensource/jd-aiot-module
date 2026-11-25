@echo off
setlocal
cd /d "%~dp0"
set "PATH=%USERPROFILE%\.cargo\bin;%PATH%"

where cargo >nul 2>nul
if errorlevel 1 (
    echo [X] cargo not found. Install Rust from https://rustup.rs and retry.
    pause
    exit /b 1
)

echo [1/2] Building JOYTOOL release...
cargo build --release --locked --target-dir "%~dp0target"
if errorlevel 1 (
    echo [X] cargo build failed
    pause
    exit /b 1
)

echo [2/2] Starting JOYTOOL...
start "" /b "%~dp0target\release\JOYTOOL.exe"
exit /b 0
