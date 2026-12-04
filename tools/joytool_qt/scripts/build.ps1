# JOYTOOL Qt6 构建脚本
# 工具链全部走 C:\msys64\ucrt64 下的绝对路径，PATH 只在本进程内改，不进系统环境。
[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release')]
    [string]$Config = 'Release',
    # 并行智能体各用各的构建目录：传自己的名字就编到 build\<名字>，两个进程编同一目录会出随机错误
    [string]$Owner = ''
)

$ErrorActionPreference = 'Stop'

$msysBin = 'C:\msys64\ucrt64\bin'
$srcDir = Split-Path -Parent $PSScriptRoot
$buildDir = if ($Owner) { Join-Path $srcDir "build\$Owner" } else { Join-Path $srcDir 'build' }
$cmakeExe = Join-Path $msysBin 'cmake.exe'
$ninjaExe = Join-Path $msysBin 'ninja.exe'

foreach ($tool in @($cmakeExe, $ninjaExe)) {
    if (-not (Test-Path $tool)) {
        throw "缺少 $tool，先按 docs/environment.md 用 pacman 安装"
    }
}

# 只影响当前 pwsh 进程：Qt 的 moc/rcc 和运行时 DLL 要靠 PATH 找到
$env:PATH = "$msysBin;$env:PATH"

$configureArgs = @(
    '-S', $srcDir,
    '-B', $buildDir,
    '-G', 'Ninja',
    "-DCMAKE_BUILD_TYPE=$Config",
    "-DCMAKE_MAKE_PROGRAM=$ninjaExe"
)

# 有 ccache 就挂上，重复编译能省一半以上时间
$ccacheExe = Join-Path $msysBin 'ccache.exe'
if (Test-Path $ccacheExe) {
    $configureArgs += "-DCMAKE_CXX_COMPILER_LAUNCHER=$ccacheExe"
    $configureArgs += "-DCMAKE_C_COMPILER_LAUNCHER=$ccacheExe"
}

& $cmakeExe @configureArgs
if ($LASTEXITCODE -ne 0) {
    throw 'cmake 配置失败'
}

& $cmakeExe --build $buildDir
if ($LASTEXITCODE -ne 0) {
    throw '编译失败'
}

Write-Host "构建完成：$buildDir\joytool_qt.exe"
