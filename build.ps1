<#
    build.ps1 —— 一键编译（MinGW / Ninja / MSVC 都能用）

    .\build.ps1              只编译
    .\build.ps1 -Run         编译完直接开一局
    .\build.ps1 -Clean       删掉 build 目录重新配
#>
[CmdletBinding()]
param(
    [switch]$Run,
    [switch]$Clean,
    [string]$BuildDir = "build"
)

$ErrorActionPreference = "Stop"
$root = $PSScriptRoot
$buildPath = Join-Path $root $BuildDir

if ($Clean -and (Test-Path $buildPath)) {
    Write-Host "==> 清理 $buildPath" -ForegroundColor DarkGray
    Remove-Item -Recurse -Force $buildPath
}

# 选一个可用的生成器
$generator = $null
if (Get-Command ninja -ErrorAction SilentlyContinue) {
    $generator = "Ninja"
} elseif (Get-Command mingw32-make -ErrorAction SilentlyContinue) {
    $generator = "MinGW Makefiles"
} elseif (Get-Command make -ErrorAction SilentlyContinue) {
    $generator = "Unix Makefiles"
}

$configureArgs = @("-S", $root, "-B", $buildPath, "-DCMAKE_BUILD_TYPE=Release")
if ($generator) {
    $configureArgs += @("-G", $generator)
    Write-Host "==> 生成器: $generator" -ForegroundColor DarkGray
}

Write-Host "==> 配置" -ForegroundColor Cyan
& cmake @configureArgs
if ($LASTEXITCODE -ne 0) { throw "cmake 配置失败" }

Write-Host "==> 编译" -ForegroundColor Cyan
& cmake --build $buildPath --parallel
if ($LASTEXITCODE -ne 0) { throw "编译失败" }

$exe = Join-Path $buildPath "bin/tank_kingdom.exe"
if (-not (Test-Path $exe)) { $exe = Join-Path $buildPath "tank_kingdom.exe" }
if (-not (Test-Path $exe)) { $exe = Join-Path $buildPath "tank_kingdom" }

Write-Host "==> 完成: $exe" -ForegroundColor Green

if ($Run) {
    & $exe
}
