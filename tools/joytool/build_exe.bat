@echo off
setlocal
cd /d "%~dp0"
set "PATH=%USERPROFILE%\.cargo\bin;%PATH%"
set "CRATE=%~dp0..\joytool_rs"
set "OUTDIR=%~dp0dist"

where cargo >nul 2>nul
if errorlevel 1 (
    echo [X] cargo not found. Install Rust from https://rustup.rs and retry.
    exit /b 1
)

echo [1/3] Building JOYTOOL release...
pushd "%CRATE%"
cargo build --release --locked --target-dir "%CRATE%\target"
if errorlevel 1 (
    echo [X] cargo build failed
    popd
    exit /b 1
)

echo [2/3] Copying standalone exe...
if not exist "%OUTDIR%" mkdir "%OUTDIR%"
copy /y "%CRATE%\target\release\JOYTOOL.exe" "%OUTDIR%\JOYTOOL.exe" >nul
if errorlevel 1 (
    echo [X] copy failed
    popd
    exit /b 1
)
popd

echo [3/3] Done: %OUTDIR%\JOYTOOL.exe
echo   Native Rust + Win32 GUI. No Python or console window required.
exit /b 0
