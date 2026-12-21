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
    Write-Host "     - #1 伐木工 | #2 工匠(开局待命，有农场在建即赴中心施工) | #3 猎人(开局限定，永不新增) | #4 矿工"
    Write-Host "  3. 生理三态与公平粮食体系（v4）"
    Write-Host "     - 饱食消耗：据点内 Idle 1x（36 tick 掉 1），其余一切状态/野外 3x（12 tick 掉 1）"
    Write-Host "     - 生理三态：Healthy[健康] / Weakened[虚弱](仅猎人，不扣血仍工作) / Starving[饥饿](非猎人，扣血至 1、不可工作)"
    Write-Host "     - 精确往返饱食门控（非免疫量力而行，买不起不出门）+ 动态注意力 B2（alpha=3.20, lambda=0.20）"
    Write-Host "     - 低饱食优先公平分粮：猎人优先吃肉(+10)，非猎人优先吃小麦(+3)，无首选再吃另一种"
    Write-Host "     - 统一回血：据点内 Rest 且 Healthy、satiety>90（非无家可归）每 10 tick +10 HP（封顶 maxHp）；Idle/Rest 且 satiety<=90 可申请进食，进食使饱食>0 即恢复 Healthy"
    Write-Host "  4. 3x3 农场与农业闭环（开局不预置农场；按 4 或自治决策先登记待建意向，不生成实体）"
    Write-Host "     - 待建意向(每座 10 木 + 10 铁，规划即同时计入建造来源木压 + 铁压双压) -> 伐木工砍木、矿工挖铁入库 -> ⑥-1b 备齐并一次性原子扣除 10 木 + 10 铁时才生成在建农场实体并同刻开工"
    Write-Host "     - 工匠必须站到农场 3x3 中心 origin+(1,1) 才推进施工，读条 8 tick(与住房同源)；邻格/边缘/角落不涨进度"
    Write-Host "     - 完工后农民 1 对 1 绑定：播种 9 格 -> 55 tick 成熟 -> 收获小麦(单格 3 份，单趟背 12)回据点入库"
    Write-Host "     - 压力口径：木压力/食物压力/铁压力；食物压力=手动+饥饿上报+周转，事件消息写作 压力 木X 食物Y 铁Z"
    Write-Host "     - 右栏统一王国观测台：三压力来源拆分、生态/矿点(含开局耕地0)、三群体据点口径聚合、工种/警讯、规划/在途施工/待建、R 奖励分/当前决策/理由/Top3候选分；不再显示个人行"
    Write-Host "  4b. 2x3 树场与全包林业闭环（v6 Round 2；按 5 手动立项，不进入自治决策候选）"
    Write-Host "     - 树场：工作造物 2x3=6 格、20 木(0 铁)、200 HP、与农场同源 8 tick 工期；待建意向只计木压，不计铁压"
    Write-Host "     - 按 5 登记待建树场意向(20 木，受 18 座工程上限约束，选址同时避开 3x3 农场与 2x3 树场意向)；⑥-1b 备齐 20 木才一次性原子扣木生成 TreeFarm 并开工"
    Write-Host "     - 工匠必须站到树场中心 origin+(1,1) 才推进施工；1 农民 1 对 1 绑定：播 6 格(各 1 tick) -> 每格独立 120 tick 生长 -> 砍树 6 tick -> 背 1 木回据点交货，该格回空地可再种"
    Write-Host "     - 树场成熟树不写入自然生态 ResourceField、不占自然树上限；左栏字形 计划p/施工h/空地./生长t/成熟Y（避开自然树 T）；右栏仅存在树场/意向时增一行状态"
    Write-Host "  4c. 士兵本体与群体层巡逻/区域警戒（v6 Round 6）"
    Write-Host "     - 转化来源：平民或任意非元老非猎人工人（含已绑定农田/树场农民，强转自动解绑释放认领）；一次性 1 木 + 1 铁，转化后不可逆"
    Write-Host "     - 士兵属性：150 HP、攻击 20 / 5 tick、5x5 侦查；与工人同级占格互斥；计入人口占床位，超容时豁免无家可归"
    Write-Host "     - 随身粮袋 100：所有存活状态恒每 6 tick 耗 1 点（先粮袋后自身），不足返航阈值即回据点补粮（先小麦+3 后肉+5，可溢出封顶 100，空仓补 0 也出发）；非 Combat 且饱食>90 每 10 tick 回 10 HP"
    Write-Host "     - 士兵群体层双重调度：Patrol 绕造物/据点外圈闭环巡逻；AreaAlert 前往工人受伤(+1)/阵亡(+3)权重最高 10x10 区域警戒；王国层只收 O(1) 摘要不见坐标"
    Write-Host "     - 左栏士兵亮青 'D'；右栏士兵行在人数>0 时追加 战X 补Y（零士兵基线逐字不变）"
    Write-Host "  5. 自主演化模式（-AutoEconomy / --auto-economy）"
    Write-Host "     - 取消花粮主动招募，改为固定每 100 tick 外生自然新增 1 人口（即使挨饿也照涨，上限 48）"
    Write-Host "     - 猎人仅开局 1 位，绝不给新增人口分配或转职成猎人"
    Write-Host "     - 所有新增人口在据点内空手时可按王国需求随时动态转职（伐木工/工匠/农民/矿工）"
    Write-Host "     - 首座农场也不预置：自治决策只登记待建意向，备齐 10 木 + 10 铁并一次性原子扣料后才生成在建农场，完工后才能耕种"
    Write-Host ""
    Write-Host "[三、局内按键]" -ForegroundColor Yellow
    Write-Host "  1 木材 | 2 肉类 | 3 铁矿 | 4 手动登记农场待建意向(每座 10 木 + 10 铁双压，备齐后原子扣料开工) | 5 规划 2x3 树场(20 木待建意向，只计木压) | 0/S 停工 | [ ] 变速(含 0.5x) | SPACE 暂停 | R 重开 | Q 退出"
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
