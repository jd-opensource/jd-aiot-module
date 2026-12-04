# JOYTOOL Qt6 运行脚本
# 只在当前进程内把 MSYS2 的 ucrt64\bin 加到 PATH，用于找到 Qt DLL。
[CmdletBinding()]
param(
    # 给了路径就截一张主窗口图再退出，用于编译后的自动验收
    [string]$Screenshot,
    # 给了路径就写一份自检报告（Qt 版本、窗口尺寸、串口枚举结果）再退出
    [string]$SelfCheck,
    # 与 build.ps1 的 Owner 对应：非空时从 build\<名字>\joytool_qt.exe 启动
    [string]$Owner = '',
    # 截图取证用：切到第几页（0 串口助手 / 1 JOYINSIDE）
    [int]$Page = 0,
    # 截图取证用：串口助手页的第几个子页（0 监视 / 1 产测 / 2 音频 / 3 MCU 升级 / 4 升级）
    [int]$View = 0,
    # 截图取证用：指定配色键（如 graphite / ivory），不写 settings.json；空表示沿用上次保存的配色
    [string]$Theme = ''
)

$ErrorActionPreference = 'Stop'

$msysBin = 'C:\msys64\ucrt64\bin'
$srcDir = Split-Path -Parent $PSScriptRoot
$exe = if ($Owner) { Join-Path $srcDir "build\$Owner\joytool_qt.exe" } else { Join-Path $srcDir 'build\joytool_qt.exe' }
if (-not (Test-Path $exe)) {
    throw "找不到 $exe，先运行 scripts/build.ps1"
}

$env:PATH = "$msysBin;$env:PATH"

$arguments = @()
if ($SelfCheck) {
    $arguments += @('--self-check', $SelfCheck)
}
if ($Screenshot) {
    $arguments += @('--page', "$Page", '--view', "$View")
    if ($Theme) {
        $arguments += @('--theme', $Theme)
    }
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
