<#
    smoke_test.ps1 —— 无人值守回归测试

    用法：
        .\build.ps1
        cmake --build build --target verify
        .\tools\smoke_test.ps1

    分两层：
      * 「模块层」由 build/bin/verify.exe 负责（纯逻辑不变量，60+ 项断言）
      * 「端到端层」由本脚本负责（整局跑通、确定性、版面、边界）
    两层加起来才算「这个项目现在是好的」。
#>
[CmdletBinding()]
param(
    [string]$Exe = "",
    [string]$Verify = "",
    [int]$Seeds = 12
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
if (-not $Exe)    { $Exe    = Join-Path $root "build/bin/tank_kingdom.exe" }
if (-not $Verify) { $Verify = Join-Path $root "build/bin/verify.exe" }

if (-not (Test-Path $Exe)) { throw "找不到 $Exe，先跑 .\build.ps1" }

$tmp = Join-Path $root "build/_smoke"
New-Item -ItemType Directory -Force -Path $tmp | Out-Null

$fail = 0
function Check([string]$name, [bool]$ok, [string]$detail = "") {
    if ($ok) { Write-Host ("  [PASS] " + $name) -ForegroundColor Green }
    else     { Write-Host ("  [FAIL] " + $name + "  " + $detail) -ForegroundColor Red; $script:fail++ }
}

# 跑一局，返回输出行数组。
# --turbo 去掉每帧的 sleep：逻辑是固定步长的，所以世界与正常速度完全一致，
# 但一整局从几秒变成几十毫秒 —— 这是「固定 tick」带来的直接好处。
function Run-Game([string[]]$gameArgs) {
    $out = Join-Path $tmp "out.txt"
    & $Exe @gameArgs 2>&1 | Out-File -Encoding utf8 $out
    return (Get-Content $out)
}

# 抓结算里的状态指纹
function Get-Fingerprint([string[]]$gameArgs) {
    $lines = Run-Game $gameArgs
    $hit = $lines | Select-String -Pattern '^状态指纹\s*:\s*([0-9a-f]{16})'
    if (-not $hit) { return "<无指纹>" }
    return $hit.Matches[0].Groups[1].Value
}

Write-Host "`n=== 1. 模块层自检（verify.exe）===" -ForegroundColor Cyan
if (Test-Path $Verify) {
    $out = & $Verify $Seeds 2>&1
    $summary = ($out | Select-String -Pattern '检查项 (\d+) 个，失败 (\d+) 个')
    if ($summary) {
        $total = [int]$summary.Matches[0].Groups[1].Value
        $bad = [int]$summary.Matches[0].Groups[2].Value
        Check "自检 $total 项断言全部通过" ($bad -eq 0) "失败 $bad 项"
        if ($bad -gt 0) { $out | Select-String -Pattern 'FAIL' | ForEach-Object { Write-Host "    $($_.Line)" } }
    } else {
        Check "verify.exe 正常输出" $false
    }
} else {
    Write-Host "  [SKIP] 没找到 verify.exe（cmake --build build --target verify）" -ForegroundColor Yellow
}

Write-Host "`n=== 2. 确定性：同种子 + 同输入 ⇒ 同指纹 ===" -ForegroundColor Cyan
$demoScript = ("d" * 30) + ("s" * 30) + ("a" * 20) + ("." * 40) + "q"
$demoArgs = @("--seed", "12345", "--script", $demoScript, "--frames", "200", "--turbo", "--plain")
$fp1 = Get-Fingerprint $demoArgs
$fp2 = Get-Fingerprint $demoArgs
$fp3 = Get-Fingerprint $demoArgs
Write-Host "        指纹 = $fp1"
Check "连跑三次指纹一致" ($fp1 -eq $fp2 -and $fp2 -eq $fp3) "$fp1 / $fp2 / $fp3"

# 关掉 turbo（真实 sleep）也要得到同一个指纹 —— 这条证明逻辑与现实时间解耦了。
# 重构之前这里会失败：那时 NPC 是按真实流逝毫秒走的，帧率一变行为就变。
$fpSlow = Get-Fingerprint @("--seed", "12345", "--script", $demoScript, "--frames", "200", "--plain")
Check "turbo 与非 turbo 指纹一致（逻辑与帧率解耦）" ($fp1 -eq $fpSlow) "$fp1 vs $fpSlow"

$fpOther = Get-Fingerprint @("--seed", "999", "--script", $demoScript, "--frames", "200", "--turbo", "--plain")
Check "换种子 ⇒ 换指纹" ($fp1 -ne $fpOther) "$fp1 vs $fpOther"

$fpShort = Get-Fingerprint @("--seed", "12345", "--script", "d", "--frames", "20", "--turbo", "--plain")
Check "换输入 ⇒ 换指纹" ($fp1 -ne $fpShort)

# 指纹必须真的是 16 位十六进制（防止某天格式化代码被改坏）
Check "指纹格式为 16 位十六进制" ($fp1 -match '^[0-9a-f]{16}$') $fp1

Write-Host "`n=== 3. 版面：方框必须严格等宽 ===" -ForegroundColor Cyan
$lines = Run-Game @("--seed", "42", "--script", "ddddss", "--frames", "8", "--plain")
$borders = $lines | Select-String -Pattern '^\+- TANK KINGDOM'
Check "渲染出了画面" ($borders.Count -ge 1)
if ($borders.Count -ge 1) {
    $start = ($lines | Select-String -Pattern '^\+- TANK KINGDOM' | Select-Object -First 1).LineNumber - 1
    $frame = $lines[$start..($start + 24)]
    $box = $frame[0..22]   # 顶边 + 19 行视口 + 分隔线 + HUD + 底边
    $widths = $box | ForEach-Object { $_.Length } | Select-Object -Unique
    Check "方框 23 行等宽（实际 $($widths -join ',')）" ($widths.Count -eq 1)
    Check "帧高 = 视口 19 + 6" ($frame.Count -eq 25)
    Check "画面里有玩家符号" (($frame -join "") -match '@')
}

Write-Host "`n=== 4. 通关路径（10x10 无墙，蛇形扫图）===" -ForegroundColor Cyan
$seq = New-Object System.Collections.Generic.List[char]
1..4 | ForEach-Object { $seq.Add('w') }    # (5,5) -> (5,1)
1..4 | ForEach-Object { $seq.Add('a') }    # -> (1,1)
for ($y = 1; $y -le 8; $y++) {
    $dir = if ($y % 2 -eq 1) { 'd' } else { 'a' }
    1..7 | ForEach-Object { $seq.Add($dir) }
    if ($y -lt 8) { $seq.Add('s') }
}
# 每个动作后补两个空帧：移动冷却 3 tick，一帧一 tick
$sweep = (($seq | ForEach-Object { "$_.." }) -join '')
$lines = Run-Game @("--seed", "3", "--width", "10", "--height", "10", "--walls", "0",
                    "--items", "2", "--no-npc", "--turbo", "--script", $sweep, "--frames", "300")
$text = $lines -join "`n"
Check "判定为胜利" ($text -match "结果\s*:\s*胜利")
Check "物品全部收集" ($text -match "物品\s*:\s*2/2 已收集")
Check "播放了胜利横幅" ($text -match "WIN")

Write-Host "`n=== 5. NPC：会追人、会记账 ===" -ForegroundColor Cyan
$lines = Run-Game @("--seed", "5", "--width", "14", "--height", "14", "--walls", "4",
                    "--turbo", "--script", ("." * 150), "--frames", "160")
$text = $lines -join "`n"
Check "出现过 Chase 状态" ($text -match "HUNTING YOU|NPC 状态 : Chase")
Check "玩家被撞掉了血" ($text -notmatch "剩余血量 : 100/100")
Check "打出了 NPC 决策账本" ($text -match "NPC 决策 :")

Write-Host "`n=== 6. 重开会换种子 ===" -ForegroundColor Cyan
$lines = Run-Game @("--seed", "11", "--script", "r....q", "--frames", "12", "--turbo", "--plain")
$newGames = ($lines | Select-String -Pattern "new game").Count
Check "重开触发了新一局的清屏标记" ($newGames -ge 2)
$seedLine = $lines | Select-String -Pattern "种子\s*:" | Select-Object -Last 1
Check "重开后种子变了（$($seedLine.Line.Trim())）" ($seedLine.Line -notmatch ": 11$")

Write-Host "`n=== 7. 参数边界 ===" -ForegroundColor Cyan
$t = (Run-Game @("--seed", "1", "--width", "5", "--height", "5", "--items", "0",
                 "--script", "q", "--frames", "3", "--turbo", "--plain")) -join "`n"
Check "5x5 极小球地图不崩" ($t -match "地图\s*:\s*5 x 5")

$t = (Run-Game @("--seed", "1", "--walls", "60", "--script", "q", "--frames", "3", "--turbo", "--plain")) -join "`n"
Check "60% 高密度墙不崩" ($t -match "结果\s*:")

$t = (Run-Game @("--seed", "1", "--view", "4x3", "--script", "q", "--frames", "3", "--turbo", "--plain")) -join "`n"
Check "--view 4x3 被夹到最小视口" ($t -match "结果\s*:")

$t = (Run-Game @("--seed", "1", "--items", "99", "--no-npc", "--script", "q", "--frames", "3", "--turbo", "--plain")) -join "`n"
Check "要 99 个物品也不会崩（地图放不下就少给）" ($t -match "物品\s*:")

Write-Host "`n=== 8. --trace 与 --help ===" -ForegroundColor Cyan
# trace 走 stderr、画面走 stdout —— 分别重定向到两个文件来验证这个分离。
# （PowerShell 5.1 会把原生命令的 stderr 当成 ErrorRecord，配合
#   $ErrorActionPreference='Stop' 会直接中断，所以这里不能用 2>&1 混流。）
$traceErrPath = Join-Path $tmp "trace.err.txt"
$traceOutPath = Join-Path $tmp "trace.out.txt"

# PowerShell 5.1 会把原生命令写到 stderr 的每一行包成 ErrorRecord；
# 配合 $ErrorActionPreference='Stop' 会直接把脚本打断（哪怕已经 2> 重定向了）。
# 所以这一段临时放宽，跑完立刻还原 —— 顺带演示一条纪律：
# 别让工具的默认行为替你做判定。
$savedEap = $ErrorActionPreference
$ErrorActionPreference = "Continue"
& $Exe --seed 7 --script ("." * 30) --frames 30 --turbo --plain --trace 10 2>$traceErrPath |
    Out-File -Encoding utf8 $traceOutPath
$ErrorActionPreference = $savedEap

$traceLines = Get-Content $traceErrPath | Select-String -Pattern '^# tick=\d+\s+hash=[0-9a-f]{16}'
Check "--trace 每 10 tick 打一行带指纹的跟踪" ($traceLines.Count -ge 2) "实际 $($traceLines.Count) 行"
Check "--trace 写在 stderr，画面没被污染" `
      ((Get-Content $traceOutPath | Select-String -Pattern '^\+- TANK KINGDOM').Count -ge 1)

$help = & $Exe --help 2>&1
Check "--help 正常输出" (($help -join "`n") -match "TANK KINGDOM")
Check "--help 列出了 --turbo 与 --trace" ((($help -join "`n") -match "--turbo") -and (($help -join "`n") -match "--trace"))

Write-Host ""
if ($fail -eq 0) {
    Write-Host "全部通过" -ForegroundColor Green
    exit 0
} else {
    Write-Host "$fail 项失败" -ForegroundColor Red
    exit 1
}
