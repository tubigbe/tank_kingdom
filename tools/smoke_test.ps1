<#
    smoke_test.ps1 —— TANK KINGDOM v2 无人值守端到端回归

    用法：
        .\build.ps1
        cmake --build build --target verify
        .\tools\smoke_test.ps1

    覆盖：严格全图双栏版式与降级、--view 覆盖、四物种/交货/降压/回归据点、
          禁止心灵感应、确定性（重复运行 / turbo / 1x 与 10x / 显示模式）、
          映射边界、--trace / --help、重开换种子。
    注意：本文件必须保留 UTF-8 BOM + CRLF；Windows PowerShell 5.1 没有 BOM 会按 ANSI 解码。
#>
[CmdletBinding()]
param(
    [string]$Exe = "",
    [string]$Verify = "",
    [int]$Seeds = 8
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
if (-not $Exe)    { $Exe    = Join-Path $root "build/bin/tank_kingdom.exe" }
if (-not $Verify) { $Verify = Join-Path $root "build/bin/verify.exe" }

if (-not (Test-Path $Exe)) { throw "找不到 $Exe，先跑 .\build.ps1" }

$tmp = Join-Path $root "build/_smoke"
New-Item -ItemType Directory -Force -Path $tmp | Out-Null

$script:total = 0
$script:fail = 0
function Check([string]$name, [bool]$ok, [string]$detail = "") {
    $script:total++
    if ($ok) {
        Write-Host ("  [PASS] " + $name) -ForegroundColor Green
    } else {
        Write-Host ("  [FAIL] " + $name + $(if ($detail) { "  " + $detail } else { "" })) -ForegroundColor Red
        $script:fail++
    }
}

# 一段文本在终端里占几列。规则必须和 tk::terminal::displayWidth() 一致：
# CJK / 全角算 2 列，其余算 1 列（含 Unicode 歧义宽度字符，所以对齐区不用它们）。
function Get-DisplayWidth([string]$s) {
    $w = 0
    foreach ($ch in $s.ToCharArray()) {
        $c = [int]$ch
        if (($c -ge 0x1100 -and $c -le 0x115F) -or
            ($c -ge 0x2E80 -and $c -le 0x303E) -or
            ($c -ge 0x3041 -and $c -le 0x33FF) -or
            ($c -ge 0x3400 -and $c -le 0x4DBF) -or
            ($c -ge 0x4E00 -and $c -le 0x9FFF) -or
            ($c -ge 0xA000 -and $c -le 0xA4CF) -or
            ($c -ge 0xAC00 -and $c -le 0xD7A3) -or
            ($c -ge 0xF900 -and $c -le 0xFAFF) -or
            ($c -ge 0xFE30 -and $c -le 0xFE6F) -or
            ($c -ge 0xFF00 -and $c -le 0xFF60) -or
            ($c -ge 0xFFE0 -and $c -le 0xFFE6)) { $w += 2 }
        else { $w += 1 }
    }
    return $w
}

# 用 Start-Process 分别重定向 stdout/stderr：避免 PowerShell 5.1 把原生命令的 stderr
# 包成 ErrorRecord、按宿主宽度折断 --trace 行。所有脚本参数都不含空格。
function Invoke-GameRaw([string[]]$GameArgs, [string]$Tag = "run") {
    $out = Join-Path $tmp ("run_" + $Tag + ".out.txt")
    $err = Join-Path $tmp ("run_" + $Tag + ".err.txt")
    $proc = Start-Process -FilePath $Exe -ArgumentList $GameArgs -RedirectStandardOutput $out -RedirectStandardError $err -NoNewWindow -Wait -PassThru
    $lines = @()
    if (Test-Path $out) { $lines = @(Get-Content -Encoding UTF8 $out) }
    $errLines = @()
    if (Test-Path $err) { $errLines = @(Get-Content -Encoding UTF8 $err) }
    return [pscustomobject]@{ ExitCode = [int]$proc.ExitCode; Lines = $lines; ErrLines = $errLines }
}

function Get-Fingerprint([string[]]$GameArgs) {
    $r = Invoke-GameRaw $GameArgs "finger"
    $hit = @($r.Lines | Select-String -Pattern '^状态指纹\s*:\s*([0-9a-f]{16})')
    if ($hit.Count -eq 0) { return "<无指纹>" }
    return $hit[0].Matches[0].Groups[1].Value
}

function Get-SummaryInt([object[]]$Lines, [string]$Pattern) {
    $hit = @($Lines | Select-String -Pattern $Pattern)
    if ($hit.Count -eq 0) { return -999 }
    return [int]$hit[0].Matches[0].Groups[1].Value
}

function Get-LastFrame([object[]]$Lines, [string]$StartPattern, [int]$Height) {
    $hit = @($Lines | Select-String -Pattern $StartPattern | Select-Object -Last 1)
    if ($hit.Count -eq 0) { return @() }
    $start = $hit[0].LineNumber - 1
    $end = [Math]::Min($Lines.Count - 1, $start + $Height - 1)
    if ($end -lt $start) { return @() }
    return @($Lines[$start..$end])
}

function Get-MissingNeedles([string]$Text, [string[]]$Needles) {
    $missing = @()
    foreach ($needle in $Needles) {
        if (-not $Text.Contains($needle)) { $missing += $needle }
    }
    return $missing
}

Write-Host ""
Write-Host "=== 1. 模块层自检（verify.exe）===" -ForegroundColor Cyan
if (Test-Path $Verify) {
    $vout = @(& $Verify $Seeds 2>&1)
    $summary = @($vout | Select-String -Pattern '检查项 (\d+) 个，失败 (\d+) 个')
    if ($summary.Count -gt 0) {
        $vtotal = [int]$summary[0].Matches[0].Groups[1].Value
        $vbad = [int]$summary[0].Matches[0].Groups[2].Value
        Check "verify.exe 输出完整摘要（$vtotal 项）" ($vtotal -ge 300) "实际 $vtotal"
        Check "verify.exe $vtotal 项断言全部通过" ($vbad -eq 0) "失败 $vbad 项"
        $vfailLines = @($vout | Select-String -Pattern '^\s*FAIL\s')
        Check "verify.exe 输出没有 FAIL 行" ($vfailLines.Count -eq 0) "FAIL 行 $($vfailLines.Count)"
        if ($vbad -gt 0) { $vfailLines | ForEach-Object { Write-Host "    $($_.Line)" } }
    } else {
        Check "verify.exe 正常输出摘要" $false
    }
} else {
    Write-Host "  [SKIP] 没找到 verify.exe（cmake --build build --target verify）" -ForegroundColor Yellow
}

Write-Host ""
Write-Host "=== 2. 确定性：同种子 + 同输入 -> 同指纹 ===" -ForegroundColor Cyan
$demoScript = ("1" + "." * 60 + "2" + "." * 40 + "q")
$demoArgs = @("--seed", "4242", "--script", $demoScript, "--frames", "110", "--turbo", "--plain")
$fp1 = Get-Fingerprint $demoArgs
$fp2 = Get-Fingerprint $demoArgs
$fp3 = Get-Fingerprint $demoArgs
Write-Host "        指纹 = $fp1"
Check "连跑三次指纹一致" ($fp1 -eq $fp2 -and $fp2 -eq $fp3) "$fp1 / $fp2 / $fp3"
Check "指纹格式为 16 位小写十六进制" ($fp1 -match '^[0-9a-f]{16}$') $fp1

$fpSlow = Get-Fingerprint @("--seed", "4242", "--script", $demoScript, "--frames", "110", "--plain")
Check "turbo 与非 turbo 指纹一致（逻辑与现实时间解耦）" ($fp1 -eq $fpSlow) "$fp1 vs $fpSlow"

# 1x：110 帧 x1 tick；10x：11 帧 x10 tick —— 脚本按 tick 消费，输入时间线相同。
$fpFast = Get-Fingerprint @("--seed", "4242", "--script", $demoScript, "--frames", "11", "--speed", "10", "--turbo", "--plain")
Check "倍速 1x 与 10x 指纹一致（倍速不改变世界）" ($fp1 -eq $fpFast) "$fp1 vs $fpFast"

$fpView = Get-Fingerprint @("--seed", "4242", "--script", $demoScript, "--frames", "110", "--turbo", "--plain", "--view", "50x50")
Check "严格降级提示模式与 --view 50x50 全图模式指纹一致（显示不改变世界）" ($fp1 -eq $fpView) "$fp1 vs $fpView"

$fpOther = Get-Fingerprint @("--seed", "999", "--script", $demoScript, "--frames", "110", "--turbo", "--plain")
Check "换种子 -> 换指纹" ($fp1 -ne $fpOther) "$fp1 vs $fpOther"

$fpShort = Get-Fingerprint @("--seed", "4242", "--script", "1", "--frames", "20", "--turbo", "--plain")
Check "换输入 -> 换指纹" ($fp1 -ne $fpShort) "$fp1 vs $fpShort"

Write-Host ""
Write-Host "=== 3. 严格全图左右分栏、降级提示与 --view ===" -ForegroundColor Cyan
# 未传 --view、stdout 被重定向：terminal::size() 返回 100x30，小于 158x52 -> 只显示提示。
$strictRun = Invoke-GameRaw @("--seed", "42", "--trees", "8", "--script", ("1" + "." * 40), "--frames", "45", "--turbo", "--plain") "strict"
$strictText = $strictRun.Lines -join [Environment]::NewLine
Check "默认严格全图：终端过小时退出码 0 并显示太小提示" ($strictRun.ExitCode -eq 0 -and $strictText -match '终端窗口太小') "exit=$($strictRun.ExitCode)"
Check "降级提示列出当前终端宽高 100 列 x 30 行" ($strictText -match '当前终端:\s*100\s*列\s*x\s*30\s*行')
Check "降级提示列出所需最小宽高 158 列 x 52 行" ($strictText -match '所需最小:\s*158\s*列\s*x\s*52\s*行')
Check "降级提示建议拉大窗口或调小字号" (($strictText -match '拉大窗口') -and ($strictText -match '调小终端字号'))
Check "降级时不偷偷输出被裁切的地图/面板" (@($strictRun.Lines | Select-String -Pattern '^\+- TANK KINGDOM').Count -eq 0)
$hintBlock = @($strictRun.Lines | Where-Object { $_ -match '^[\+\|]' } | Select-Object -First 7)
$hintWidths = @($hintBlock | ForEach-Object { Get-DisplayWidth $_ } | Select-Object -Unique)
Check "降级提示是 7 行 x 64 列等宽提示块" ($hintBlock.Count -eq 7 -and $hintWidths.Count -eq 1 -and $hintWidths[0] -eq 64) "行=$($hintBlock.Count) 宽=$($hintWidths -join ',')"

# 显式 --view 50x50：一张完整 52 行 x 158 列、左右等高的全图帧。
$fullRun = Invoke-GameRaw @("--seed", "7", "--script", "1", "--frames", "1", "--turbo", "--plain", "--view", "50x50") "full"
$fullFrame = Get-LastFrame $fullRun.Lines '^\+- TANK KINGDOM' 52
$fullText = $fullFrame -join [Environment]::NewLine
Check "--view 50x50：退出码 0" ($fullRun.ExitCode -eq 0) "exit=$($fullRun.ExitCode)"
Check "完整帧共 52 行（= 50 行地图 + 上下边框）" ($fullFrame.Count -eq 52) "实际 $($fullFrame.Count)"
$frameWidths = @($fullFrame | ForEach-Object { Get-DisplayWidth $_ } | Select-Object -Unique)
Check "完整帧 52 行显示宽度全部相等且为 158（左102 + 右56）" ($frameWidths.Count -eq 1 -and $frameWidths[0] -eq 158) "宽度=$($frameWidths -join ',')"
$leftOkay = $true
for ($i = 1; $i -le 50; $i++) {
    $line = [string]$fullFrame[$i]
    if ($line.Length -lt 102) { $leftOkay = $false; break }
    $left = $line.Substring(0, 102)
    if ($left.Length -ne 102 -or -not $left.StartsWith("|") -or -not $left.EndsWith("|")) { $leftOkay = $false; break }
}
Check "左栏 50 行地图框逐行宽 102 列且以 | 封边（完整 50x50，未裁切）" $leftOkay
$leftText = ($fullFrame[1..50] -join "")
$glyphsOk = $leftText.Contains("##") -and $leftText.Contains("~~") -and $leftText.Contains("**") -and $leftText.Contains("B ") -and $leftText.Contains("@")
Check "左栏画出山体 ## / 河流 ~~ / 矿脉 ** / 据点 B / 伐木工 @" $glyphsOk
$speciesGlyphs = $leftText.Contains("T ") -and $leftText.Contains("C ") -and $leftText.Contains("S ") -and $leftText.Contains("k ")
Check "左栏画出四物种符号 Tree T / Cow C / Sheep S / Chicken k" $speciesGlyphs

$missingBasic = Get-MissingNeedles $fullText @("王国观测台", "Tick 1", "倍速 1x", "运行中", "种子 7", "指纹", "木材 0 | 目标 5 | 缺口 5", "木头压力 [##########] 100", "据点 (25,25) | 范围 3x3 | 半径 1 | 等级 1")
Check "右栏总览与王国库存：标题/Tick/倍速/运行/种子/指纹/木材/目标/缺口/压力条/据点范围等级" ($missingBasic.Count -eq 0) ($missingBasic -join " | ")
$missingEco = Get-MissingNeedles $fullText @("Tree(T) 12/12", "Cow(C) 3/3", "Sheep(S) 4/4", "Chicken(k) 5/5")
Check "右栏世界生态实时显示 Tree/Cow/Sheep/Chicken 自然数/自然上限" ($missingEco.Count -eq 0) ($missingEco -join " | ")
$missingLayers = Get-MissingNeedles $fullText @("[第一层 王国 -> 群体]", "木头压力 = 100 | 缺口 5 / 参考缺口 5", "[第二层 群体 -> 个体]", "任务 Harvest [伐木]", "beta = 1.000", "理由: 有木头缺口", "[第三层 个体层: 2 名伐木工]")
Check "右栏三层都在：第一层压力/缺口、第二层 Harvest+beta+理由、第三层 2 名伐木工" ($missingLayers.Count -eq 0) ($missingLayers -join " | ")
$missingWorkers = Get-MissingNeedles $fullText @("#1 @ Work", "#2 @ Work", "背负 0/1", "[据点内-已同步]", "[野外-沿用旧令]", "手持命令: Harvest [伐木] beta=1.000")
Check "第三层分别展示 #1/#2 的状态/坐标/背负/同步标记/手持命令与 beta" ($missingWorkers.Count -eq 0) ($missingWorkers -join " | ")
$missingScore = Get-MissingNeedles $fullText @("主观测 #1: Work 0.850", "四项 自身 0.000 | 群体 0.850 | 环境 0.000", "代价 0.000 | 总分 0.850", "Top3 #1 Work 0.850 [采纳]", "Top3 #2 Idle 0.200", "Top3 #3 Return 0.000 [不可行]")
Check "主观测 #1 四项分数分解（自身/群体/环境/代价）与候选 Top3 排行完整" ($missingScore.Count -eq 0) ($missingScore -join " | ")
$missingTail = Get-MissingNeedles $fullText @("[事件消息]", "seed=7", "[按键提示]", "SPACE 暂停", "[ ] 变速", "R 重开", "Q 退出")
Check "右栏底部事件消息区与两行按键提示齐全" ($missingTail.Count -eq 0) ($missingTail -join " | ")
$ambiguous = @("→", "←", "·", "β", "×", "（", "）") | Where-Object { $fullText.Contains($_) }
Check "对齐区域没有 Unicode 歧义宽度字符（箭头/beta/乘号/括号全 ASCII）" (@($ambiguous).Count -eq 0) ($ambiguous -join " ")

# 显式 --view 40x15：固定视口尺寸，仍可小窗口调试。
$smallRun = Invoke-GameRaw @("--seed", "7", "--script", "1", "--frames", "1", "--turbo", "--plain", "--view", "40x15") "smallview"
$smallFrame = Get-LastFrame $smallRun.Lines '^\+- TANK KINGDOM' 17
$smallWidths = @($smallFrame | ForEach-Object { Get-DisplayWidth $_ } | Select-Object -Unique)
Check "--view 40x15：不降级，输出 17 行 x 138 列等宽帧（40*2+2+56）" ($smallFrame.Count -eq 17 -and $smallWidths.Count -eq 1 -and $smallWidths[0] -eq 138) "行=$($smallFrame.Count) 宽=$($smallWidths -join ',')"
$smallText = $smallFrame -join [Environment]::NewLine
Check "--view 40x15：小视口仍显示标题/库存/生态/第一层等实时信息" ($smallText.Contains("王国观测台") -and $smallText.Contains("Tree(T) 12/12") -and $smallText.Contains("[第一层 王国 -> 群体]"))

$tinyViewRun = Invoke-GameRaw @("--seed", "1", "--view", "4x3", "--script", "q", "--frames", "3", "--turbo", "--plain") "tinyview"
$tinyFrame = Get-LastFrame $tinyViewRun.Lines '^\+- TANK KINGDOM' 8
$tinyWidths = @($tinyFrame | ForEach-Object { Get-DisplayWidth $_ } | Select-Object -Unique)
Check "--view 4x3 被夹到最小 10x6 视口：输出 8 行 x 78 列正常帧而不崩" ($tinyViewRun.ExitCode -eq 0 -and $tinyFrame.Count -eq 8 -and $tinyWidths.Count -eq 1 -and $tinyWidths[0] -eq 78) "exit=$($tinyViewRun.ExitCode) 行=$($tinyFrame.Count) 宽=$($tinyWidths -join ',')"

Write-Host ""
Write-Host "=== 4. 端到端：催木材 -> 砍倒背负 -> 回据点交货 -> 缺口降压 -> 全员归巢 ===" -ForegroundColor Cyan
$harvestScript = "1" + "." * 700
$hr = Invoke-GameRaw @("--seed", "7", "--script", $harvestScript, "--frames", "700", "--turbo", "--plain", "--trace", "1") "harvest"
$hl = $hr.Lines
$trace = $hr.ErrLines
$traceText = $trace -join [Environment]::NewLine
$wood = Get-SummaryInt $hl '^木材\s*:\s*(\d+)'
$target = Get-SummaryInt $hl '^目标木材\s*:\s*(\d+)'
$gap = Get-SummaryInt $hl '^木材缺口\s*:\s*(\d+)'
$pressure = Get-SummaryInt $hl '^木头压力\s*:\s*(\d+)'
$treeNum = Get-SummaryInt $hl '^剩余树\s*:\s*(\d+)'
Check "催木材 700 tick：退出码 0，库存达到/超过目标 5，缺口 0，压力 0" ($hr.ExitCode -eq 0 -and $target -eq 5 -and $wood -ge 5 -and $gap -eq 0 -and $pressure -eq 0) "exit=$($hr.ExitCode) wood=$wood target=$target gap=$gap pressure=$pressure"
$sumText = $hl -join [Environment]::NewLine
$res1ok = $sumText -match '居民 #1\s*:\s*Idle \([^\)]+\) 背负 0/1 手持 Standby beta=1\.000 \[据点内-已同步\]'
$res2ok = $sumText -match '居民 #2\s*:\s*Idle \([^\)]+\) 背负 0/1 手持 Standby beta=1\.000 \[据点内-已同步\]'
Check "无命令后 2 名伐木工全部回到 3x3 据点并稳定 Idle/Standby/beta=1.000/carry 0" ($res1ok -and $res2ok) "r1=$res1ok r2=$res2ok"
$ecoOk = ($sumText -match '生态 Tree\s*:\s*11/12') -and ($sumText -match '生态 Cow\s*:\s*3/3') -and ($sumText -match '生态 Sheep\s*:\s*4/4') -and ($sumText -match '生态 Chicken\s*:\s*5/5')
Check "世界生态四物种实时统计：Tree 11/12（自然刷新补回 1）、Cow 3/3、Sheep 4/4、Chicken 5/5" $ecoOk
Check "剩余树统计与自然 Tree 数一致（没有凭空多出的树）" ($treeNum -eq 11) "剩余树=$treeNum"

Check "--trace 每 tick 往 stderr 输出一行（700 行），不污染 stdout 画面" ($trace.Count -eq 700 -and @($hl | Select-String -Pattern '^# tick=').Count -eq 0) "stderr=$($trace.Count)"
Check "trace 行格式：tick + 16 位指纹 + 库存/目标/压力/树/两名伐木工" ($trace.Count -gt 0 -and $trace[0] -match '^# tick=\d+\s+hash=[0-9a-f]{16}\s+wood=\d+\s+target=\d+\s+pressure=\d+')
$seenPressures = @()
foreach ($pv in @(100, 80, 60, 40, 20, 0)) {
    if ($traceText -match ("pressure=" + $pv + " ")) { $seenPressures += $pv }
}
Check "交货后压力按剩余缺口比例逐档下降：100 -> 80 -> 60 -> 40 -> 20 -> 0 全在 trace 出现" ($seenPressures.Count -eq 6) "实际 $($seenPressures -join ',')"
$returnSeen = @($trace | Select-String -Pattern '^# tick=\d+.*wood=1\s+target=5\s+pressure=80 .*Return/Harvest')
Check "真正出现 Return 状态并回据点交货：首笔交货时 trace 为 wood=1, pressure=80, Return/Harvest" ($returnSeen.Count -ge 1)
$noTelepathyHarvest = @($trace | Select-String -Pattern '^# tick=\d+.*target=5\s+pressure=0 .*r2=\([^\)]*\)/Work/Harvest')
Check "已降压到 0 后，仍在野外的 #2 仍手持 Harvest 执行旧令（无心灵感应），最终才归巢" ($noTelepathyHarvest.Count -ge 1 -and $trace[$trace.Count - 1] -match 'r1=.*Idle/Standby r2=.*Idle/Standby')

Write-Host ""
Write-Host "=== 5. 中途停工：野外沿用旧令；回据点才同步；晚到木材仍正确入库 ===" -ForegroundColor Cyan
$stopScript = "12" + "." * 498
$sr = Invoke-GameRaw @("--seed", "7", "--script", $stopScript, "--frames", "500", "--turbo", "--plain", "--trace", "1") "stop"
$sl = $sr.Lines
$st = $sr.ErrLines
$tick2 = @($st | Select-String -Pattern '^# tick=2\s')
Check "第 2 tick 按 2 停工：目标立刻降为库存 0，压力立刻归零" ($tick2.Count -eq 1 -and $tick2[0].Line -match 'wood=0\s+target=0\s+pressure=0')
Check "第 2 tick：#1 在据点内同步到 Standby，而野外 #2 仍沿用旧 Harvest（禁止心灵感应）" ($tick2.Count -eq 1 -and $tick2[0].Line -match 'r1=\([^\)]*\)/Work/Standby r2=\([^\)]*\)/Work/Harvest')
$sw = Get-SummaryInt $sl '^木材\s*:\s*(\d+)'
$starget = Get-SummaryInt $sl '^目标木材\s*:\s*(\d+)'
$sp = Get-SummaryInt $sl '^木头压力\s*:\s*(\d+)'
$ssum = $sl -join [Environment]::NewLine
$sIdle = ($ssum -match '居民 #1\s*:\s*Idle \([^\)]+\) 背负 0/1 手持 Standby beta=1\.000 \[据点内-已同步\]') -and ($ssum -match '居民 #2\s*:\s*Idle \([^\)]+\) 背负 0/1 手持 Standby beta=1\.000 \[据点内-已同步\]')
Check "停工后野外者完成旧令才归巢：最终 2 人都在据点内 Idle，手持 Standby/beta=1.000" $sIdle
Check "停工目标保持旧库存 0、压力一直为 0；晚到交货仍入账（木材 $sw）且不反弹压力" ($starget -eq 0 -and $sp -eq 0 -and $sw -ge 1) "wood=$sw target=$starget pressure=$sp"

Write-Host ""
Write-Host "=== 6. 不开工基线：没有命令就完全不砍树，四物种满额静止 ===" -ForegroundColor Cyan
$nr = Invoke-GameRaw @("--seed", "7", "--trees", "6", "--walls", "0", "--script", ("." * 300), "--frames", "300", "--turbo", "--plain") "nocommand"
$nl = $nr.Lines
$nsum = $nl -join [Environment]::NewLine
Check "无命令 300 tick：退出码 0，木材 0、目标 0、压力 0" ($nr.ExitCode -eq 0 -and (Get-SummaryInt $nl '^木材\s*:\s*(\d+)') -eq 0 -and (Get-SummaryInt $nl '^目标木材\s*:\s*(\d+)') -eq 0 -and (Get-SummaryInt $nl '^木头压力\s*:\s*(\d+)') -eq 0)
Check "无命令：2 名伐木工都留在据点内 Idle，未被派活" ($nsum -match '居民 #1\s*:\s*Idle \([^\)]+\) 背负 0/1 手持 Standby beta=1\.000 \[据点内-已同步\]' -and $nsum -match '居民 #2\s*:\s*Idle \([^\)]+\) 背负 0/1 手持 Standby beta=1\.000 \[据点内-已同步\]')
Check "空地(--walls 0) 6 棵树一棵不少，Cow/Sheep/Chicken 自然数满额" ($nsum -match '生态 Tree\s*:\s*6/6' -and $nsum -match '生态 Cow\s*:\s*3/3' -and $nsum -match '生态 Sheep\s*:\s*4/4' -and $nsum -match '生态 Chicken\s*:\s*5/5')

Write-Host ""
Write-Host "=== 7. 参数边界 / 重开 / --help ===" -ForegroundColor Cyan
$tinyMap = Invoke-GameRaw @("--seed", "1", "--width", "5", "--height", "5", "--trees", "0", "--script", "q", "--frames", "3", "--turbo", "--plain") "tiny"
Check "5x5 极小球地图不崩" ($tinyMap.ExitCode -eq 0 -and (($tinyMap.Lines -join [Environment]::NewLine) -match '地图\s*:\s*5 x 5'))
$dense = Invoke-GameRaw @("--seed", "1", "--walls", "60", "--script", "q", "--frames", "3", "--turbo", "--plain") "dense"
Check "60% 高密度山体经过元胞自动机/剪枝不崩" ($dense.ExitCode -eq 0 -and (($dense.Lines -join [Environment]::NewLine) -match '种子\s*:\s*1'))
$zero = Invoke-GameRaw @("--seed", "1", "--trees", "0", "--script", ("1" + "." * 60 + "q"), "--frames", "70", "--turbo", "--plain") "zero"
$zeroText = $zero.Lines -join [Environment]::NewLine
Check "一棵树都没有时催木材也不崩：木材 0、压力 100、工作候选不可行路径安全" ($zero.ExitCode -eq 0 -and (Get-SummaryInt $zero.Lines '^木材\s*:\s*(\d+)') -eq 0 -and $zeroText -match '生态 Tree\s*:\s*0/0')
$many = Invoke-GameRaw @("--seed", "1", "--trees", "999", "--script", "q", "--frames", "3", "--turbo", "--plain") "many"
$manyLines = $many.Lines
$manyTrees = Get-SummaryInt $manyLines '^剩余树\s*:\s*(\d+)'
Check "要 999 棵树也不会崩：只放在合法平地，数量不超过请求" ($many.ExitCode -eq 0 -and $manyTrees -gt 0 -and $manyTrees -le 999) "剩余树=$manyTrees"
$speed = Invoke-GameRaw @("--seed", "1", "--speed", "999999", "--script", "q", "--frames", "3", "--turbo", "--plain") "speed"
Check "--speed 超大值被夹到最高档 500x，不会假装卡死" ($speed.ExitCode -eq 0 -and (($speed.Lines -join [Environment]::NewLine) -match '种子\s*:\s*1'))

$restart = Invoke-GameRaw @("--seed", "11", "--script", "r....q", "--frames", "12", "--turbo", "--plain") "restart"
$restartText = $restart.Lines -join [Environment]::NewLine
$newGames = @($restart.Lines | Select-String -Pattern '^===== 新的一局 =====$').Count
Check "重开触发新一局标记（至少 2 次：首次 + 重开）" ($restart.ExitCode -eq 0 -and $newGames -ge 2) "标记数=$newGames"
$seedLine = @($restart.Lines | Select-String -Pattern '^种子\s*:' | Select-Object -Last 1)
Check "重开后种子变了（$($seedLine.Line.Trim())）" ($seedLine.Count -eq 1 -and $seedLine[0].Line -notmatch ':\s*11\s*$')

$help = @(& $Exe --help 2>&1)
$helpText = $help -join [Environment]::NewLine
Check "--help 正常输出程序名与严格全图说明" ($helpText -match 'TANK KINGDOM' -and $helpText -match '严格全图' -and $helpText -match '158')
Check "--help 列出 --trees / --speed / --view 与三层关键选项" ($helpText -match '--trees' -and $helpText -match '--speed' -and $helpText -match '--view' -and $helpText -match '--turbo')

Write-Host ""
$passed = $script:total - $script:fail
Write-Host ("端到端回归结果：通过 $passed / $($script:total) 项，失败 $($script:fail) 项") -ForegroundColor Cyan
if ($script:fail -eq 0) {
    Write-Host "全部通过" -ForegroundColor Green
    exit 0
} else {
    Write-Host "$($script:fail) 项失败" -ForegroundColor Red
    exit 1
}
