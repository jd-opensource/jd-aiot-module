# 启动 ESP32 串口日志 GUI 监视器
# 用法: 右键 > 使用 PowerShell 运行, 或在终端执行  .\run.ps1
$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path

# 确保 pyserial 就绪 (缺则自动装)
python -c "import serial" 2>$null
if ($LASTEXITCODE -ne 0) {
    Write-Host "未检测到 pyserial, 正在安装..."
    python -m pip install pyserial
}

Write-Host "启动串口监视器 (关闭窗口即退出)..."
python "$here\serial_monitor.py"
