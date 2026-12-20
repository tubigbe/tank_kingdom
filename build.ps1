<#
    build.ps1 —— TANK KINGDOM 一键编译、运行与版本说明（MinGW / Ninja / MSVC 通用）

    .\build.ps1 -Help              查看当前版本功能总览（AI 做了什么）与全部启动命令
    .\build.ps1                    只编译
    .\build.ps1 -Run               编译完开一局标准模式（手工 1/2/3/4 催单）
    .\build.ps1 -Run -AutoEconomy  编译完开一局自主演化模式（每 100 tick 增口 + 建农场 + 动态转职）
    .\build.ps1 -Clean             删掉 build 目录重新配
#>
[CmdletBinding()]
param(
    [Alias("h")]
    [switch]$Help,
    [switch]$Run,
    [switch]$AutoEconomy,
    [string[]]$GameArgs = @(),
    [switch]$Clean,
    [string]$BuildDir = "build"
)

$ErrorActionPreference = "Stop"
$root = $PSScriptRoot
$buildPath = Join-Path $root $BuildDir

if ($Help) {
    Write-Host ""
    Write-Host "========================================================================" -ForegroundColor Cyan
    Write-Host " TANK KINGDOM (C++17 终端鱼缸) —— build.ps1 帮助与当前版本功能总览" -ForegroundColor Cyan
    Write-Host "========================================================================" -ForegroundColor Cyan
    Write-Host ""
    Write-Host "[一、常用启动命令]" -ForegroundColor Yellow
    Write-Host "  .\build.ps1                         仅编译 tank_kingdom"
    Write-Host "  .\build.ps1 -Run                    编译并运行标准模式（4 元老，手工按 1/2/3/4 注入需求）"
    Write-Host "  .\build.ps1 -Run -AutoEconomy       编译并开启自主演化模式（等价传 --auto-economy）"
    Write-Host "  .\build.ps1 -AutoEconomy            同上（自动编译并开启自主演化模式）"
    Write-Host "  .\build.ps1 -Run -AutoEconomy -GameArgs '--seed','7','--speed','5'"
    Write-Host "                                      透传额外参数给 tank_kingdom.exe（支持 --help 查看全量 CLI）"
    Write-Host "  .\build.ps1 -Clean                  清理 build 目录后重新配置并编译"
    Write-Host "  .\build.ps1 -Help                   显示本帮助（不编译、不启动游戏）"
    Write-Host ""
    Write-Host "[二、当前版本都实现了什么（AI 们到底干了啥）]" -ForegroundColor Yellow
    Write-Host "  1. 三层单向控制架构 + 确定性引擎"
    Write-Host "     - 王国层(需求/压力/自主演化) -> 群体层(职业命令与动态 beta) -> 个体层(打分选态)"
    Write-Host "     - 固定七段同步钟、唯一随机源 tk::Rng、全状态 64 位指纹，0.5x~500x/--turbo 逐位一致"
    Write-Host "     - 双向禁止心灵感应：个体只在 10x10 据点内接新令并上报生理，野外沿用旧令"
    Write-Host "  2. 初始 4 位创世元老（终身锁职，不可转职）"
    Write-Host "     - #1 伐木工 | #2 工匠(开局待命，有农场工地即动工) | #3 猎人(开局限定，永不新增) | #4 矿工"
    Write-Host "  3. 生理三态与公平粮食体系（v4）"
    Write-Host "     - 饱食消耗：据点内 Idle 1x（36 tick 掉 1），其余一切状态/野外 3x（12 tick 掉 1）"
    Write-Host "     - 生理三态：Healthy[健康] / Weakened[虚弱](仅猎人，不扣血仍工作) / Starving[饥饿](非猎人，扣血至 1、不可工作)"
    Write-Host "     - 精确往返饱食门控（非免疫量力而行，买不起不出门）+ 动态注意力 B2（alpha=3.20, lambda=0.20）"
    Write-Host "     - 低饱食优先公平分粮：猎人优先吃肉(+10)，非猎人优先吃小麦(+3)，无首选再吃另一种"
    Write-Host "  4. 3x3 农场与农业闭环"
    Write-Host "     - 规划农场(需木 6，自动产生木材压力) -> 伐木工砍木 -> 原子扣木开工 -> 工匠施工(20 tick)"
    Write-Host "     - 完工后农民 1 对 1 绑定：播种 9 格 -> 55 tick 成熟 -> 收获小麦(单格 3 份，单趟背 12)回据点入库"
    Write-Host "  5. 自主演化模式（-AutoEconomy / --auto-economy）"
    Write-Host "     - 取消花粮主动招募，改为固定每 100 tick 外生自然新增 1 人口（即使挨饿也照涨，上限 48）"
    Write-Host "     - 猎人仅开局 1 位，绝不给新增人口分配或转职成猎人"
    Write-Host "     - 所有新增人口在据点内空手时可按王国需求随时动态转职（伐木工/工匠/农民/矿工）"
    Write-Host "     - 去掉首座农场硬编码，纯饱食度+边界储备奖励在人口压力下自主触发规划 3x3 农场"
    Write-Host ""
    Write-Host "[三、局内按键]" -ForegroundColor Yellow
    Write-Host "  1 木材 | 2 肉类 | 3 铁矿 | 4 手动规划农场 | 0/S 停工 | [ ] 变速(含 0.5x) | SPACE 暂停 | R 重开 | Q 退出"
    Write-Host ""
    Write-Host "[四、验证命令]" -ForegroundColor Yellow
    Write-Host "  cmake --build build --target verify; .\build\bin\verify.exe"
    Write-Host "  .\tools\smoke_test.ps1"
    Write-Host ""
    exit 0
}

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

if ($Run -or $AutoEconomy) {
    $runArgs = @()
    if ($AutoEconomy) { $runArgs += "--auto-economy" }
    if ($GameArgs -and $GameArgs.Count -gt 0) { $runArgs += $GameArgs }
    if ($runArgs.Count -gt 0) {
        Write-Host "==> 启动: $exe $($runArgs -join ' ')" -ForegroundColor Cyan
    }
    & $exe @runArgs
}
