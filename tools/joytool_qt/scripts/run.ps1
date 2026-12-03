# JOYTOOL Qt6 运行脚本
# 只在当前进程内把 MSYS2 的 ucrt64\bin 加到 PATH，用于找到 Qt DLL。
[CmdletBinding()]
param(
    # 给了路径就截一张主窗口图再退出，用于编译后的自动验收
    [string]$Screenshot,
    # 给了路径就写一份自检报告（Qt 版本、窗口尺寸、串口枚举结果）再退出
    [string]$SelfCheck
)

$ErrorActionPreference = 'Stop'

$msysBin = 'C:\msys64\ucrt64\bin'
$exe = Join-Path (Split-Path -Parent $PSScriptRoot) 'build\joytool_qt.exe'
if (-not (Test-Path $exe)) {
    throw "找不到 $exe，先运行 scripts/build.ps1"
}

$env:PATH = "$msysBin;$env:PATH"

$arguments = @()
if ($SelfCheck) {
    $arguments += @('--self-check', $SelfCheck)
}
if ($Screenshot) {
    $arguments += @('--screenshot', $Screenshot)
}

if ($arguments.Count -gt 0) {
    $proc = Start-Process -FilePath $exe -ArgumentList $arguments -Wait -PassThru
    if ($proc.ExitCode -ne 0) {
        throw "验收模式退出码 $($proc.ExitCode)"
    }
    if ($SelfCheck) {
        Write-Host "自检报告：$SelfCheck"
    }
    if ($Screenshot) {
        Write-Host "截图：$Screenshot"
    }
    return
}

Start-Process -FilePath $exe | Out-Null
Write-Host "已启动：$exe"
