# JOYTOOL Qt6 打包脚本：把 Release 产物收进一个独立目录，供没装 Qt 开发环境的机器直接双击运行。
# 用法：scripts\deploy.ps1 [-Owner lead] [-Target D:\tmp\joytool-dist]
[CmdletBinding()]
param(
    # 与 build.ps1 的 Owner 对应：非空时从 build\<名字>\joytool_qt.exe 取产物
    [string]$Owner = '',
    # 输出目录；已存在时先清空（只清这个目录，别指到仓库目录）
    [string]$Target = ''
)

$ErrorActionPreference = 'Stop'

$msysBin = 'C:\msys64\ucrt64\bin'
$srcDir = Split-Path -Parent $PSScriptRoot
$buildDir = if ($Owner) { Join-Path $srcDir "build\$Owner" } else { Join-Path $srcDir 'build' }
$exe = Join-Path $buildDir 'joytool_qt.exe'
$distDir = if ($Target) { $Target } else { Join-Path $srcDir 'dist\joytool' }
$windeployqt = Join-Path $msysBin 'windeployqt.exe'

foreach ($tool in @($exe, $windeployqt)) {
    if (-not (Test-Path $tool)) {
        throw "缺少 $tool，先运行 scripts\build.ps1"
    }
}

# 只清理明确给了的目录：目标为空或等于盘根时直接拒绝，避免误删
$resolved = [System.IO.Path]::GetFullPath($distDir)
if ($resolved.Length -le 3) {
    throw "输出目录不合法：$resolved"
}
if (Test-Path $resolved) {
    Remove-Item -LiteralPath $resolved -Recurse -Force
}
New-Item -ItemType Directory -Force -Path $resolved | Out-Null

Copy-Item -LiteralPath $exe -Destination $resolved
# windeployqt 只收 Qt 运行时（DLL、插件、平台插件）；QtSerialPort/QtWebSockets 会被一并带上
$deployArgs = @('--release', '--no-translations', '--no-system-d3d-compiler',
                '--no-opengl-sw', '--compiler-runtime', (Join-Path $resolved 'joytool_qt.exe'))
# windeployqt 会把「找不到 dxcompiler」之类的警告写到 stderr，不能当成失败
$prevPreference = $ErrorActionPreference
$ErrorActionPreference = 'Continue'
& $windeployqt @deployArgs
$deployCode = $LASTEXITCODE
$ErrorActionPreference = $prevPreference
if ($deployCode -ne 0) {
    throw "windeployqt 失败（退出码 $deployCode）"
}

$total = (Get-ChildItem -LiteralPath $resolved -Recurse -File | Measure-Object -Property Length -Sum)
Write-Host "打包完成：$resolved"
Write-Host ("文件数 {0}，合计 {1:N1} MB" -f $total.Count, ($total.Sum / 1MB))
Write-Host "验收：另起干净目录（无 Qt 开发环境变量）双击 joytool_qt.exe，先看到主窗口，再连一次串口。"
