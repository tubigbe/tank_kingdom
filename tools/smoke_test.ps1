# ============================================================================
# tools/smoke_test.ps1 —— TANK KINGDOM v4 Stage 2 生理三态拆分端到端回归（Healthy / Weakened / Starving，PowerShell 5.1；R7 物理标定锚点）
# 覆盖：verify 门控（R7 定稿实测 1491 项：三态/精确加权往返饱食门控/动态注意力 B2/无承诺期/R7 标定默认 alpha=3.20·lambda=0.20·wheatYieldPerTile=3 与 R7 新实测指纹）/ 确定性(0.5x,1x,10x,turbo + v4 长程动态 900 tick)
#       / 严格全图与右栏三态配色(BrightYellow[虚弱] / BrightRed[饥饿]) / 三资源手动催单 / 按 0 与 S 停工(v4 真实语义)
#       / 平静基线 240 tick（R7 实测：Idle 每36 tick 降1，sat94） / 反馈闭环 E2E(seed7 900 tick 无输入：tick720 触发→tick741/742 交肉吃肉→回落) / 边界与重开 / --help（R7 alpha=3.20/lambda=0.20/有效α 3.20/2.88/2.56）
#       / 三态 E2E（R7，seed7 宽100x高50 压力世界）：§3/§9 重负载 '123' 到 tick7000，猎人 tick6490 起反复 Weakened（不扣血仍工作，亮黄[虚弱]）而伐木工/矿工保持 Healthy；§10 同一环境重负载到 tick8790，矿工自 tick8420 起 Starving（据点内反复饥饿-补给恢复-再饥饿，扣血最低97/终态98、不可工作，亮红[饥饿]）与虚弱猎人同局共存，#1/#2 伐木工 Healthy
# 运行：.\tools\smoke_test.ps1      或  .\tools\smoke_test.ps1 -Seeds 8
# ============================================================================
[CmdletBinding()]
param(
    [string]$Exe = "",
    [string]$Verify = "",
    [int]$Seeds = 8
)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
if ([string]::IsNullOrWhiteSpace($Exe)) { $Exe = Join-Path $root "build\bin\tank_kingdom.exe" }
if ([string]::IsNullOrWhiteSpace($Verify)) { $Verify = Join-Path $root "build\bin\verify.exe" }
$tmp = Join-Path $root "build\_smoke"
if (!(Test-Path $tmp)) { New-Item -ItemType Directory -Path $tmp -Force | Out-Null }
$script:pass = 0
$script:fail = 0
$script:LF = [string][char]10
$script:outFile = Join-Path $tmp "stdout.txt"
$script:errFile = Join-Path $tmp "stderr.txt"

function Write-Section([string]$Title) { Write-Host ([Environment]::NewLine + "=== $Title ===") -ForegroundColor Cyan }
function Check([bool]$Condition, [string]$Name, [string]$Detail = "") {
    if ($Condition) {
        $script:pass++
        Write-Host "  [PASS] $Name" -ForegroundColor Green
    } else {
        $script:fail++
        $msg = "  [FAIL] $Name"
        if ($Detail -ne "") { $msg += "  << $Detail" }
        Write-Host $msg -ForegroundColor Red
    }
}
function Get-DisplayWidth([string]$Text) {
    $w = 0
    foreach ($ch in $Text.ToCharArray()) {
        $c = [int][char]$ch
        if (($c -ge 0x1100 -and $c -le 0x115F) -or ($c -ge 0x2E80 -and $c -le 0xA4CF) -or
            ($c -ge 0xAC00 -and $c -le 0xD7A3) -or ($c -ge 0xF900 -and $c -le 0xFAFF) -or
            ($c -ge 0xFE30 -and $c -le 0xFE6F) -or ($c -ge 0xFF00 -and $c -le 0xFF60) -or
            ($c -ge 0xFFE0 -and $c -le 0xFFE6)) { $w += 2 } else { $w += 1 }
    }
    return $w
}
function Invoke-GameRaw([string]$ExePath, [string[]]$Arguments) {
    # v4: 用 .NET Process 异步读取 stdout/stderr 管道；PowerShell 5.1 的 Start-Process -RedirectStandardError
    # 在 --trace 每帧写 stderr 时会退化成逐行极慢（实测单次 600 tick trace 54s）。这里仍把捕获结果落到
    # build/_smoke/stdout.txt 与 stderr.txt，保持临时文件排障与 Invoke-GameRaw 接口不变。
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $ExePath
    if ($Arguments -and $Arguments.Count -gt 0) { $psi.Arguments = ($Arguments -join ' ') }
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.StandardOutputEncoding = [System.Text.Encoding]::UTF8
    $psi.StandardErrorEncoding = [System.Text.Encoding]::UTF8
    $p = New-Object System.Diagnostics.Process
    $p.StartInfo = $psi
    [void]$p.Start()
    $outTask = $p.StandardOutput.ReadToEndAsync()
    $errTask = $p.StandardError.ReadToEndAsync()
    $p.WaitForExit()
    $stdout = $outTask.Result
    $stderr = $errTask.Result
    $code = $p.ExitCode
    $p.Dispose()
    if ($null -eq $stdout) { $stdout = "" }
    if ($null -eq $stderr) { $stderr = "" }
    $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
    [System.IO.File]::WriteAllText($script:outFile, $stdout, $utf8NoBom)
    [System.IO.File]::WriteAllText($script:errFile, $stderr, $utf8NoBom)
    $lines = @($stdout -split "\r?\n")
    while ($lines.Count -gt 0 -and $lines[$lines.Count - 1] -eq "") { $lines = $lines[0..($lines.Count - 2)] }
    return [pscustomobject]@{ ExitCode = $code; StdOut = $stdout; StdErr = $stderr; Lines = $lines }
}
function Run-Game([string[]]$Arguments) { return Invoke-GameRaw $Exe $Arguments }
function Get-SummaryInt([string]$Text, [string]$Label) {
    $m = [regex]::Match($Text, "(?m)^\s*" + [regex]::Escape($Label) + "\s*:\s*(-?\d+)")
    if ($m.Success) { return [int]$m.Groups[1].Value }
    return -999999
}
function Get-Fingerprint([string]$Text) {
    $m = [regex]::Match($Text, "状态指纹\s*:\s*([0-9a-f]{16})")
    if ($m.Success) { return $m.Groups[1].Value }
    return ""
}
function Get-SummaryDouble([string]$Text, [string]$Label) {
    $m = [regex]::Match($Text, "(?m)^\s*" + [regex]::Escape($Label) + "\s*:\s*(-?\d+(?:\.\d+)?)")
    if ($m.Success) { return [double]$m.Groups[1].Value }
    return [double]-999999
}
function Get-LastFrame([string]$Text, [int]$Height) {
    $all = @($Text -split "\r?\n")
    $start = -1
    for ($i = 0; $i -lt $all.Count; $i++) { if ($all[$i].StartsWith("+- TANK KINGDOM")) { $start = $i } }
    if ($start -lt 0 -or $start + $Height -gt $all.Count) { return @() }
    return @($all[$start..($start + $Height - 1)])
}
function Get-RightText([string[]]$FrameLines, [int]$ViewW, [int]$ViewH) {
    $leftW = $ViewW * 2 + 2
    $sb = New-Object System.Text.StringBuilder
    for ($i = 1; $i -le $ViewH; $i++) {
        $line = $FrameLines[$i]
        if ($line.Length -ge $leftW) { [void]$sb.AppendLine($line.Substring($leftW)) }
    }
    return $sb.ToString()
}
function Test-FrameShape([string[]]$Frame, [int]$ViewW, [int]$ViewH, [string]$Label) {
    $wantLines = $ViewH + 2
    $wantWidth = $ViewW * 2 + 2 + 56
    Check ($Frame.Count -eq $wantLines) "$Label : 帧高 $wantLines 行（$ViewH 地图+上下框）" "got=$($Frame.Count)"
    $widthOk = $true
    foreach ($line in $Frame) { if ((Get-DisplayWidth $line) -ne $wantWidth) { $widthOk = $false } }
    Check $widthOk "$Label : 全部行显示宽度严格 $wantWidth"
    $leftW = $ViewW * 2 + 2
    $leftOk = $true
    for ($i = 1; $i -le $ViewH; $i++) {
        $l = $Frame[$i]
        if ($l.Length -lt $leftW) { $leftOk = $false; break }
        $left = $l.Substring(0, $leftW)
        if ($left.Length -ne $leftW -or $left[0] -ne '|' -or $left[$leftW - 1] -ne '|') { $leftOk = $false }
    }
    Check $leftOk "$Label : 左栏 $ViewH 行地图每行 $leftW 列且以 | 封边"
}
function Get-ResidentCards([string]$Text) {
    $cards = New-Object System.Collections.Generic.List[object]
    foreach ($m in [regex]::Matches($Text, "(?m)^居民 #(\d+)\s+:\s+(.+)$")) {
        $idx = [int]$m.Groups[1].Value
        $line = $m.Groups[2].Value
        # 三态：Weak 严格等于 虚弱=是（仅 Weakened）；Condition 保存 生理= 后的原文；Starving 由 Condition 派生（仅 Starving）
        $card = [pscustomobject]@{ Index = $idx; Job = ""; X = -1; Y = -1; Attack = -1; State = ""; Carry = ""; Held = ""; Beta = ""; Inside = $false; Satiety = -1; Hp = -1; Weak = $false; Condition = ""; Starving = $false; FieldsOk = $false }
        $jm = [regex]::Match($line, '^(\S+)\s+#\d+\s+')
        if ($jm.Success) { $card.Job = $jm.Groups[1].Value }
        $pos = [regex]::Match($line, '\((\d+),(\d+)\)')
        if ($pos.Success) { $card.X = [int]$pos.Groups[1].Value; $card.Y = [int]$pos.Groups[2].Value }
        $am = [regex]::Match($line, '攻击=(\d+)')
        if ($am.Success) { $card.Attack = [int]$am.Groups[1].Value }
        $sm = [regex]::Match($line, '状态=(\w+)')
        if ($sm.Success) { $card.State = $sm.Groups[1].Value }
        $cm = [regex]::Match($line, '背负=(\w+)')
        if ($cm.Success) { $card.Carry = $cm.Groups[1].Value }
        $hm = [regex]::Match($line, '手持=(.+?) beta=([0-9.]+)')
        if ($hm.Success) { $card.Held = $hm.Groups[1].Value; $card.Beta = $hm.Groups[2].Value }
        if ($line -match '\[据点内-已同步\]') { $card.Inside = $true }
        # 三态新行尾：饱食=nn/100 血量=nn/100 虚弱=(是|否) 生理=(Healthy [健康]|Weakened [虚弱]|Starving [饥饿])
        $v4 = [regex]::Match($line, '饱食=(\d+)/100\s+血量=(\d+)/100\s+虚弱=(是|否)\s+生理=(Healthy \[健康\]|Weakened \[虚弱\]|Starving \[饥饿\])\s*$')
        if ($v4.Success) {
            $card.Satiety = [int]$v4.Groups[1].Value
            $card.Hp = [int]$v4.Groups[2].Value
            $card.Weak = ($v4.Groups[3].Value -eq '是')
            $card.Condition = $v4.Groups[4].Value
            $card.Starving = ($card.Condition -eq 'Starving [饥饿]')
            # 完整匹配后还要求 虚弱=是/否 与 生理 原文互洽：是<=>Weakened，Starving<=>生理=Starving
            $card.FieldsOk = ($card.Weak -eq ($card.Condition -eq 'Weakened [虚弱]')) -and ($card.Starving -eq ($card.Condition -eq 'Starving [饥饿]'))
        }
        $cards.Add($card)
    }
    return $cards.ToArray()
}
function Parse-Trace([string]$ErrText) {
    $rows = New-Object System.Collections.Generic.List[object]
    $rx = [regex]'^# tick=(\d+)\s+hash=([0-9a-f]+)\s+wood=(-?\d+)\s+meat=(-?\d+)\s+iron=(-?\d+)\s+press=(\d+)/(\d+)/(\d+)\s+trees=(\d+)\s+ore=(\d+)\s+residents=(\d+)\s+\|(.*)$'
    foreach ($line in ($ErrText -split "\r?\n")) {
        $m = $rx.Match($line)
        if (-not $m.Success) { continue }
        $parts = $m.Groups[12].Value -split '\|'
        $res = @($null, $null, $null, $null)
        $cond = @($null, $null, $null, $null)
        $meta = $null
        foreach ($p in $parts) {
            $t = $p.Trim()
            if ($t -eq "") { continue }
            $mm = [regex]::Match($t, '^#(\d+)\s+(\w+)\s+(\w+)\s+\((\d+),(\d+)\)\s+(\w+)\s+(\d+)/(\d+)')
            if ($mm.Success) {
                $idx = [int]$mm.Groups[1].Value
                $res[$idx - 1] = [pscustomobject]@{ Job = $mm.Groups[2].Value; State = $mm.Groups[3].Value; X = [int]$mm.Groups[4].Value; Y = [int]$mm.Groups[5].Value; Carry = $mm.Groups[6].Value; CarryN = [int]$mm.Groups[7].Value; CarryCap = [int]$mm.Groups[8].Value }
                continue
            }
            # 三态：meta 行尾在 meatOut 之后追加 starving=上报口径（仅 Starving 上报数）；weak 仍为上报口径（仅 Weakened）
            $mm = [regex]::Match($t, '^manualMeat=(\d+)\s+hungerMeat=(\d+)\s+hungry=(\d+)\s+weak=(\d+)\s+meatIn=(\d+)\s+meatOut=(\d+)\s+starving=(\d+)$')
            if ($mm.Success) {
                $meta = [pscustomobject]@{ ManualMeat = [int]$mm.Groups[1].Value; HungerMeat = [int]$mm.Groups[2].Value; Hungry = [int]$mm.Groups[3].Value; Weak = [int]$mm.Groups[4].Value; MeatIn = [int]$mm.Groups[5].Value; MeatOut = [int]$mm.Groups[6].Value; Starving = [int]$mm.Groups[7].Value }
                continue
            }
            # 三态：每人行尾在 starveCd 之后追加 starving=活体 isStarving；weak 仍为活体 isWeakened
            $mm = [regex]::Match($t, '^#(\d+)\s+sat=(\d+)\s+hp=(\d+)\s+weak=(\d+)\s+eatCd=(\d+)\s+starveCd=(\d+)\s+starving=(\d+)$')
            if ($mm.Success) {
                $idx = [int]$mm.Groups[1].Value
                $cond[$idx - 1] = [pscustomobject]@{ Sat = [int]$mm.Groups[2].Value; Hp = [int]$mm.Groups[3].Value; Weak = [int]$mm.Groups[4].Value; EatCd = [int]$mm.Groups[5].Value; StarveCd = [int]$mm.Groups[6].Value; Starving = [int]$mm.Groups[7].Value }
                continue
            }
        }
        if ($null -eq $meta) { continue }
        $rows.Add([pscustomobject]@{
            Tick = [int]$m.Groups[1].Value; Hash = $m.Groups[2].Value
            Wood = [int]$m.Groups[3].Value; Meat = [int]$m.Groups[4].Value; Iron = [int]$m.Groups[5].Value
            Press = @([int]$m.Groups[6].Value, [int]$m.Groups[7].Value, [int]$m.Groups[8].Value)
            Trees = [int]$m.Groups[9].Value; Ore = [int]$m.Groups[10].Value; Residents = [int]$m.Groups[11].Value
            Res = $res; Sat = $cond
            ManualMeat = $meta.ManualMeat; HungerMeat = $meta.HungerMeat; Hungry = $meta.Hungry; Weak = $meta.Weak
            MeatIn = $meta.MeatIn; MeatOut = $meta.MeatOut
            Starving = $meta.Starving
        })
    }
    return $rows.ToArray()
}
function Test-TraceInvariants([object[]]$Rows, [string]$Label) {
    $ok = ($Rows.Count -gt 0)
    $why = "rows=$($Rows.Count)"
    $prevIn = -1; $prevOut = -1
    # 三态逐行不变量：全局 weak/starving 是据点最近一次上报口径（可滞后于野外活体），逐人 weak/starving 是活体口径。
    $triOk = ($Rows.Count -gt 0)
    $triWhy = "rows=$($Rows.Count)"
    if ($ok) {
        foreach ($r in $Rows) {
            $expCombined = [Math]::Min(100, $r.ManualMeat + $r.HungerMeat)
            if ($r.Press[1] -ne $expCombined) { $ok = $false; $why = "tick=$($r.Tick) combined=$($r.Press[1]) exp=$expCombined"; break }
            if ($r.ManualMeat -lt 0 -or $r.ManualMeat -gt 100 -or $r.HungerMeat -lt 0 -or $r.HungerMeat -gt 100) { $ok = $false; $why = "tick=$($r.Tick) manual=$($r.ManualMeat) hunger=$($r.HungerMeat) 越界"; break }
            if ($r.Meat -ne ($r.MeatIn - $r.MeatOut) -or $r.Meat -lt 0) { $ok = $false; $why = "tick=$($r.Tick) meat=$($r.Meat) in=$($r.MeatIn) out=$($r.MeatOut)"; break }
            if ($r.MeatIn -lt $prevIn -or $r.MeatOut -lt $prevOut) { $ok = $false; $why = "tick=$($r.Tick) 累计交/吃倒退"; break }
            if ($r.Wood -lt 0 -or $r.Iron -lt 0 -or $r.Meat -lt 0) { $ok = $false; $why = "tick=$($r.Tick) 库存为负"; break }
            $prevIn = $r.MeatIn; $prevOut = $r.MeatOut
            if ($triOk) {
                if ($r.Weak -lt 0 -or $r.Weak -gt 4 -or $r.Starving -lt 0 -or $r.Starving -gt 4) { $triOk = $false; $triWhy = "tick=$($r.Tick) 全局 weak=$($r.Weak) starving=$($r.Starving) 越界"; break }
                $liveWeak = 0; $liveStarving = 0
                for ($i = 0; $i -lt 4; $i++) {
                    $c = $r.Sat[$i]
                    if ($null -eq $c) { $triOk = $false; $triWhy = "tick=$($r.Tick) #$($i+1) 缺 sat/hp/weak/eatCd/starveCd/starving 字段"; break }
                    if ($c.Weak -ne 0 -and $c.Weak -ne 1) { $triOk = $false; $triWhy = "tick=$($r.Tick) #$($i+1) weak=$($c.Weak) 非0/1"; break }
                    if ($c.Starving -ne 0 -and $c.Starving -ne 1) { $triOk = $false; $triWhy = "tick=$($r.Tick) #$($i+1) starving=$($c.Starving) 非0/1"; break }
                    if ($c.Weak -eq 1 -and $c.Starving -eq 1) { $triOk = $false; $triWhy = "tick=$($r.Tick) #$($i+1) Weakened 与 Starving 互斥却同时为1"; break }
                    $expWeak = 0; $expStarving = 0
                    if ($c.Sat -eq 0) { if ($i -eq 2) { $expWeak = 1 } else { $expStarving = 1 } }
                    # 猎人(#3)：永不 Starving；satiety==0 <=> Weakened。非猎人(#1/#2/#4)：永不 Weakened；satiety==0 <=> Starving。satiety>0 一律 Healthy（weak=0/starving=0）。
                    if ($c.Weak -ne $expWeak -or $c.Starving -ne $expStarving) { $triOk = $false; $triWhy = "tick=$($r.Tick) #$($i+1) sat=$($c.Sat) weak=$($c.Weak)(exp$expWeak) starving=$($c.Starving)(exp$expStarving)"; break }
                    if ($c.Weak -eq 1) { $liveWeak++ }
                    if ($c.Starving -eq 1) { $liveStarving++ }
                }
                if ($triOk) {
                    # 上报是据点内最近一次快照：weak=1 只可能来自活体 Weakened 猎人，starving=1 只可能来自活体 Starving 非猎人；吃肉恢复/离开据点前均先更新快照。
                    if ($r.Weak -gt $liveWeak) { $triOk = $false; $triWhy = "tick=$($r.Tick) 上报 weak=$($r.Weak) > 活体 Weakened=$liveWeak" }
                    elseif ($r.Starving -gt $liveStarving) { $triOk = $false; $triWhy = "tick=$($r.Tick) 上报 starving=$($r.Starving) > 活体 Starving=$liveStarving" }
                }
            }
        }
    }
    Check $ok "$Label : 全 trace 每 tick combined=min(100,manual+hunger)、肉库存=累计交肉-累计吃肉>=0、累计单调" $why
    Check $triOk "$Label : 三态 trace 不变量：猎人永不 Starving 且 weak=1<=>sat=0；非猎人永不 Weakened 且 starving=1<=>sat=0；互斥；上报 weak/starving 不超过活体人数" $triWhy
}
function Test-V4Ledger([string]$Text, [string]$Label) {
    $wood = Get-SummaryInt $Text '木材'; $targetWood = Get-SummaryInt $Text '目标木材'; $gapWood = Get-SummaryInt $Text '木材缺口'; $woodPressure = Get-SummaryInt $Text '木头压力'
    $meat = Get-SummaryInt $Text '肉类'; $targetMeat = Get-SummaryInt $Text '目标肉类'; $gapMeat = Get-SummaryInt $Text '肉类缺口'; $meatPressure = Get-SummaryInt $Text '肉类压力'
    $manual = Get-SummaryInt $Text '手动肉压'; $hunger = Get-SummaryInt $Text '饥饿肉压'; $reportedHungry = Get-SummaryInt $Text '上报饥饿'; $reportedWeak = Get-SummaryInt $Text '上报虚弱'; $reportedStarving = Get-SummaryInt $Text '上报饥饿态'
    $meatIn = Get-SummaryInt $Text '累计交肉'; $meatOut = Get-SummaryInt $Text '累计吃肉'
    $iron = Get-SummaryInt $Text '铁矿'; $targetIron = Get-SummaryInt $Text '目标铁矿'; $gapIron = Get-SummaryInt $Text '铁矿缺口'; $ironPressure = Get-SummaryInt $Text '铁矿压力'
    $vals = @($wood, $targetWood, $gapWood, $woodPressure, $meat, $targetMeat, $gapMeat, $meatPressure, $manual, $hunger, $reportedHungry, $reportedWeak, $reportedStarving, $meatIn, $meatOut, $iron, $targetIron, $gapIron, $ironPressure)
    $allNum = $true
    foreach ($v in $vals) { if ($v -eq -999999) { $allNum = $false } }
    $nonneg = $allNum
    if ($nonneg) { foreach ($v in $vals) { if ($v -lt 0) { $nonneg = $false } } }
    $gapOk = $false; $consOk = $false; $pressureOk = $false
    $gapW = 0; $gapM = 0; $gapI = 0; $expW = 0; $expI = 0; $expManual = 0; $expCombined = 0
    if ($nonneg) {
        $gapW = [Math]::Max(0, $targetWood - $wood); $gapM = [Math]::Max(0, $targetMeat - $meat); $gapI = [Math]::Max(0, $targetIron - $iron)
        $gapOk = ($gapWood -eq $gapW) -and ($gapMeat -eq $gapM) -and ($gapIron -eq $gapI)
        $consOk = ($meat -eq ($meatIn - $meatOut)) -and ($meatOut -le $meatIn) -and ($meat -ge 0)
        $expW = [Math]::Min(100, [int][Math]::Floor($gapW * 100.0 / 5.0))
        $expI = [Math]::Min(100, [int][Math]::Floor($gapI * 100.0 / 9.0))
        $expManual = [Math]::Min(100, [int][Math]::Floor($gapM * 100.0 / 6.0))
        $expCombined = [Math]::Min(100, $manual + $hunger)
        $pressureOk = ($woodPressure -eq $expW) -and ($ironPressure -eq $expI) -and ($manual -eq $expManual) -and ($meatPressure -eq $expCombined) -and ($manual -le 100) -and ($hunger -le 100)
    }
    Check ($nonneg -and $gapOk -and $consOk) "$Label : v4 账本字段齐全非负、三缺口=target-stock、肉库存=累计交肉-累计吃肉、吃肉<=交肉" "wood=$wood meat=$meat iron=$iron in=$meatIn out=$meatOut gaps=$gapWood/$gapMeat/$gapIron"
    Check $pressureOk "$Label : 木/铁压=floor(缺口*100/批次)，手动肉压=floor(肉缺口*100/6)，combined=min(100,手动+饥饿)" "woodP=$woodPressure(exp$expW) ironP=$ironPressure(exp$expI) manual=$manual(exp$expManual) hunger=$hunger combined=$meatPressure(exp$expCombined)"
    $cards = @(Get-ResidentCards $Text)
    $cardsOk = ($cards.Count -eq 4)
    $cardWhy = "count=$($cards.Count)"
    if ($cardsOk) {
        for ($i = 0; $i -lt 4; $i++) {
            $c = $cards[$i]
            if (-not $c.FieldsOk) { $cardsOk = $false; $cardWhy = "resident #$($c.Index) 缺 v4 字段"; break }
            if ($c.Index -ne ($i + 1)) { $cardsOk = $false; $cardWhy = "序号错位"; break }
            if ($c.Satiety -lt 0 -or $c.Satiety -gt 100 -or $c.Hp -lt 1 -or $c.Hp -gt 100) { $cardsOk = $false; $cardWhy = "resident #$($c.Index) sat=$($c.Satiety) hp=$($c.Hp) 越界"; break }
            # 三态一般不变式（正常整局摘要，活体当前状态）：
            #   猎人(免疫)：永不 Starving；satiety==0 <=> Weakened(虚弱=是/生理=Weakened [虚弱])；satiety>0 则 Healthy。
            #   伐木工/矿工(非免疫)：永不 Weakened(虚弱=否)；satiety==0 <=> Starving(生理=Starving [饥饿])；satiety>0 则 Healthy。
            if ($c.Job -eq '猎人') {
                if ($c.Starving -or $c.Condition -eq 'Starving [饥饿]') { $cardsOk = $false; $cardWhy = "hunter #$($c.Index) 免疫扣血却进入 Starving: $($c.Condition)"; break }
                if ($c.Satiety -eq 0) {
                    if (-not $c.Weak -or $c.Condition -ne 'Weakened [虚弱]') { $cardsOk = $false; $cardWhy = "hunter #$($c.Index) sat=0 应 Weakened/虚弱=是，实为 weak=$($c.Weak) $($c.Condition)"; break }
                } else {
                    if ($c.Weak -or $c.Condition -ne 'Healthy [健康]') { $cardsOk = $false; $cardWhy = "hunter #$($c.Index) sat=$($c.Satiety)>0 应 Healthy/虚弱=否，实为 weak=$($c.Weak) $($c.Condition)"; break }
                }
            } else {
                if ($c.Weak -or $c.Condition -eq 'Weakened [虚弱]') { $cardsOk = $false; $cardWhy = "resident #$($c.Index) 非免疫却进入 Weakened: $($c.Condition)"; break }
                if ($c.Satiety -eq 0) {
                    if (-not $c.Starving -or $c.Condition -ne 'Starving [饥饿]') { $cardsOk = $false; $cardWhy = "resident #$($c.Index) sat=0 应 Starving/生理=Starving [饥饿]，实为 starving=$($c.Starving) $($c.Condition)"; break }
                } else {
                    if ($c.Starving -or $c.Condition -ne 'Healthy [健康]') { $cardsOk = $false; $cardWhy = "resident #$($c.Index) sat=$($c.Satiety)>0 应 Healthy，实为 starving=$($c.Starving) $($c.Condition)"; break }
                }
            }
        }
    }
    Check $cardsOk "$Label : 摘要 4 名居民均带 饱食/血量/虚弱/生理 三态字段且自洽（猎人 sat0<=>虚弱Weakened且永不Starving；非猎人 sat0<=>饥饿Starving且永不Weakened；sat>0 均 Healthy）" $cardWhy
}
function Test-AllHomeIdle([string]$Text, [string]$Label, [int]$ExpectSat = -1) {
    $cards = @(Get-ResidentCards $Text)
    $countOk = ($cards.Count -eq 4)
    $idleInside = $countOk; $attacks = $countOk; $standby = $countOk; $vital = $countOk
    $distinct = @{}
    $satText = ""
    if ($countOk) {
        for ($i = 0; $i -lt 4; $i++) {
            $c = $cards[$i]
            if (-not $c.FieldsOk -or ($c.State -ne 'Idle' -and $c.State -ne 'Rest') -or (-not $c.Inside) -or $c.X -lt 20 -or $c.X -gt 29 -or $c.Y -lt 20 -or $c.Y -gt 29) { $idleInside = $false }
            $key = "$($c.X),$($c.Y)"
            if ($distinct.ContainsKey($key)) { $distinct[$key]++ } else { $distinct[$key] = 1 }
            $expAtk = 0; if ($i -eq 2) { $expAtk = 15 }
            if ($c.Attack -ne $expAtk) { $attacks = $false }
            if (-not $c.Held.StartsWith('Standby') -or $c.Beta -ne '1.000' -or $c.Carry -ne 'None') { $standby = $false }
            if ($c.Weak -or $c.Starving -or $c.Condition -ne 'Healthy [健康]' -or $c.Hp -ne 100 -or $c.Satiety -lt 0 -or $c.Satiety -gt 100) { $vital = $false }
            if ($ExpectSat -ge 0 -and $c.Satiety -ne $ExpectSat) { $vital = $false }
            if ($i -gt 0) { $satText += "/" }
            $satText += [string]$c.Satiety
        }
    }
    $unique = $countOk -and ($distinct.Count -eq 4)
    Check ($countOk -and $idleInside) "$Label : 4 名实体全部状态=Idle、[据点内-已同步]、坐标在 10x10 据点内" "cards=$($cards.Count)"
    Check ($unique -and $attacks) "$Label : 4 名实体占 4 个不同格子；仅猎人攻击力15，伐木工/矿工攻击力0" "distinct=$($distinct.Count)"
    Check $standby "$Label : 全员手持 Standby [待命] beta=1.000、无背负"
    if ($ExpectSat -ge 0) { Check $vital "$Label : 全员血量=100/100、虚弱=否、生理=Healthy [健康]、饱食均为 $ExpectSat/100" "sat=$satText" }
    else { Check $vital "$Label : 全员血量=100/100、虚弱=否、生理=Healthy [健康]、饱食在 0..100" "sat=$satText" }
}
function Get-TracePressure([string]$ErrText, [int]$Component) {
    $seq = New-Object System.Collections.Generic.List[int]
    $last = -1
    foreach ($m in [regex]::Matches($ErrText, "press=(\d+)/(\d+)/(\d+)")) {
        $v = [int]$m.Groups[$Component + 1].Value
        if ($v -ne $last) { $seq.Add($v); $last = $v }
    }
    return $seq.ToArray()
}
function Get-TraceTicks([string]$ErrText) {
    $m = [regex]::Matches($ErrText, "(?m)^# tick=")
    return $m.Count
}
# ---- 三态渲染（--color）解析辅助：保留原始 ANSI 帧，同时能按可见列取当前前景色 ----
function Get-PlainAnsi([string]$Text) {
    if ($null -eq $Text) { return "" }
    $esc = [string][char]27
    return [regex]::Replace($Text, $esc + '\[[0-9;?]*[A-Za-z]', '')
}
function Get-LastAnsiFrame([string]$Text, [int]$Height) {
    $all = @($Text -split "\r?\n")
    $start = -1
    for ($i = 0; $i -lt $all.Count; $i++) { if ((Get-PlainAnsi $all[$i]).StartsWith("+- TANK KINGDOM")) { $start = $i } }
    if ($start -lt 0 -or $start + $Height -gt $all.Count) { return @() }
    return @($all[$start..($start + $Height - 1)])
}
function Get-AnsiColorAt([string]$RawLine, [int]$VisibleCol) {
    # 返回 VisibleCol（显示列，从 0 计）处字符当前的 SGR 前景色码字符串，如 "93"/"91"/"97"/"90"；无显式色返回 ""。
    # 左栏地图全 ASCII（1 字符=1 列），右栏中文按双宽计；ANSI CSI 序列不占可见列。
    $cur = ""
    $col = 0
    $esc = [string][char]27
    $rx = [regex]($esc + '\[([0-9;?]*)([A-Za-z])|([\s\S])')
    foreach ($m in $rx.Matches($RawLine)) {
        if ($m.Groups[2].Success) {
            if ($m.Groups[2].Value -eq 'm') {
                $p = $m.Groups[1].Value
                if ($p -eq '' -or $p -eq '0' -or $p -eq '39') { $cur = "" } else { $cur = $p }
            }
            continue
        }
        $ch = $m.Groups[3].Value
        $c = [int][char]$ch
        $w = 1
        if (($c -ge 0x1100 -and $c -le 0x115F) -or ($c -ge 0x2E80 -and $c -le 0xA4CF) -or
            ($c -ge 0xAC00 -and $c -le 0xD7A3) -or ($c -ge 0xF900 -and $c -le 0xFAFF) -or
            ($c -ge 0xFE30 -and $c -le 0xFE6F) -or ($c -ge 0xFF00 -and $c -le 0xFF60) -or
            ($c -ge 0xFFE0 -and $c -le 0xFFE6)) { $w = 2 }
        if ($col -le $VisibleCol -and $VisibleCol -lt ($col + $w)) { return $cur }
        $col += $w
        if ($col -gt $VisibleCol) { break }
    }
    return ""
}

Write-Host "TANK KINGDOM v5 Step 2 端到端回归（v4 三态回归 + 三层压缩 + 1x1 住房 + 无家可归 + 400 人胜利）" -ForegroundColor Cyan
Write-Host ("游戏: " + $Exe + [Environment]::NewLine + "自检: " + $Verify + [Environment]::NewLine + "临时: " + $tmp) -ForegroundColor DarkGray

# ===========================================================================
Write-Section "1. 模块层自检（verify.exe v5 三态 + Step2 住房/无家可归/奖励/胜利门控）"
# ===========================================================================
$vr = Invoke-GameRaw $Verify @()
$vTotal = -999; $vFail = -999
$vm = [regex]::Match($vr.StdOut, "检查项\s*(\d+)\s*个，失败\s*(\d+)\s*个")
if ($vm.Success) { $vTotal = [int]$vm.Groups[1].Value; $vFail = [int]$vm.Groups[2].Value }
Check ($vr.ExitCode -eq 0) "verify.exe 退出码 0" "exit=$($vr.ExitCode)"
Check ($vr.StdOut -match "全部通过") "verify.exe 输出 全部通过"
Check ($vTotal -ge 1450) "verify.exe 断言项数 >= 1450（含新增外生增口/锁职/动态转职全量门控）" "total=$vTotal"
Check ($vFail -eq 0) "verify.exe 失败 0 项" "fail=$vFail"
Check ($vr.StdOut -notmatch "(?m)^\s*FAIL\b") "verify.exe 输出没有 FAIL 行"
$v4Keywords = @("v4 Stage 2", "三态", "Weakened", "Starving", "饥饿肉压", "虚弱", "饱食", "吃生肉", "闭环", "指纹", "无按键自发闭环", "全字段指纹", "上报", "上报饥饿态", "叠加", "饥饿阈值边界80/81", "BrightRed(91)", "BrightYellow(93)", "猎人特质", "动态注意力 B2", "精确加权往返饱食门控", "饱食不足以完成往返", "healFloor=0.25", "无承诺期", "5c8a9fb0de61b5c9","R7 标定 DecisionConfig.alpha 精确为 3.20","R7 标定 DecisionConfig.alphaGroupSuppression 精确为 0.20","R7 标定 wheatYieldPerTile 默认 3","46fcddf8966d56d6","2380a11a13e97d19","f82bb374bce5b4e3","95664d5a6c25d0da","GATE:v5ThreeGroupCompressionPass","GATE:v5NewbornCivilianPass","GATE:v5EquipCostAndDismissPass","GATE:v5EqualMortalityCleanupPass","GATE:v5No48CapPass","GATE:v5HouseBuildAndStackPass","GATE:v5HomelessOrderAndCurePass","GATE:v5NewRewardAndBottlenecksPass","GATE:v5VictoryAndDeterminismPass","GATE:v5HouseRenderGlyphsPass")
$vMiss = @($v4Keywords | Where-Object { $vr.StdOut.IndexOf($_) -lt 0 })
Check ($vMiss.Count -eq 0 -and $vr.StdOut -match "TANK KINGDOM 自检 v4 Stage 2") "verify.exe 输出覆盖 v4 三态/农业与 v5 Step1/Step2 三层压缩、住房、无家可归、奖励与 400 人胜利关键断言" ($vMiss -join " , ")
Write-Host "  [VERIFY-METRICS] title=TANK KINGDOM 自检 v4 Stage 2 total=$vTotal fail=$vFail exit=$($vr.ExitCode) v4Keywords=$($v4Keywords.Count - $vMiss.Count)/$($v4Keywords.Count)" -ForegroundColor Yellow

# ===========================================================================
Write-Section "2. 确定性：0.5x / 1x / 10x / --turbo 同 tick 序列指纹逐位一致；v4 长程动态闭环可复现"
# ===========================================================================
$demo = "1" + ("." * 14) + "2" + ("." * 15)   # 30 tick：tick1 催木，tick16 催肉
$r1 = Run-Game @("--seed","4242","--script",$demo,"--frames","30","--speed","1","--turbo","--plain","--view","10x6")
$r2 = Run-Game @("--seed","4242","--script",$demo,"--frames","30","--speed","1","--plain","--view","10x6")
$r3 = Run-Game @("--seed","4242","--script",$demo,"--frames","30","--speed","0.5","--plain","--view","10x6")
$r4 = Run-Game @("--seed","4242","--script",$demo,"--frames","30","--speed","0.5","--turbo","--plain","--view","10x6")
$r5 = Run-Game @("--seed","4242","--script",$demo,"--frames","3","--speed","10","--turbo","--plain","--view","10x6")
$r6 = Run-Game @("--seed","4242","--script",$demo,"--frames","30","--speed","1","--turbo","--plain")  # 严格模式降级输出也不改世界
$fp1 = Get-Fingerprint $r1.StdOut; $fp2 = Get-Fingerprint $r2.StdOut; $fp3 = Get-Fingerprint $r3.StdOut
$fp4 = Get-Fingerprint $r4.StdOut; $fp5 = Get-Fingerprint $r5.StdOut; $fp6 = Get-Fingerprint $r6.StdOut
Check ($r1.ExitCode -eq 0 -and $r2.ExitCode -eq 0 -and $r3.ExitCode -eq 0 -and $r4.ExitCode -eq 0 -and $r5.ExitCode -eq 0 -and $r6.ExitCode -eq 0) "六种运行方式退出码均为 0"
Check ($fp1 -match '^[0-9a-f]{16}$') "指纹格式为 16 位小写十六进制" "fp=$fp1"
Check ($fp1 -ne "" -and $fp1 -eq $fp2 -and $fp1 -eq $fp3 -and $fp1 -eq $fp4 -and $fp1 -eq $fp5 -and $fp1 -eq $fp6) "v4 短动态 0.5x(sleep)/1x(sleep)/0.5x(turbo)/1x(turbo)/10x(turbo)/默认严格降级 指纹逐位一致" "$fp1 $fp2 $fp3 $fp4 $fp5 $fp6"
Check ((Get-SummaryInt $r3.StdOut "经过 tick") -eq 30 -and (Get-SummaryInt $r5.StdOut "经过 tick") -eq 30) "0.5x 30帧 / 10x 3帧都恰好推进 30 tick"
$f10 = Get-LastFrame $r1.StdOut 8; $f05 = Get-LastFrame $r3.StdOut 8; $f10x = Get-LastFrame $r5.StdOut 8
Check (((($f10 -join $script:LF) -match "倍速 1x") -and (($f05 -join $script:LF) -match "倍速 0\.5x") -and (($f10x -join $script:LF) -match "倍速 10x"))) "右栏倍速分别显示 1x / 0.5x / 10x"
$time05 = Measure-Command { $script:timing05 = Run-Game @("--seed","4242","--script",$demo,"--frames","20","--speed","0.5","--plain","--view","10x6") }
Check ($time05.TotalMilliseconds -ge 1200) "0.5x 非 turbo 真实帧间睡眠翻倍（20帧耗时明显 >1.2s）" "ms=$([int]$time05.TotalMilliseconds)"
$down = "[" + ("." * 29)
$rd = Run-Game @("--seed","4242","--script",$down,"--frames","30","--speed","1","--turbo","--plain","--view","10x6")
Check ($rd.ExitCode -eq 0 -and (((Get-LastFrame $rd.StdOut 8) -join $script:LF) -match "倍速 0\.5x")) "[ 从默认 1x 降到 0.5x，右栏显示 倍速 0.5x"
$r06 = Run-Game @("--seed","1","--speed","0.6","--script",".","--frames","1","--turbo","--plain","--view","10x6")
$r999 = Run-Game @("--seed","1","--speed","999","--script",".","--frames","1","--turbo","--plain","--view","10x6")
Check ($r06.ExitCode -eq 0 -and (((Get-LastFrame $r06.StdOut 8) -join $script:LF) -match "倍速 0\.5x")) "--speed 0.6 取最近档 0.5x"
Check ($r999.ExitCode -eq 0 -and (((Get-LastFrame $r999.StdOut 8) -join $script:LF) -match "倍速 500x")) "--speed 999 夹到最高档 500x"
$rs = Run-Game @("--seed","999","--script",$demo,"--frames","30","--speed","1","--turbo","--plain","--view","10x6")
Check ($rs.ExitCode -eq 0 -and (Get-Fingerprint $rs.StdOut) -ne "" -and (Get-Fingerprint $rs.StdOut) -ne $fp1) "换种子 4242->999 -> 指纹不同"
$other = "1" + ("." * 14) + "3" + ("." * 15)
$ro = Run-Game @("--seed","4242","--script",$other,"--frames","30","--speed","1","--turbo","--plain","--view","10x6")
Check ($ro.ExitCode -eq 0 -and (Get-Fingerprint $ro.StdOut) -ne "" -and (Get-Fingerprint $ro.StdOut) -ne $fp1) "同一 tick 输入由催肉改成催铁 -> 指纹不同"

# v4 三态长程动态确定性：seed7 无输入 900 tick（R7 实测：tick720 饥饿上报触发、交肉/吃肉 4/4；全员 Healthy；新指纹 41ef803d74a318da）
$noInput900 = "." * 900
$long05 = Run-Game @("--seed","7","--script",$noInput900,"--frames","900","--speed","0.5","--turbo","--plain","--view","10x6")
$long1 = Run-Game @("--seed","7","--script",$noInput900,"--frames","900","--speed","1","--turbo","--plain","--view","10x6")
$long10 = Run-Game @("--seed","7","--script",$noInput900,"--frames","90","--speed","10","--turbo","--plain","--view","10x6")
$long10sleep = Run-Game @("--seed","7","--script",$noInput900,"--frames","90","--speed","10","--plain","--view","10x6")
$lf05 = Get-Fingerprint $long05.StdOut; $lf1 = Get-Fingerprint $long1.StdOut; $lf10 = Get-Fingerprint $long10.StdOut; $lf10s = Get-Fingerprint $long10sleep.StdOut
$longExpected = "20b3fe8b9b1e0a1b"
Check ($long05.ExitCode -eq 0 -and $long1.ExitCode -eq 0 -and $long10.ExitCode -eq 0 -and $long10sleep.ExitCode -eq 0) "v4 长程动态 900 tick 四种运行退出码均为 0"
Check ($lf05 -eq $longExpected -and $lf1 -eq $longExpected -and $lf10 -eq $longExpected -and $lf10s -eq $longExpected) "v4 长程动态 seed7 900 tick 无输入：0.5x(turbo,900帧)/1x(turbo,900帧)/10x(turbo,90帧)/10x(带 sleep,90帧) 指纹均为 $longExpected" "$lf05 $lf1 $lf10 $lf10s"
Check ((Get-SummaryInt $long05.StdOut "经过 tick") -eq 900 -and (Get-SummaryInt $long1.StdOut "经过 tick") -eq 900 -and (Get-SummaryInt $long10.StdOut "经过 tick") -eq 900 -and (Get-SummaryInt $long10sleep.StdOut "经过 tick") -eq 900) "长程动态四种倍速/帧数换算都恰好推进 900 tick"
Check ((Get-SummaryInt $long1.StdOut "累计交肉") -eq 4 -and (Get-SummaryInt $long1.StdOut "累计吃肉") -eq 4 -and (Get-SummaryInt $long1.StdOut "上报饥饿") -eq 3 -and (Get-SummaryInt $long1.StdOut "饥饿肉压") -eq 100 -and (Get-SummaryInt $long1.StdOut "手动肉压") -eq 0) "长程动态 900 tick 终态为自治闭环状态（交/吃4、饥饿肉压100、手动0、上报饥饿3）"

# ===========================================================================
Write-Section "3. 严格全图 158x52、右栏 v4 观测台与三态标记（Healthy 无标记 / Weakened 亮黄[虚弱] / Starving 亮红[饥饿]）、降级与 --view"
# ===========================================================================
$strict = Run-Game @("--seed","7","--script","q","--frames","3","--turbo","--plain")
Check ($strict.ExitCode -eq 0) "严格模式重定向终端过小：退出码 0"
$strictFrameText = ($strict.StdOut -split "===== 这一局 =====")[0]
$hb = @($strictFrameText -split "\r?\n" | Where-Object { $_.Trim() -ne "" -and $_ -notmatch "^===== 新的一局 =====$" })
$hintOk = ($hb.Count -eq 7); foreach ($l in $hb) { if ((Get-DisplayWidth $l) -ne 64) { $hintOk = $false } }
Check $hintOk "严格模式降级提示块恰好 7 行 x 64 列等宽" "lines=$($hb.Count)"
Check ($strictFrameText -match "158" -and $strictFrameText -match "52" -and $strictFrameText -match "当前终端" -and $strictFrameText -match "请拉大窗口或调小终端字号" -and $strictFrameText -match "--view") "降级提示含当前宽高/所需最小 158x52/拉大窗口/--view"
Check ($strictFrameText -notmatch "\[王国库存\]" -and $strictFrameText -notmatch "##") "降级时不偷偷输出被裁切的地图/面板"

# 完整帧：tick1 初始（待命）
$full = Run-Game @("--seed","7","--script",".","--frames","1","--speed","1","--turbo","--plain","--view","50x50")
$ff = Get-LastFrame $full.StdOut 52
Check ($full.ExitCode -eq 0 -and $ff.Count -eq 52) "--view 50x50：退出码0，完整帧 52 行"
Test-FrameShape $ff 50 50 "完整帧"
$rtFull = Get-RightText $ff 50 50
$leftFull = ($ff[1..50] | ForEach-Object { $_.Substring(0, 102) }) -join $script:LF
Check ($leftFull -match "##" -and $leftFull -match "~~" -and $leftFull -match "\*\*") "左栏画出山体 ## / 河流 ~~ / 矿脉 **"
Check ($leftFull -match "B" -and $leftFull -match "T" -and $leftFull -match "C" -and $leftFull -match "S" -and $leftFull -match "k") "左栏画出据点 B 与四物种 T/C/S/k"
$needlesBase = @("TANK KINGDOM", "王国观测台", "Tick 1", "倍速 1x", "运行中", "种子 7", "指纹", "[王国库存]", "木材 库存 0 | 目标 0 | 缺口 0", "木压力 [", "肉类 库存 0 | 目标 0 | 缺口 0", "肉压力 [", "铁矿 库存 0 | 目标 0 | 缺口 0", "铁压力 [", "据点 中心(25,25) | 范围 10x10 | 等级 1", "[世界生态] 自然数/自然上限 | 铁矿脉", "Tree(T) 12/12", "Cow(C) 5/5", "Sheep(S) 6/6", "Chicken(k) 7/7", "铁矿脉 6 格 | 总储量 180 | 每次 3 铁矿", "[第一层 王国 -> 群体]", "[第二层 群体 -> 个体]", "[第三层 个体层] 4 名王国实体", "#1 伐木工 o Idle", "#2 工匠 o Idle", "#3 猎人 o Idle", "#4 矿工 o Idle", "Standby [待命] beta=1.000", "[事件消息]", "[按键提示]", "主观测 #1:")
$miss = @($needlesBase | Where-Object { $rtFull.IndexOf($_) -lt 0 })
Check ($miss.Count -eq 0) "待命帧右栏 v3 既有信息齐全（三资源/10x10/生态/矿脉/三命令/4实体/消息/提示）" ($miss -join " , ")
$needlesV4Base = @("肉类: 压力 0 (手0+饿0) | 缺口 0/6", "压力=clamp(缺口*100/批次,0,100) | 交货才降压", "手持 Standby [待命] beta=1.000 饱100 血100")
$missV4 = @($needlesV4Base | Where-Object { $rtFull.IndexOf($_) -lt 0 })
Check ($missV4.Count -eq 0) "待命帧右栏 v4 新格式：肉类两路压力行、公式行、居民第二行 手持/饱/血" ($missV4 -join " , ")
$rightRows = @(); for ($i=1; $i -le 50; $i++) { $rightRows += $ff[$i].Substring(102) }
$nonEmptyRight = @($rightRows | Where-Object { $_.Trim() -ne "|" -and $_.Trim() -ne "" })
Check ($nonEmptyRight.Count -eq 50 -and $rightRows[49] -match "Q 退出") "右栏 50 行内容全部输出，最后一行含 Q 退出（无裁切）"
$badChars = @("→","←","β","×","·","（","）","±","≤","≥")
$badPresent = @($badChars | Where-Object { $rtFull.IndexOf($_) -ge 0 })
Check ($badPresent.Count -eq 0) "右栏对齐区无 Unicode 歧义宽度字符（箭头/beta/乘号/中点/全角括号）" ($badPresent -join " ")

# 活动帧 tick10：三资源全催，出现 Harvest/Hunt/Mine、Work、四项分解、Top3；右栏肉行含两路叠加 (手100+饿0)
$act = Run-Game @("--seed","7","--speed","10","--script",("123" + ("." * 10)),"--frames","1","--turbo","--plain","--view","50x50")
$af = Get-LastFrame $act.StdOut 52
$art = Get-RightText $af 50 50
Check ($act.ExitCode -eq 0 -and $af.Count -eq 52) "活动帧（10 tick）输出完整 52 行"
$needlesActive = @("木材 库存 0 | 目标 5 | 缺口 5", "肉类 库存 0 | 目标 6 | 缺口 6", "铁矿 库存 0 | 目标 9 | 缺口 9", "木材: 压力 100 | 缺口 5/5", "肉类: 压力 100 (手100+饿0) | 缺口 6/6", "铁矿: 压力 100 | 缺口 9/9", "Harvest [伐木] beta=1.000", "Hunt [狩猎] beta=1.000", "Mine [采矿] beta=1.000", "背负 木0/1", "背负 肉0/6", "背负 铁0/3", "手持 Harvest [伐木] beta=1.000 饱100 血100", "手持 Hunt [狩猎] beta=1.000 饱100 血100", "手持 Mine [采矿] beta=1.000 饱100 血100", "[据点内-已同步]", "[野外-沿用旧令]", "主观测 #1:", "理由:", "四项 自身", "群体", "环境", "代价", "总分", "Top3 #1", "Top3 #2", "Top3 #3")
$missA = @($needlesActive | Where-Object { $art.IndexOf($_) -lt 0 })
Check ($missA.Count -eq 0) "活动帧右栏含三资源目标缺口/三职业激活命令/Work/四项分解/Top3，肉类行=(手100+饿0)、居民第二行饱/血" ($missA -join " , ")
Check ($act.StdOut -match "手动肉压 : 100" -and $act.StdOut -match "饥饿肉压 : 0" -and $act.StdOut -match "肉类压力 : 100") "活动帧摘要：手动肉压100/饥饿肉压0/合计100（纯手动催肉）"
Check ($act.StdOut -notmatch "\[虚弱\]") "活动帧 tick10 尚无虚弱标记"

# v4 无输入 tick720（R7：据点内 Idle 每 36 tick 降 1 点饱食）：右栏肉类两路压力显示 (手0+饿100)，居民饥饿饱食降到80且健康100
$t720 = Run-Game @("--seed","7","--script",$noInput900,"--frames","72","--speed","10","--turbo","--plain","--view","50x50")
$f720 = Get-LastFrame $t720.StdOut 52
Check ($t720.ExitCode -eq 0 -and $f720.Count -eq 52) "无输入 tick720 完整帧：退出码0，52 行"
Test-FrameShape $f720 50 50 "无输入tick720帧"
$rt720 = Get-RightText $f720 50 50
$n720 = @("Tick 720 | 倍速 10x | 运行中", "肉压力 [##########] 100", "肉类: 压力 100 (手0+饿100) | 缺口 0/6", "压力=clamp(缺口*100/批次,0,100) | 交货才降压", "手持 Standby [待命] beta=1.000 饱80 血100")
$m720 = @($n720 | Where-Object { $rt720.IndexOf($_) -lt 0 })
Check ($m720.Count -eq 0) "tick720 右栏：肉类 压力100 (手0+饿100)、缺口0/6；四居民第二行 饱80 血100" ($m720 -join " , ")
Check (([regex]::Matches($rt720, "手持 Standby \[待命\] beta=1\.000 饱80 血100")).Count -eq 4) "tick720 四名居民第二行均为 手持 Standby beta=1.000 饱80 血100"
Check ($rt720 -notmatch "\[虚弱\]") "tick720 四名居民尚未虚弱（无 [虚弱] 标记）"

# R7 三态重负载帧：默认 50x50 的 seed7 在 R7 alpha=3.20/lambda=0.20 下即使 '123' 持续 18000 tick 仍全员 Healthy；改用同一 seed7、宽100x高50 的地图（据点中心(50,25)，视口显示地图 x25..74/y0..49），每 tick 重复 '123' 持续三路手动压力到 tick7000（脚本长度7000：'123'*2333+'.'）。猎人 #3 自 tick6490 采样首次 sat0 进入 Weakened（亮黄 [虚弱]、不扣血，tick7000 在据点外 Work(46,9) 空手狩猎）；两名伐木工与矿工虽饱食降到低位（4/4/11）仍 Healthy 未 Starving。
# 实测（tick7000）：指纹 43dc3d5791f135f3；上报饥饿4/上报虚弱1/上报饥饿态0；交肉292/吃肉292/库存0；右栏仅 #3 第二行出现 1 处 [虚弱]、0 处 [饥饿]（--color 分色见 §9）。
$weakScript = ("123" * 2333) + "."
$weakRun = Run-Game @("--seed","7","--width","100","--height","50","--script",$weakScript,"--frames","700","--speed","10","--turbo","--plain","--view","50x50")
$wf = Get-LastFrame $weakRun.StdOut 52
Check ($weakRun.ExitCode -eq 0 -and $wf.Count -eq 52) "重负载三路催单 tick7000（100x50）门控帧：退出码0，52 行"
Test-FrameShape $wf 50 50 "tick7000门控帧"
$rtWeak = Get-RightText $wf 50 50
$nWeak = @("Tick 7000 | 倍速 10x | 运行中", "肉类: 压力 100 (手100+饿100) | 缺口 13998/6", "#1 伐木工 @ Work (54,19) 背负 木0/1 [野外-沿用旧令]", "#2 工匠 o Idle (51,25) 背负 -0/1 [据点内-已同步]", "#3 猎人 @ Work (27,20) 背负 肉0/6 [野外-沿用旧令]", "#4 矿工 @ Work (44,29) 背负 铁0/3 [野外-沿用旧令]", "    手持 Harvest [伐木] beta=1.000 饱8 血100", "    手持 Standby [待命] beta=1.000 饱81 血100", "    手持 Hunt [狩猎] beta=1.000 饱0 血100 [虚弱]", "    手持 Mine [采矿] beta=1.000 饱20 血100")
$mWeak = @($nWeak | Where-Object { $rtWeak.IndexOf($_) -lt 0 })
Check ($mWeak.Count -eq 0) "tick7000 100x50 重负载实测帧：右栏两路肉压完整；#1 伐木工 Work 饱8、#2 工匠 Idle 饱81、#3 猎人 Work 饱0 [虚弱]、#4 矿工 Work 饱20" ($mWeak -join " , ")
Check (([regex]::Matches($rtWeak, "\[虚弱\]")).Count -eq 1 -and ([regex]::Matches($rtWeak, "\[饥饿\]")).Count -eq 0 -and $rtWeak -match "手持 Hunt \[狩猎\] beta=1\.000 饱0 血100 \[虚弱\]") "tick7000 重负载 '123'：右栏恰 1 处 [虚弱]（仅 #3 猎人 Weakened，不扣血、仍在 Work），0 处 [饥饿]"
Check ($weakRun.StdOut -match "居民 #1 .*伐木工 #1 .*状态=Work .*饱食=8/100 血量=100/100 虚弱=否 生理=Healthy \[健康\]" -and $weakRun.StdOut -match "居民 #2 .*工匠 #2 .*状态=Idle 背负=None 0/1 .*饱食=81/100 血量=100/100 虚弱=否 生理=Healthy \[健康\]" -and $weakRun.StdOut -match "居民 #3 .*猎人 #3 .*状态=Work 背负=None 0/6 .*饱食=0/100 血量=100/100 虚弱=是 生理=Weakened \[虚弱\]" -and $weakRun.StdOut -match "居民 #4 .*矿工 #4 .*状态=Work 背负=None 0/3 .*饱食=20/100 血量=100/100 虚弱=否 生理=Healthy \[健康\]") "tick7000 摘要三态：#1 伐木工/#2 工匠/#4 矿工均 Healthy 血量100；猎人 #3 sat0 hp100 虚弱=是 生理=Weakened [虚弱]"
Check ((Get-Fingerprint $weakRun.StdOut) -eq "a551011ed76c7319" -and (Get-SummaryInt $weakRun.StdOut "累计交肉") -eq 252 -and (Get-SummaryInt $weakRun.StdOut "累计吃肉") -eq 252 -and (Get-SummaryInt $weakRun.StdOut "肉类") -eq 0) "tick7000 重负载三态指纹=a551011ed76c7319；交肉252-吃肉252=库存0" (Get-Fingerprint $weakRun.StdOut)
Check ($weakRun.StdOut -notmatch "Traceback|Assertion failed|terminate called") "tick7000 重负载长程动态未崩溃/无异常终止文本"

# --view 40x15 与 --view 4x3
$small = Run-Game @("--seed","7","--script",".","--frames","1","--turbo","--plain","--view","40x15")
$sf = Get-LastFrame $small.StdOut 17
Check ($small.ExitCode -eq 0 -and $sf.Count -eq 17) "--view 40x15：显式小视口 17 行"
Test-FrameShape $sf 40 15 "--view 40x15"
$tiny = Run-Game @("--seed","7","--script",".","--frames","1","--turbo","--plain","--view","4x3")
$tf = Get-LastFrame $tiny.StdOut 8
Check ($tiny.ExitCode -eq 0 -and $tf.Count -eq 8) "--view 4x3 夹取到 10x6：8 行"
Test-FrameShape $tf 10 6 "--view 4x3->10x6"

# ===========================================================================
Write-Section "4. 端到端 v4 手动催单：木/肉/铁/三资源协作（真实饥饿自治叠加、吃生肉与三态事件文案）"
# ===========================================================================
# ---- 4.1 手动催木 1010 tick（R7 实测：只按1催木仍触发自治饥饿催肉与猎人 2x 吃生肉；tick1010 全员已归巢 Idle、交肉16=吃肉16、库存肉0、猎人三次外出均已归巢） ----
$woodScript = "1" + ("." * 1009)
$wood = Run-Game @("--seed","7","--frames","101","--speed","10","--turbo","--plain","--view","50x50","--trace","1","--script",$woodScript)
$wOut = $wood.StdOut
Check ($wood.ExitCode -eq 0) "伐木 E2E 1010 tick：退出码 0"
Test-V4Ledger $wOut "伐木1010"
Check ((Get-SummaryInt $wOut "木材") -eq 5 -and (Get-SummaryInt $wOut "目标木材") -eq 5 -and (Get-SummaryInt $wOut "木材缺口") -eq 0 -and (Get-SummaryInt $wOut "木头压力") -eq 0 -and (Get-SummaryInt $wOut "剩余树") -eq 12) "手动催木：单伐木工木材5=目标5，缺口0，木压力0，累计交木5；剩余树随自然刷新回到12（交付降压完整）"
Check ((Get-SummaryInt $wOut "手动注入") -eq 1 -and (Get-SummaryInt $wOut "目标肉类") -eq 0 -and (Get-SummaryInt $wOut "手动肉压") -eq 0 -and (Get-SummaryInt $wOut "铁矿") -eq 0 -and (Get-SummaryInt $wOut "目标铁矿") -eq 0 -and (Get-SummaryInt $wOut "铁矿压力") -eq 0) "只按1催木：手动注入1次、手动肉类目标0/手动肉压0、铁矿库存/目标/压力0"
Check ((Get-SummaryInt $wOut "肉类") -eq 0 -and (Get-SummaryInt $wOut "饥饿肉压") -eq 0 -and (Get-SummaryInt $wOut "肉类压力") -eq 0 -and (Get-SummaryInt $wOut "累计交肉") -eq 14 -and (Get-SummaryInt $wOut "累计吃肉") -eq 14 -and (Get-SummaryInt $wOut "上报饥饿") -eq 0) "v4 只催木仍会自治催肉：只按1催木仍由自治饥饿催肉驱动猎人狩猎，上交14=吃14（库存0），终态饥饿肉压0=合计0（手动0），上报饥饿0"
$wRows = @(Parse-Trace $wood.StdErr)
Check ($wRows.Count -eq 101) "伐木 --trace 1 在倍速10下每帧末输出一行（101 帧 -> 101 行）" "rows=$($wRows.Count)"
Test-TraceInvariants $wRows "伐木1010"
$wPress = Get-TracePressure $wood.StdErr 0
$wExpect = @(100,80,60,40,20,0)
$wHasAll = $true; foreach ($p in $wExpect) { if ($wPress -notcontains $p) { $wHasAll = $false } }
Check $wHasAll "伐木 trace 木压力按缺口比例逐档下降 100->80->60->40->20->0" ($wPress -join ",")
$wMeatSeq = @($wRows | ForEach-Object { $_.Press[1] } | Select-Object -Unique)
Check (($wMeatSeq -contains 0) -and (@($wMeatSeq | Where-Object { $_ -gt 0 }).Count -gt 0) -and ($wRows[-1].Press[1] -eq 0) -and ($wRows[-1].HungerMeat -eq 0) -and ($wRows[-1].ManualMeat -eq 0) -and (@($wRows | Where-Object { $_.ManualMeat -ne 0 }).Count -eq 0)) "伐木 trace 肉压：饥饿肉压自主起落且 manual 全窗口恒0，末行回到0" "$($wMeatSeq -join ',')"
$wCards = @(Get-ResidentCards $wOut)
$wPosOk = $false
if ($wCards.Count -eq 4) {
    $wPosOk = ($wCards[0].State -eq 'Idle' -and $wCards[0].Inside -and $wCards[1].State -eq 'Idle' -and $wCards[1].Inside -and $wCards[3].State -eq 'Idle' -and $wCards[3].Inside) -and ($wCards[2].State -eq 'Idle' -and $wCards[2].Inside -and $wCards[2].Carry -eq 'None' -and $wCards[2].Held.StartsWith('Standby'))
}
Check $wPosOk "伐木1010 v4-aware 归巢：伐木工、工匠、矿工与猎人全部已 Idle 据点在巢（交肉14=吃肉14）" "p1=$($wCards[0].State)/$($wCards[0].Inside) p2=$($wCards[1].State)/$($wCards[1].Inside) p3=$($wCards[2].State)/$($wCards[2].Inside)/$($wCards[2].Carry) p4=$($wCards[3].State)/$($wCards[3].Inside)"
Check ($wOut -match "交货入库 木\+1 肉\+0 铁\+0 \| 库存 木[1-5] 肉\d+ 铁0") "v4 紧凑事件消息：[事件消息] 交货入库 木+1 肉+0 铁+0 | 库存 木1..5 肉N 铁0"
Check ($wOut -match "吃生肉\d+块\(居民#3" -and $wOut -notmatch "入虚弱\d+人\(居民#" -and $wOut -notmatch "扣血\d+人\(居民#") "v4 事件消息实测（伐木1010）：猎人吃生肉明细可见，未进入虚弱/扣血"

# ---- 4.2 手动催肉 360 tick（R7 实测：tick360 全员已归巢 Idle，累计交14/吃8、肉库存6=目标6 -> 手动肉压0，猎人已补货并回巢） ----
$meatScript = "2" + ("." * 359)
$meat = Run-Game @("--seed","7","--frames","36","--speed","10","--turbo","--plain","--view","10x6","--trace","1","--script",$meatScript)
$mOut = $meat.StdOut
Check ($meat.ExitCode -eq 0) "狩猎 E2E 360 tick：退出码 0"
Test-V4Ledger $mOut "狩猎360"
Check ((Get-SummaryInt $mOut "目标肉类") -eq 6 -and (Get-SummaryInt $mOut "累计交肉") -eq 14 -and (Get-SummaryInt $mOut "累计吃肉") -eq 8 -and (Get-SummaryInt $mOut "肉类") -eq 6 -and (Get-SummaryInt $mOut "肉类缺口") -eq 0) "手动催肉：目标6，累计交肉14>=6；v4 居民吃生肉8，当前库存6/缺口0（R7 实测：补货与进食节奏变化后库存已满足手动目标，手动肉压回落0）"
Check ((Get-SummaryInt $mOut "手动肉压") -eq 0 -and (Get-SummaryInt $mOut "饥饿肉压") -eq 0 -and (Get-SummaryInt $mOut "肉类压力") -eq 0 -and (Get-SummaryInt $mOut "上报饥饿") -eq 0 -and (Get-SummaryInt $mOut "手动注入") -eq 1) "狩猎终态（R7 实测 tick360）：累计交14/吃8余6、缺口0；全员在巢 Idle（#3 猎人归巢 Standby 时饱食97，其余100）Healthy，无饥饿上报(hunger0)，手动肉压 floor(0*100/6)=0=合计0"
Check ((Get-SummaryInt $mOut "木材") -eq 0 -and (Get-SummaryInt $mOut "铁矿") -eq 0 -and (Get-SummaryInt $mOut "目标木材") -eq 0 -and (Get-SummaryInt $mOut "目标铁矿") -eq 0 -and (Get-SummaryInt $mOut "手动注入") -eq 1) "只按2催肉：木/铁库存与目标0，仅1次手动注入"
Test-AllHomeIdle $mOut "狩猎360 v4-aware 归巢"
$mRows = @(Parse-Trace $meat.StdErr)
Check ($mRows.Count -eq 36) "狩猎 --trace 1 在倍速10下输出 36 行（tick10..360）" "rows=$($mRows.Count)"
Test-TraceInvariants $mRows "狩猎360"
$mPress = Get-TracePressure $meat.StdErr 1
$mManual = @($mRows | ForEach-Object { $_.ManualMeat } | Select-Object -Unique)
$mHunger = @($mRows | ForEach-Object { $_.HungerMeat } | Select-Object -Unique)
Check (($mPress -contains 100) -and ($mPress -contains 33) -and ($mPress -contains 16) -and ($mPress -contains 0) -and ($mPress[-1] -eq 0) -and ($mRows[-1].ManualMeat -eq 0) -and ($mRows[-1].HungerMeat -eq 0)) "狩猎 trace v4 Stage 2（R7）：combined 出现 100/33/0/16/0，终态 manual0+hunger0=0（库存6>=目标6/缺口0，手动压清零）" ("combined=" + ($mPress -join ","))
Check (($mManual -contains 100) -and ($mManual -contains 33) -and ($mManual -contains 16) -and ($mManual -contains 0) -and ($mHunger -contains 0)) "狩猎 trace 两路肉压各自可观测：manual 100/33/0/16，本窗口 hunter 2x/直接进食维持饱食，饥饿一路 hunger 保持 0" ("manual=" + ($mManual -join ",") + " hunger=" + ($mHunger -join ","))
Check ($mOut -match "猎人.*攻击=15" -and $mOut -match "伐木工.*攻击=0" -and $mOut -match "矿工.*攻击=0") "摘要只有猎人 attack=15，伐木工/矿工 attack=0"
Check (($meat.StdErr -match "Hunter") -and ($meat.StdErr -match "Meat")) "trace 出现猎人/肉背负"

# ---- 4.3 手动催铁 300 tick ----
$ironScript = "3" + ("." * 299)
$iron = Run-Game @("--seed","7","--frames","30","--speed","10","--turbo","--plain","--view","10x6","--trace","1","--script",$ironScript)
$iOut = $iron.StdOut
$ironQty = Get-SummaryInt $iOut "铁矿"
$ironRes = -999; $ironTiles = -999
$im = [regex]::Match($iOut, "铁矿脉\s*:\s*(\d+)\s*格\s*\|\s*总储量\s*(\d+)")
if ($im.Success) { $ironTiles = [int]$im.Groups[1].Value; $ironRes = [int]$im.Groups[2].Value }
Check ($iron.ExitCode -eq 0) "采矿 E2E 300 tick：退出码 0"
Test-V4Ledger $iOut "采矿300"
Check ($ironQty -eq 9 -and (Get-SummaryInt $iOut "目标铁矿") -eq 9 -and (Get-SummaryInt $iOut "铁矿缺口") -eq 0 -and (Get-SummaryInt $iOut "铁矿压力") -eq 0 -and (Get-SummaryInt $iOut "剩余树") -eq 12) "手动催铁：铁矿9=目标9，缺口0，铁压力0；树未被砍（12）"
Check ($ironTiles -eq 6 -and $ironRes -eq (180 - $ironQty)) "矿脉6格总储量=180-已交铁矿（实采与交货守恒）" "tiles=$ironTiles reserve=$ironRes qty=$ironQty"
Check ((Get-SummaryInt $iOut "木材") -eq 0 -and (Get-SummaryInt $iOut "肉类") -eq 0 -and (Get-SummaryInt $iOut "目标木材") -eq 0 -and (Get-SummaryInt $iOut "目标肉类") -eq 0 -and (Get-SummaryInt $iOut "手动注入") -eq 1) "只按3催铁：木/肉当前库存与手动目标0，仅1次手动注入"
Check ((Get-SummaryInt $iOut "手动肉压") -eq 0 -and (Get-SummaryInt $iOut "饥饿肉压") -eq 0 -and (Get-SummaryInt $iOut "肉类压力") -eq 0 -and (Get-SummaryInt $iOut "累计交肉") -eq 4 -and (Get-SummaryInt $iOut "累计吃肉") -eq 4 -and (Get-SummaryInt $iOut "上报饥饿") -eq 0 -and [regex]::IsMatch($iron.StdErr, 'manualMeat=0\s+hungerMeat=50\s+hungry=1\s')) "v4 只催铁时自治闭环仍运行（R7 实测）：轨迹中饥饿肉压50/hungry1自主驱动猎人外出一趟，交肉4=吃肉4全部吃完，终态压力回落0、手动肉压0、上报饥饿0"
$iRows = @(Parse-Trace $iron.StdErr)
Check ($iRows.Count -eq 30) "采矿 --trace 1 在倍速10下输出 30 行（tick10..300）" "rows=$($iRows.Count)"
Test-TraceInvariants $iRows "采矿300"
$iPress = Get-TracePressure $iron.StdErr 2
Check (($iPress -join ",") -eq "100,66,33,0") "采矿 trace 铁压力严格按 100->66->33->0（每趟3/批次9，逐档交付降压）" ($iPress -join ",")
$iCards = @(Get-ResidentCards $iOut)
$iPosOk = $false
if ($iCards.Count -eq 4) {
    $iPosOk = ($iCards[0].State -eq 'Idle' -and $iCards[0].Inside -and $iCards[1].State -eq 'Idle' -and $iCards[1].Inside -and $iCards[3].State -eq 'Idle' -and $iCards[3].Inside) -and ($iCards[2].State -eq 'Idle' -and $iCards[2].Inside -and $iCards[2].Held.StartsWith('Standby') -and $iCards[2].Carry -eq 'None')
}
Check $iPosOk "采矿300 v4-aware 归巢（R7 实测）：伐木工/矿工已 Idle 在巢，猎人完成一趟自治饥饿狩猎交肉4后也已归巢 Idle Healthy（饱食100、手持 Standby、无背负）" "p1=$($iCards[0].State)/$($iCards[0].Inside) p2=$($iCards[1].State)/$($iCards[1].Inside) p3=$($iCards[2].State)/$($iCards[2].Inside)/$($iCards[2].Held)/$($iCards[2].Carry) p4=$($iCards[3].State)/$($iCards[3].Inside)"
Check (($iron.StdErr -match "Miner") -and ($iron.StdErr -match "Iron")) "trace 出现矿工/铁矿背负"
Check (($iRows[-1].Ore -eq 6) -and ($iRows[-1].Press[0] -eq 0) -and ($iRows[-1].Press[2] -eq 0) -and ($iRows[-1].ManualMeat -eq 0)) "采矿 trace 末行：矿脉6格未破坏、木/铁压0、manualMeat0"

# ---- 4.4 三资源协作 300 tick ----
$allScript = "123" + ("." * 297)
$all = Run-Game @("--seed","7","--frames","30","--speed","10","--turbo","--plain","--view","10x6","--trace","1","--script",$allScript)
$aOut = $all.StdOut
Check ($all.ExitCode -eq 0) "三资源协作 300 tick：退出码 0"
Test-V4Ledger $aOut "协作300"
Check ((Get-SummaryInt $aOut "木材") -eq 4 -and (Get-SummaryInt $aOut "目标木材") -eq 5 -and (Get-SummaryInt $aOut "木材缺口") -eq 1 -and (Get-SummaryInt $aOut "木头压力") -eq 20 -and (Get-SummaryInt $aOut "铁矿") -eq 9 -and (Get-SummaryInt $aOut "目标铁矿") -eq 9 -and (Get-SummaryInt $aOut "铁矿缺口") -eq 0 -and (Get-SummaryInt $aOut "铁矿压力") -eq 0) "协作：单伐木工已交木4(最后1木在途)/目标5、铁9=目标9，铁缺口0/压力0"
Check ((Get-SummaryInt $aOut "目标肉类") -eq 6 -and (Get-SummaryInt $aOut "累计交肉") -eq 14 -and (Get-SummaryInt $aOut "累计吃肉") -eq 9 -and (Get-SummaryInt $aOut "肉类") -eq 5 -and (Get-SummaryInt $aOut "肉类缺口") -eq 1) "协作：手动肉目标6，累计交肉14>=6，居民吃生肉9后库存5/缺口1"
Check ((Get-SummaryInt $aOut "手动肉压") -eq 16 -and (Get-SummaryInt $aOut "饥饿肉压") -eq 0 -and (Get-SummaryInt $aOut "肉类压力") -eq 16 -and (Get-SummaryInt $aOut "上报饥饿") -eq 0 -and (Get-SummaryInt $aOut "手动注入") -eq 3) "协作终态：手动肉压16=合计16、上报饥饿0；三次手动注入"
Check ((Get-SummaryInt $aOut "剩余树") -eq 9 -and $aOut -match "生态 Tree : 9/12") "协作：单伐木工砍树（剩余9/12），三资源同时生产"
$aOre = [regex]::Match($aOut, "铁矿脉\s*:\s*(\d+)\s*格\s*\|\s*总储量\s*(\d+)")
Check ($aOre.Success -and [int]$aOre.Groups[1].Value -eq 6 -and [int]$aOre.Groups[2].Value -eq (180 - (Get-SummaryInt $aOut "铁矿"))) "协作：矿脉总储量与交铁守恒（6格，储量=$(180 - (Get-SummaryInt $aOut '铁矿'))）"
$aRows = @(Parse-Trace $all.StdErr)
Check ($aRows.Count -eq 30) "协作 --trace 1 在倍速10下输出 30 行（tick10..300）" "rows=$($aRows.Count)"
Test-TraceInvariants $aRows "协作300"
$aSeenManual = @($aRows | Where-Object { $_.ManualMeat -gt 0 }).Count -gt 0
$aSeenHunger = @($aRows | Where-Object { $_.HungerMeat -gt 0 }).Count -gt 0
Check ($aSeenManual -and (-not $aSeenHunger) -and (@($aRows | Where-Object { $_.HungerMeat -ne 0 }).Count -eq 0) -and $aRows[-1].ManualMeat -eq 16 -and $aRows[-1].HungerMeat -eq 0 -and $aRows[-1].Press[1] -eq 16) "协作 trace：手动肉压全程主导，饥饿肉压全程恒0；末行 manual16/hunger0/combined16" "manualSeen=$aSeenManual hungerSeen=$aSeenHunger"
$aCards = @(Get-ResidentCards $aOut)
$aPosOk = $false
if ($aCards.Count -eq 4) {
    $aPosOk = ($aCards[0].State -eq 'Return' -and $aCards[0].Carry -eq 'Wood' -and $aCards[1].State -eq 'Idle' -and $aCards[1].Inside -and $aCards[3].State -eq 'Idle' -and $aCards[3].Inside) -and ($aCards[2].State -eq 'Return' -and (-not $aCards[2].Inside) -and $aCards[2].Held.StartsWith('Hunt') -and $aCards[2].Carry -eq 'Meat')
}
Check $aPosOk "协作300 v4-aware：#1 伐木工 Return 背木归途、#2 工匠 Idle 在巢、#4 矿工 Idle 在巢、#3 猎人野外 Return 背肉归途" "p1=$($aCards[0].State)/$($aCards[0].Carry) p2=$($aCards[1].State) p3=$($aCards[2].State)/$($aCards[2].Carry)/$($aCards[2].Held)/sat$($aCards[2].Satiety) p4=$($aCards[3].State)"

# ===========================================================================
Write-Section "5. 中途停工 v4：0/S 只清手动催单；目标=停时库存、manual瞬时0；晚到入账；吃生肉后按公式回升且与饥饿叠加"
# ===========================================================================
# ---- 5.1 按 0 后早停（尚无进食）：停工清算 manual=0，晚到6肉入库后库存10>冻结目标4、缺口/压力仍0 ----
$stop0ShortScript = "2" + ("." * 38) + "0" + ("." * 7)
$stop0Short = Run-Game @("--seed","7","--frames","47","--speed","1","--turbo","--plain","--view","10x6","--script",$stop0ShortScript)
$s0ShortOut = $stop0Short.StdOut
Check ($stop0Short.ExitCode -eq 0) "按0停工后早停 tick47（无进食窗口）：退出码0"
Test-V4Ledger $s0ShortOut "按0早停47"
Check ((Get-SummaryInt $s0ShortOut "经过 tick") -eq 47 -and (Get-SummaryInt $s0ShortOut "目标肉类") -eq 4 -and (Get-SummaryInt $s0ShortOut "肉类") -eq 10 -and (Get-SummaryInt $s0ShortOut "肉类缺口") -eq 0 -and (Get-SummaryInt $s0ShortOut "手动肉压") -eq 0 -and (Get-SummaryInt $s0ShortOut "饥饿肉压") -eq 0 -and (Get-SummaryInt $s0ShortOut "肉类压力") -eq 0 -and (Get-SummaryInt $s0ShortOut "累计交肉") -eq 10 -and (Get-SummaryInt $s0ShortOut "累计吃肉") -eq 0) "按0早停终态（R7）：目标肉=停时库存4，晚到第二趟6肉入库至库存10>目标4；无进食故 manual0/hunger0/combined0/缺口0；交10吃0"
Check ((Get-SummaryInt $s0ShortOut "木材") -eq 0 -and (Get-SummaryInt $s0ShortOut "目标木材") -eq 0 -and (Get-SummaryInt $s0ShortOut "铁矿") -eq 0 -and (Get-SummaryInt $s0ShortOut "目标铁矿") -eq 0 -and (Get-SummaryInt $s0ShortOut "木头压力") -eq 0 -and (Get-SummaryInt $s0ShortOut "铁矿压力") -eq 0 -and (Get-SummaryInt $s0ShortOut "手动注入") -eq 2) "按0只清手动单：木/铁库存目标压力0，手动注入2次（按2+按0）"

# ---- 5.2 按 0 后跑到 1000 tick（带吃生肉）：完整逐 tick trace 证明即时清零 -> 晚到入账 -> 吃生肉使库存从5跌到2低于冻结目标4后 manual 依公式回升 ----
$stop0Script = "2" + ("." * 38) + "0" + ("." * 960)
$stop0 = Run-Game @("--seed","7","--frames","1000","--speed","1","--turbo","--plain","--view","10x6","--trace","1","--script",$stop0Script)
$s0Out = $stop0.StdOut
$s0Rows = @(Parse-Trace $stop0.StdErr)
Check ($stop0.ExitCode -eq 0 -and $s0Rows.Count -eq 1000 -and $s0Rows[999].Tick -eq 1000 -and (Get-SummaryInt $s0Out "经过 tick") -eq 1000) "按0停工 tick1000 逐 tick trace：退出码0，1000行（tick1..1000），摘要经过tick=1000" "rows=$($s0Rows.Count) lastTick=$($s0Rows[999].Tick) summaryTick=$(Get-SummaryInt $s0Out '经过 tick')"
Test-V4Ledger $s0Out "按0终态1000"
Test-TraceInvariants $s0Rows "按0/1000tick"
$s0Stop = $s0Rows[39]
$s0Late = $s0Rows[46]
Check ($s0Stop.Tick -eq 40 -and $s0Stop.Meat -eq 4 -and $s0Stop.ManualMeat -eq 0 -and $s0Stop.HungerMeat -eq 0 -and ($s0Stop.Press -join "/") -eq "0/0/0") "按0瞬时(tick40)：库存肉4（首趟4块已入库），manual=0、hunger=0、三压 combined=0/0/0（停的是手动催单）" ("t$($s0Stop.Tick) meat=$($s0Stop.Meat) press=$($s0Stop.Press -join '/') manual=$($s0Stop.ManualMeat) hunger=$($s0Stop.HungerMeat)")
Check ($s0Late.Tick -eq 47 -and $s0Late.Meat -eq 10 -and $s0Late.MeatIn -eq 10 -and $s0Late.HungerMeat -eq 0 -and $s0Late.ManualMeat -eq 0 -and ($s0Late.Press -join "/") -eq "0/0/0") "按0后晚到第二趟6肉仍入账：tick47 库存4->10（累计交4->10），尚未进食故 manual仍0、combined0" ("t$($s0Late.Tick) meat=$($s0Late.Meat) in=$($s0Late.MeatIn) out=$($s0Late.MeatOut) press=$($s0Late.Press -join '/') manual=$($s0Late.ManualMeat)")
Check ((Get-SummaryInt $s0Out "目标肉类") -eq 4 -and (Get-SummaryInt $s0Out "目标木材") -eq 0 -and (Get-SummaryInt $s0Out "目标铁矿") -eq 0) "按0冻结三项目标为停时库存：目标木0/肉4/铁0（=tick40库存0/4/0）" "targets=$((Get-SummaryInt $s0Out '目标木材'))/$((Get-SummaryInt $s0Out '目标肉类'))/$((Get-SummaryInt $s0Out '目标铁矿'))"
$s0Rise = $null
for ($i = 40; $i -lt $s0Rows.Count; $i++) { if ($s0Rows[$i].ManualMeat -gt 0) { $s0Rise = $s0Rows[$i]; break } }
Check ($null -ne $s0Rise -and $s0Rise.Tick -eq 360 -and $s0Rise.Meat -eq 2 -and $s0Rise.MeatOut -eq 8 -and $s0Rise.ManualMeat -eq 33 -and $s0Rise.HungerMeat -eq 0 -and $s0Rise.Press[1] -eq 33) "按0后吃肉把库存降到冻结目标之下：tick360 累计吃肉5->8，库存5->2<目标4 -> manual 按 floor((4-2)*100/6)=33 回升，hunger0，combined33" ($(if ($null -ne $s0Rise) { "t$($s0Rise.Tick) meat=$($s0Rise.Meat) manual=$($s0Rise.ManualMeat) hunger=$($s0Rise.HungerMeat) combined=$($s0Rise.Press[1]) out=$($s0Rise.MeatOut)" } else { "no rise" }))
$s0FormulaOk = $true; $s0Bad = ""
for ($i = 39; $i -lt $s0Rows.Count; $i++) {
    $r = $s0Rows[$i]
    $expM = [Math]::Min(100, [int][Math]::Floor([Math]::Max(0, 4 - $r.Meat) * 100.0 / 6.0))
    if ($r.ManualMeat -ne $expM -or $r.Press[1] -ne [Math]::Min(100, $expM + $r.HungerMeat)) { $s0FormulaOk = $false; $s0Bad = "t$($r.Tick) meat=$($r.Meat) manual=$($r.ManualMeat) exp=$expM"; break }
}
Check $s0FormulaOk "按0后 tick40..1000 每 tick：manual=floor(max(0,冻结目标4-库存)*100/6)（实测0/16/33/50），combined=min(100,manual+hunger)；回升完全由公式与吃生肉解释" $s0Bad
Check ((Get-SummaryInt $s0Out "肉类") -eq 5 -and (Get-SummaryInt $s0Out "目标肉类") -eq 4 -and (Get-SummaryInt $s0Out "肉类缺口") -eq 0 -and (Get-SummaryInt $s0Out "手动肉压") -eq 0 -and (Get-SummaryInt $s0Out "饥饿肉压") -eq 0 -and (Get-SummaryInt $s0Out "肉类压力") -eq 0 -and (Get-SummaryInt $s0Out "累计交肉") -eq 26 -and (Get-SummaryInt $s0Out "累计吃肉") -eq 21 -and (Get-SummaryInt $s0Out "上报饥饿") -eq 0) "按0终态 tick1000（R7）：肉5>冻结目标4/缺口0/combined0=manual0+hunger0；累计交26-吃21=库存5；无饥饿上报（全窗口饥饿肉压恒0）"
Check ($s0Rows[999].ManualMeat -eq 0 -and $s0Rows[999].HungerMeat -eq 0 -and $s0Rows[999].Press[1] -eq 0 -and $s0Rows[999].Meat -eq 5 -and $s0Rows[999].MeatOut -eq 21) "按0终态 trace 末行与摘要一致（R7）：manual0/hunger0/combined0、库存5、累计吃肉21"

# ---- 5.3 按 S 后跑到 200 tick（R7 实测）：S 将手动目标冻结为停时库存木4/肉8/铁3并清手动单；随后吃生肉使肉库存低于冻结目标8，manual 按公式 16->33->50->66->100（封顶）回升（本窗口饥饿肉压恒0）；木/铁只入账不反弹 ----
$stopSScript = "123" + ("." * 156) + "S" + ("." * 40)
$stopS = Run-Game @("--seed","7","--frames","200","--speed","1","--turbo","--plain","--view","10x6","--trace","1","--script",$stopSScript)
$sSOut = $stopS.StdOut
$sSRows = @(Parse-Trace $stopS.StdErr)
Check ($stopS.ExitCode -eq 0 -and $sSRows.Count -eq 200) "按S停工 tick160 场景跑到 tick200 逐 tick trace：退出码0，200行" "rows=$($sSRows.Count)"
Test-V4Ledger $sSOut "按S终态200"
Test-TraceInvariants $sSRows "按S/200tick"
$sPre = $sSRows[158]
$sStop = $sSRows[159]
$sNext = $sSRows[160]
$sFreezeWood = Get-SummaryInt $sSOut "目标木材"
$sFreezeMeat = Get-SummaryInt $sSOut "目标肉类"
$sFreezeIron = Get-SummaryInt $sSOut "目标铁矿"
Check ($sPre.Tick -eq 159 -and $sPre.Wood -eq $sFreezeWood -and $sPre.Iron -eq $sFreezeIron -and $sPre.ManualMeat -eq 0 -and $sPre.HungerMeat -eq 0 -and $sPre.Press[1] -eq 0) "按S前 tick159：库存木$($sPre.Wood)/肉$($sPre.Meat)/铁$($sPre.Iron) 与冻结目标一致，肉压0" ("t$($sPre.Tick) stock=$($sPre.Wood)/$($sPre.Meat)/$($sPre.Iron) press=$($sPre.Press -join '/')")
Check ($sStop.Tick -eq 160 -and ($sStop.Press -join "/") -eq "0/0/0" -and $sStop.ManualMeat -eq 0 -and $sStop.HungerMeat -eq 0 -and $sStop.Press[1] -eq 0) "按S瞬时(tick160)：三压 combined=0/0/0，冻结手动目标为停时库存" ("t$($sStop.Tick) stock=$($sStop.Wood)/$($sStop.Meat)/$($sStop.Iron) press=$($sStop.Press -join '/')")
Check ($sFreezeWood -eq 2 -and $sFreezeMeat -eq 9 -and $sFreezeIron -eq 3) "按S冻结三项目标为停时库存：目标木2/肉9/铁3" "targets=$sFreezeWood/$sFreezeMeat/$sFreezeIron"
$woodIronOk = $true; $wiDetail = ""
for ($i = 159; $i -lt $sSRows.Count; $i++) {
    $r = $sSRows[$i]
    if ($r.Press[0] -ne 0 -or $r.Press[2] -ne 0) { $woodIronOk = $false; $wiDetail = "t$($r.Tick) press0=$($r.Press[0]) press2=$($r.Press[2])"; break }
    if ($r.Wood -lt $sFreezeWood -or $r.Iron -lt $sFreezeIron) { $woodIronOk = $false; $wiDetail = "t$($r.Tick) wood=$($r.Wood) iron=$($r.Iron) 低于冻结目标"; break }
}
Check $woodIronOk "按S后 tick160..200 木/铁压力恒0：晚到交货只增库存，木/铁不会回弹" $wiDetail
Check ($sSRows[199].Wood -eq 3 -and $sSRows[199].Iron -eq 6 -and $sSRows[199].Wood -gt $sFreezeWood -and $sSRows[199].Iron -gt $sFreezeIron) "按S后木/铁晚到交货仍入账：木2->3、铁3->6" ("final wood=$($sSRows[199].Wood) iron=$($sSRows[199].Iron)")
Check ($sNext.Tick -eq 161 -and $sNext.ManualMeat -ge 0 -and $sNext.HungerMeat -eq 0) "按S后 tick161：饥饿压力0，手动压力合法非负" ("t$($sNext.Tick) meat=$($sNext.Meat) manual=$($sNext.ManualMeat)")
$sMeatRise = $null
for ($i = 159; $i -lt $sSRows.Count; $i++) { if ($sSRows[$i].ManualMeat -gt 0) { $sMeatRise = $sSRows[$i]; break } }
Check ($null -ne $sMeatRise -and $sMeatRise.Meat -lt $sFreezeMeat -and $sMeatRise.ManualMeat -gt 0 -and $sMeatRise.HungerMeat -eq 0) "按S后吃生肉使肉库存降到冻结目标9之下，manual 依公式回升" ($(if ($null -ne $sMeatRise) { "t$($sMeatRise.Tick) meat=$($sMeatRise.Meat) manual=$($sMeatRise.ManualMeat)" } else { "no rise" }))
$sMeatPeak = $sSRows[199]
foreach ($r in $sSRows[160..199]) { if ($r.ManualMeat -gt $sMeatPeak.ManualMeat) { $sMeatPeak = $r } }
Check ($sMeatPeak.ManualMeat -ge 50 -and $sSRows[199].ManualMeat -eq 50 -and $sSRows[199].Press[1] -eq 50) "按S后持续吃生肉使 manual 回升至 50（肉6/冻结目标9/缺口3 -> floor(3*100/6)=50）" "peak=$($sMeatPeak.ManualMeat) end=$($sSRows[199].ManualMeat)"
$sFormulaOk = $true; $sBad = ""
for ($i = 159; $i -lt $sSRows.Count; $i++) {
    $r = $sSRows[$i]
    $expM = [Math]::Min(100, [int][Math]::Floor([Math]::Max(0, $sFreezeMeat - $r.Meat) * 100.0 / 6.0))
    $expC = [Math]::Min(100, $expM + $r.HungerMeat)
    if ($r.ManualMeat -ne $expM -or $r.Press[1] -ne $expC) { $sFormulaOk = $false; $sBad = "t$($r.Tick) meat=$($r.Meat) manual=$($r.ManualMeat) exp=$expM hunger=$($r.HungerMeat) combined=$($r.Press[1]) expC=$expC"; break }
}
Check $sFormulaOk "按S后 tick160..200 每 tick：manual=floor(max(0,冻结目标肉9-库存)*100/6)，combined=min(100,manual+hunger)" $sBad
Check ((Get-SummaryInt $sSOut "木材") -eq 3 -and (Get-SummaryInt $sSOut "目标木材") -eq 2 -and (Get-SummaryInt $sSOut "木头压力") -eq 0 -and (Get-SummaryInt $sSOut "木材缺口") -eq 0 -and (Get-SummaryInt $sSOut "铁矿") -eq 6 -and (Get-SummaryInt $sSOut "目标铁矿") -eq 3 -and (Get-SummaryInt $sSOut "铁矿压力") -eq 0 -and (Get-SummaryInt $sSOut "铁矿缺口") -eq 0) "按S终态木/铁：木3>目标2、铁6>目标3，缺口0/压力0（只入账不反弹）"
Check ((Get-SummaryInt $sSOut "肉类") -eq 6 -and (Get-SummaryInt $sSOut "目标肉类") -eq 9 -and (Get-SummaryInt $sSOut "肉类缺口") -eq 3 -and (Get-SummaryInt $sSOut "手动肉压") -eq 50 -and (Get-SummaryInt $sSOut "饥饿肉压") -eq 0 -and (Get-SummaryInt $sSOut "肉类压力") -eq 50 -and (Get-SummaryInt $sSOut "累计交肉") -eq 14 -and (Get-SummaryInt $sSOut "累计吃肉") -eq 8 -and (Get-SummaryInt $sSOut "上报饥饿") -eq 0 -and (Get-SummaryInt $sSOut "手动注入") -eq 4) "按S终态 tick200：肉6/目标9/缺口3，manual50=combined50、饥饿压力0；累计交14/吃8（库存6=14-8）；手动注入4次（123+S）"
Check ($sSRows[199].ManualMeat -eq 50 -and $sSRows[199].HungerMeat -eq 0 -and $sSRows[199].Press[1] -eq 50 -and $sSRows[199].Meat -eq 6 -and $sSRows[199].MeatIn -eq 14 -and $sSRows[199].MeatOut -eq 8) "按S终态 trace 末行与摘要一致：manual50/hunger0/combined50、库存6、累计交14/吃8"

# ===========================================================================
Write-Section "6. 不开工基线：240 tick 无命令，4 人 Idle 在据点内 sat94、全员 Healthy [健康]，生态/矿脉/账本满额静止"
# ===========================================================================
$baseRun = Run-Game @("--seed","7","--frames","240","--speed","1","--turbo","--plain","--view","10x6","--trace","1","--script",("." * 240))
$bOut = $baseRun.StdOut
$bRows = @(Parse-Trace $baseRun.StdErr)
Check ($baseRun.ExitCode -eq 0 -and (Get-SummaryInt $bOut "经过 tick") -eq 240) "无命令基线 240 tick：退出码0，经过tick=240"
Test-V4Ledger $bOut "基线240"
Check ((Get-SummaryInt $bOut "木材") -eq 0 -and (Get-SummaryInt $bOut "肉类") -eq 0 -and (Get-SummaryInt $bOut "铁矿") -eq 0 -and (Get-SummaryInt $bOut "目标木材") -eq 0 -and (Get-SummaryInt $bOut "目标肉类") -eq 0 -and (Get-SummaryInt $bOut "目标铁矿") -eq 0 -and (Get-SummaryInt $bOut "木材缺口") -eq 0 -and (Get-SummaryInt $bOut "肉类缺口") -eq 0 -and (Get-SummaryInt $bOut "铁矿缺口") -eq 0) "无命令基线：三库存/三目标/三缺口全0"
Check ((Get-SummaryInt $bOut "木头压力") -eq 0 -and (Get-SummaryInt $bOut "肉类压力") -eq 0 -and (Get-SummaryInt $bOut "手动肉压") -eq 0 -and (Get-SummaryInt $bOut "饥饿肉压") -eq 0 -and (Get-SummaryInt $bOut "铁矿压力") -eq 0) "无命令基线：木头压力0、肉类压力0（手动肉压0+饥饿肉压0）、铁矿压力0"
Check ((Get-SummaryInt $bOut "累计交肉") -eq 0 -and (Get-SummaryInt $bOut "累计吃肉") -eq 0 -and (Get-SummaryInt $bOut "上报饥饿") -eq 0 -and (Get-SummaryInt $bOut "上报虚弱") -eq 0 -and (Get-SummaryInt $bOut "手动注入") -eq 0) "无命令基线：累计交肉/吃肉/上报饥饿/上报虚弱/手动注入全0"
Check ($bOut -match "生态 Tree : 12/12" -and $bOut -match "生态 Cow : 5/5" -and $bOut -match "生态 Sheep : 6/6" -and $bOut -match "生态 Chicken : 7/7" -and (Get-SummaryInt $bOut "剩余树") -eq 12) "无命令基线：四物种自然数满额 Tree12/Cow5/Sheep6/Chicken7，剩余树12"
Check ($bOut -match "铁矿脉\s*:\s*6 格 \| 总储量 180") "无命令基线：矿脉6格总储量180分毫未动"
Test-AllHomeIdle $bOut "基线240" -ExpectSat 94
Check ($bRows.Count -eq 240 -and $bRows[0].Tick -eq 1 -and $bRows[239].Tick -eq 240 -and (Get-TraceTicks $baseRun.StdErr) -eq 240) "基线 --trace 1 逐 tick 输出 240 行（tick1..240）" "rows=$($bRows.Count)"
$bTraceOk = ($bRows.Count -eq 240); $bWhy = ""
foreach ($r in $bRows) {
    if ($r.Wood -ne 0 -or $r.Meat -ne 0 -or $r.Iron -ne 0 -or ($r.Press -join "/") -ne "0/0/0" -or $r.ManualMeat -ne 0 -or $r.HungerMeat -ne 0 -or $r.MeatIn -ne 0 -or $r.MeatOut -ne 0 -or $r.Hungry -ne 0 -or $r.Weak -ne 0) { $bTraceOk = $false; $bWhy = "tick=$($r.Tick) stock=$($r.Wood)/$($r.Meat)/$($r.Iron) press=$($r.Press -join '/') in/out=$($r.MeatIn)/$($r.MeatOut)"; break }
    for ($i = 0; $i -lt 4; $i++) {
        $c = $r.Sat[$i]
        $expSat = 100 - [int][Math]::Floor($r.Tick / 36.0)
        if ($c.Sat -ne $expSat -or $c.Hp -ne 100 -or $c.Weak -ne 0 -or $c.Sat -lt 94) { $bTraceOk = $false; $bWhy = "tick=$($r.Tick) #$($i+1) sat=$($c.Sat) exp=$expSat hp=$($c.Hp) weak=$($c.Weak)"; break }
    }
    if (-not $bTraceOk) { break }
}
Check $bTraceOk "基线 trace 全 240 tick：三库存/三压力/两路肉压/交吃/上报全0；4居民 sat 每 tick =100-floor(tick/36)（R7 每36 tick降1：100->94）、hp100、weak0" $bWhy
Check ($bRows[239].Sat[0].Sat -eq 94 -and $bRows[239].Sat[1].Sat -eq 94 -and $bRows[239].Sat[2].Sat -eq 94 -and $bRows[239].Sat[3].Sat -eq 94 -and $bOut -match "饱食=94/100") "基线 tick240 四居民饱食度均为94（trace末行与摘要饱食=94/100一致）"
Check ((Get-Fingerprint $bOut) -eq $bRows[239].Hash -and (Get-Fingerprint $bOut) -ne "") "基线摘要指纹与 trace 末行 hash 一致（$($bRows[239].Hash)）"
Check ($full.StdErr -eq "" -and $r1.StdErr -eq "") "未加 --trace 时 stderr 为空（完整/活动帧仅 stdout）"

# ===========================================================================
Write-Section "7. 边界 / 重开 / --help"
# ===========================================================================
$tinyMap = Run-Game @("--seed","1","--width","5","--height","5","--trees","0","--script",".","--frames","1","--turbo","--plain")
Check ($tinyMap.ExitCode -eq 0 -and $tinyMap.StdOut -match "地图\s*:\s*5 x 5" -and $tinyMap.StdOut -match "Tree : 0/0") "5x5 极小球地图不崩（0 树）"
Check ($tinyMap.StdOut -match "经过 tick: 1" -and (Get-SummaryInt $tinyMap.StdOut "木材") -eq 0 -and (Get-SummaryInt $tinyMap.StdOut "肉类压力") -eq 0) "5x5 边界：正常推进1 tick，v4 压力/账本字段输出齐全"
$walls = Run-Game @("--seed","1","--walls","60","--script",".","--frames","1","--turbo","--plain","--view","10x6")
Check ($walls.ExitCode -eq 0 -and $walls.StdOut -match "地图\s*:\s*50 x 50" -and $walls.StdOut -match "状态=Idle") "60% 高密度山体不崩，四实体正常"
$noTree = Run-Game @("--seed","1","--trees","0","--frames","15","--speed","10","--turbo","--plain","--view","10x6","--script",("1" + ("." * 149)))
$nt = $noTree.StdOut
Check ($noTree.ExitCode -eq 0 -and (Get-SummaryInt $nt "木材") -eq 0 -and (Get-SummaryInt $nt "目标木材") -eq 5 -and (Get-SummaryInt $nt "木材缺口") -eq 5 -and (Get-SummaryInt $nt "木头压力") -eq 100 -and $nt -match "剩余树\s*:\s*0") "0 棵树催木材不崩：目标5/缺口5/压力100，木材0且剩余树0"
$ntCards = @(Get-ResidentCards $nt)
$ntIdle = ($ntCards.Count -eq 4)
foreach ($c in $ntCards) { if ($c.State -ne 'Idle' -or (-not $c.Inside)) { $ntIdle = $false } }
Check $ntIdle "0 棵树催木材：无树可砍，4 名居民均 Idle 留在据点内不白跑（饥饿未触发）" "states=$(($ntCards | ForEach-Object { $_.State }) -join ',')"
Check ((Get-SummaryInt $nt "肉类压力") -eq 0 -and (Get-SummaryInt $nt "手动肉压") -eq 0 -and (Get-SummaryInt $nt "饥饿肉压") -eq 0 -and (Get-SummaryInt $nt "累计交肉") -eq 0) "0 棵树场景 tick150 尚未触发饥饿闭环：肉压/交肉均0"
$manyTrees = Run-Game @("--seed","1","--trees","999","--script",".","--frames","1","--turbo","--plain","--view","10x6")
Check ($manyTrees.ExitCode -eq 0 -and (Get-SummaryInt $manyTrees.StdOut "剩余树") -eq 999 -and $manyTrees.StdOut -match "Tree : 999/999") "要 999 棵树：全部合法落地，数量999不崩"
$maxSpeed = Run-Game @("--seed","1","--speed","999","--frames","1","--turbo","--plain","--view","10x6","--script",("." * 600))
Check ($maxSpeed.ExitCode -eq 0 -and (Get-SummaryInt $maxSpeed.StdOut "经过 tick") -eq 500 -and (((Get-LastFrame $maxSpeed.StdOut 8) -join $script:LF) -match "倍速 500x")) "--speed 999 夹到 500x：一帧500 tick，面板显示 倍速 500x"
Check ((Get-SummaryInt $maxSpeed.StdOut "手动肉压") -eq 0 -and (Get-SummaryInt $maxSpeed.StdOut "饥饿肉压") -eq 0 -and (Get-SummaryInt $maxSpeed.StdOut "肉类压力") -eq 0 -and (Get-SummaryInt $maxSpeed.StdOut "累计交肉") -eq 0 -and (Get-SummaryInt $maxSpeed.StdOut "累计吃肉") -eq 0 -and (Get-SummaryInt $maxSpeed.StdOut "上报饥饿") -eq 0 -and $maxSpeed.StdOut -match "居民 #1 .*饱食=87/100 血量=100/100 虚弱=否 生理=Healthy \[健康\]") "500x 单帧快进 500 tick 的正确 v4 动态（R7 实测）：tick500 尚未到 tick720 饥饿上报阈值，三路肉压/交吃/上报全0，四居民 Idle 饱食按 100-floor(500/36)=87、血量100 Healthy"
$restart = Run-Game @("--seed","11","--script","r....q","--frames","12","--speed","1","--turbo","--plain","--view","10x6")
$markerCount = ([regex]::Matches($restart.StdOut, "===== 新的一局 =====")).Count
Check ($restart.ExitCode -eq 0 -and $markerCount -eq 2) "重开触发新一局标记（首次 + 重开 = 2）" "markers=$markerCount"
Check ((Get-SummaryInt $restart.StdOut "种子") -eq 1032213998) "重开后种子按 LCG 变化（11 -> 1032213998）"
Check ((Get-SummaryInt $restart.StdOut "经过 tick") -eq 4 -and (Get-SummaryInt $restart.StdOut "手动注入") -eq 0 -and (Get-SummaryInt $restart.StdOut "木材") -eq 0 -and (Get-SummaryInt $restart.StdOut "肉类") -eq 0 -and (Get-SummaryInt $restart.StdOut "铁矿") -eq 0 -and (Get-SummaryInt $restart.StdOut "肉类压力") -eq 0) "重开清空世界账本与压力：新局 tick4、库存/手动注入/肉压全0"
Check ($restart.StdOut -match "居民 #1 .*饱食=100/100 血量=100/100 虚弱=否" -and $restart.StdOut -match "居民 #4 .*饱食=100/100 血量=100/100 虚弱=否") "重开后居民 v4 状态重置：4人饱食100/血量100/虚弱否"
$help = Run-Game @("--help")
Check ($help.ExitCode -eq 0 -and $help.StdOut -match "--speed" -and $help.StdOut -match "0\.5" -and $help.StdOut -match "--view" -and $help.StdOut -match "--seed" -and $help.StdOut -match "--turbo") "--help 列出 --seed/--view/--speed(含0.5)/--turbo"
Check ($help.StdOut -match "1/w" -and $help.StdOut -match "2 催肉类" -and $help.StdOut -match "3 催铁矿" -and $help.StdOut -match "0/S" -and $help.StdOut -match "0\.5x") "--help 列出按键 1/2/3/0/S 与 0.5x 档位"
Check ($help.StdOut -match "v4 Stage 2" -and $help.StdOut -match "alpha=3\.20" -and $help.StdOut -match "alphaGroupSuppression=0\.20" -and $help.StdOut -match "待命/半压/满压=3\.20/2\.88/2\.56" -and $help.StdOut -match "无承诺期" -and $help.StdOut -match "动态注意力 B2" -and $help.StdOut -match "精确加权往返饱食门控" -and $help.StdOut -match "猎人豁免" -and $help.StdOut -match "三态生理" -and $help.StdOut -match "Weakened" -and $help.StdOut -match "Starving" -and $help.StdOut -match "吃生肉" -and $help.StdOut -match "158 列 x 52 行") "--help 标题与说明为 v4 Stage 2 三态生理（R7：alpha=3.20/alphaGroupSuppression=0.20/待命·半压·满压有效α=3.20/2.88/2.56/无承诺期/动态注意力B2/精确门控/猎人豁免/Weakened 不扣血/Starving 无法工作/158x52）" (($help.StdOut -split "\r?\n" | Where-Object { $_ -match "三态|Weakened|Starving|猎人豁免" }) -join " || ")

# ===========================================================================
Write-Section "8. v4 核心反馈闭环 E2E：seed7 900 tick 无任何按键/手动注入（全 '.' 脚本：R7 tick720 触发饥饿上报 -> 猎人自治狩猎 -> tick741/742 交肉吃肉 -> 回落；全程 Healthy、上报虚弱0/上报饥饿态0）"
# ===========================================================================
$e2e = Run-Game @("--seed","7","--frames","900","--speed","1","--turbo","--plain","--view","10x6","--trace","1","--script",$noInput900)
$eOut = $e2e.StdOut
$eRows = @(Parse-Trace $e2e.StdErr)
Check ($e2e.ExitCode -eq 0 -and $eRows.Count -eq 900 -and $eOut -match "上报虚弱" -and $eRows[0].Tick -eq 1 -and $eRows[899].Tick -eq 900) "闭环 E2E：退出码0，stderr 900 行逐 tick trace（tick1..900），v4 摘要字段存在" "exit=$($e2e.ExitCode) rows=$($eRows.Count)"
$eInjected = Get-SummaryInt $eOut "手动注入"
$allManualZero = ($eInjected -eq 0) -and ((Get-SummaryInt $eOut "手动肉压") -eq 0) -and ((Get-SummaryInt $eOut "目标肉类") -eq 0) -and ((Get-SummaryInt $eOut "目标木材") -eq 0) -and ((Get-SummaryInt $eOut "目标铁矿") -eq 0)
if ($allManualZero) { foreach ($r in $eRows) { if ($r.ManualMeat -ne 0) { $allManualZero = $false; break } } }
Check $allManualZero "E2E[1] 无手动输入：摘要 手动注入0/手动肉压0/三目标0，全600 tick trace manualMeat=0" "injections=$eInjected"

$preOk = $true; $preWhy = ""
for ($i = 0; $i -lt 719; $i++) {
    $r = $eRows[$i]
    if ($r.Tick -ne ($i + 1) -or $r.Wood -ne 0 -or $r.Meat -ne 0 -or $r.Iron -ne 0 -or ($r.Press -join "/") -ne "0/0/0" -or $r.ManualMeat -ne 0 -or $r.HungerMeat -ne 0 -or $r.MeatIn -ne 0 -or $r.MeatOut -ne 0 -or $r.Hungry -ne 0) { $preOk = $false; $preWhy = "tick=$($r.Tick) stock=$($r.Wood)/$($r.Meat)/$($r.Iron) press=$($r.Press -join '/') manual=$($r.ManualMeat) hunger=$($r.HungerMeat) in/out=$($r.MeatIn)/$($r.MeatOut) hungry=$($r.Hungry)"; break }
}
Check $preOk "E2E[2a] 触发前 tick1..719：三库存/三压/两路肉压/交肉/吃肉/上报饥饿全0，无任何提前自主行为" $preWhy
$firstPressTick = 0
foreach ($r in $eRows) { if ($r.HungerMeat -gt 0 -or $r.Press[1] -gt 0) { $firstPressTick = $r.Tick; break } }
Check ($firstPressTick -eq 720) "E2E[2b] 首次饥饿肉压/合计肉压>0 的 triggeredTick 实测=$firstPressTick（R7 精确=720：Idle 每36 tick降1，100->80需20点=720 tick）" "triggeredTick=$firstPressTick"
$satStartOk = $true; foreach ($c in $eRows[0].Sat) { if ($c.Sat -ne 100) { $satStartOk = $false } }
$sat80Ok = ($eRows[719].Sat[0].Sat -eq 80 -and $eRows[719].Sat[1].Sat -eq 80 -and $eRows[719].Sat[2].Sat -eq 80 -and $eRows[719].Sat[3].Sat -eq 80)
Check ($satStartOk -and $sat80Ok -and $eRows[718].Sat[0].Sat -eq 81) "E2E[2c] 饱食度下降：tick1 四居民 sat100 -> tick719 sat81 -> tick720 同时到80（据点内 Idle 1x，R7 每36 tick降1）" "t1=$($eRows[0].Sat[0].Sat) t719=$($eRows[718].Sat[0].Sat) t720=$($eRows[719].Sat[0].Sat)"
$trig = $eRows[719]
Check ($trig.Tick -eq 720 -and $trig.Wood -eq 0 -and $trig.Meat -eq 0 -and $trig.Iron -eq 0 -and $trig.ManualMeat -eq 0 -and $trig.HungerMeat -eq 100 -and $trig.Press[1] -eq 100 -and $trig.Hungry -eq 4 -and $trig.MeatIn -eq 0 -and $trig.MeatOut -eq 0) "E2E[3a] 据点上报->王国自主拉起：tick720 四居民上报饥饿 hungry=4，manual=0，hunger=100，combined=100=press（=hungerMeat），库存仍0" "t720 manual=$($trig.ManualMeat) hunger=$($trig.HungerMeat) combined=$($trig.Press[1]) hungry=$($trig.Hungry)"
$peak = 0
foreach ($r in $eRows) { if ($r.Press[1] -gt $peak) { $peak = $r.Press[1] } }
Check ($peak -eq 100 -and $peak -ge 80) "E2E[3b] 峰值肉压 peak=$peak（>=80；实测=100），由饥饿一路自主拉起" "peak=$peak"
Test-TraceInvariants $eRows "闭环E2E600"

$firstHunterNonIdle = $null
foreach ($r in $eRows) { if ($r.Res[2].State -ne 'Idle') { $firstHunterNonIdle = $r; break } }
$hunterWorkOutCount = 0; $firstHunterWorkOutTick = 0
foreach ($r in $eRows) { $h = $r.Res[2]; if ($h.State -eq 'Work' -and ($h.X -lt 20 -or $h.X -gt 29 -or $h.Y -lt 20 -or $h.Y -gt 29)) { $hunterWorkOutCount++; if ($firstHunterWorkOutTick -eq 0) { $firstHunterWorkOutTick = $r.Tick } } }
Check ($hunterWorkOutCount -gt 0 -and $firstHunterWorkOutTick -eq 737) "E2E[4a] 无按键自治狩猎：猎人 #3 多次以 Work 状态在据点外工作（共 $hunterWorkOutCount tick，首次 tick=$firstHunterWorkOutTick）" "first=$firstHunterWorkOutTick count=$hunterWorkOutCount"
Check ($null -ne $firstHunterNonIdle -and $firstHunterNonIdle.Tick -eq 721 -and $firstHunterNonIdle.Res[2].State -eq 'Work' -and $firstHunterNonIdle.Res[2].Carry -eq 'None' -and $firstHunterNonIdle.Res[2].CarryCap -eq 6 -and $eRows[739].Tick -eq 740 -and $eRows[739].Res[2].State -eq 'Return' -and $eRows[739].Res[2].Carry -eq 'Meat' -and $eRows[739].Res[2].CarryN -eq 4 -and $eRows[739].Res[2].CarryCap -eq 6) "E2E[4b] tick720 Idle -> tick721 猎人自动进入 Work 空手出发（Cap 6），tick737 起在据点外工作追踪猎物，tick740 Return 背 Meat4/6；无任何按键" ($(if ($null -ne $firstHunterNonIdle) { "t$($firstHunterNonIdle.Tick) #3 $($firstHunterNonIdle.Res[2].State) ($($firstHunterNonIdle.Res[2].X),$($firstHunterNonIdle.Res[2].Y)) $($firstHunterNonIdle.Res[2].Carry) $($firstHunterNonIdle.Res[2].CarryN)/$($firstHunterNonIdle.Res[2].CarryCap); t740=$($eRows[739].Res[2].State) $($eRows[739].Res[2].Carry) $($eRows[739].Res[2].CarryN)/$($eRows[739].Res[2].CarryCap)" } else { "none" }))

$firstIn = $null
foreach ($r in $eRows) { if ($r.MeatIn -gt 0) { $firstIn = $r; break } }
$finalIn = Get-SummaryInt $eOut "累计交肉"
Check ($null -ne $firstIn -and $firstIn.Tick -eq 741 -and $firstIn.Tick -gt $firstPressTick -and $firstIn.MeatIn -eq 4) "E2E[5a] 首次交肉入库 tick=$($firstIn.Tick)>triggeredTick(720)：累计交肉0->$($firstIn.MeatIn)（猎人首趟猎物一整只产4肉）" ($(if ($null -ne $firstIn) { "t$($firstIn.Tick) meatIn=$($firstIn.MeatIn) meat=$($firstIn.Meat) out=$($firstIn.MeatOut)" } else { "no delivery" }))
Check ($finalIn -eq 4 -and $finalIn -gt 0 -and $finalIn -eq $eRows[899].MeatIn) "E2E[5b] 最终累计交肉=$finalIn>0，摘要与 trace 末行一致" "summaryIn=$finalIn traceIn=$($eRows[899].MeatIn)"

$eatEvents = New-Object System.Collections.Generic.List[object]
$eatAllOk = $true; $eatWhy = ""
for ($i = 1; $i -lt $eRows.Count; $i++) {
    $r = $eRows[$i]; $p = $eRows[$i - 1]
    $deltaOut = $r.MeatOut - $p.MeatOut
    if ($deltaOut -gt 0) {
        $eaters = @()
        for ($j = 0; $j -lt 4; $j++) {
            if ($r.Sat[$j].Sat -gt $p.Sat[$j].Sat) {
                $eaters += ($j + 1)
                $res = $r.Res[$j]; $cond = $r.Sat[$j]
                $inside = ($res.X -ge 20 -and $res.X -le 29 -and $res.Y -ge 20 -and $res.Y -le 29)
                $expGain = $(if ($j -eq 2) { 10 } else { 5 })
                $diffSat = $cond.Sat - $p.Sat[$j].Sat
                if ($diffSat -lt 1 -or $diffSat -gt $expGain -or (-not $inside) -or ($res.State -ne 'Idle' -and $res.State -ne 'Rest') -or $cond.EatCd -ne 4) { $eatAllOk = $false; $eatWhy = "tick=$($r.Tick) #$($j+1) from=$($p.Sat[$j].Sat) to=$($cond.Sat) expGain=$expGain state=$($res.State) pos=($($res.X),$($res.Y)) eatCd=$($cond.EatCd)" }
            }
        }
        if ($eaters.Count -ne $deltaOut) { $eatAllOk = $false; $eatWhy = "tick=$($r.Tick) deltaOut=$deltaOut eaters=$($eaters.Count)" }
        $eatEvents.Add([pscustomobject]@{ Tick = $r.Tick; Delta = $deltaOut; Eaters = $eaters; PrevOut = $p.MeatOut; Out = $r.MeatOut })
    }
}
Check ($eatEvents.Count -gt 0 -and $eatAllOk) "E2E[6a] 每次吃肉(meatOut增加)均发生在据点内 Idle/Rest 居民：非猎人每块+5、猎人2x+10、eatCd=4，食者数=meatOut增量；共 $($eatEvents.Count) 次进食tick" $eatWhy
$ev741 = $eatEvents | Where-Object { $_.Tick -eq 741 } | Select-Object -First 1
$p740 = $eRows[739]; $r741 = $eRows[740]
Check ($null -ne $ev741 -and $ev741.Delta -eq 3 -and ($ev741.Eaters -join ",") -eq "1,2,4" -and $p740.Sat[0].Sat -eq 80 -and $r741.Sat[0].Sat -eq 85 -and $r741.Sat[0].EatCd -eq 4 -and $r741.Res[0].State -eq 'Idle' -and $r741.Res[0].X -eq 24 -and $r741.Res[0].Y -eq 25 -and $r741.MeatIn -eq 4 -and $r741.MeatOut -eq 3 -and $r741.Meat -eq 1) "E2E[6b] 首次吃肉 tick741>triggeredTick720：猎人首趟交肉4入库同tick被据点内 Idle 的 #1/#2/#4 吃3块（#1 80->85、eatCd=4、Idle(24,25)），库存4-3=1" "t741 #1 $($p740.Sat[0].Sat)->$($r741.Sat[0].Sat) eatCd=$($r741.Sat[0].EatCd) state=$($r741.Res[0].State) ($($r741.Res[0].X),$($r741.Res[0].Y)) in/out=$($r741.MeatIn)/$($r741.MeatOut)"
$ev742 = $eatEvents | Where-Object { $_.Tick -eq 742 } | Select-Object -First 1
$p741 = $eRows[740]; $r742 = $eRows[741]
Check ($null -ne $ev742 -and $ev742.Delta -eq 1 -and ($ev742.Eaters -join ",") -eq "3" -and $p741.Sat[2].Sat -eq 79 -and $r742.Sat[2].Sat -eq 89 -and $r742.Sat[2].EatCd -eq 4 -and $r742.Res[2].State -eq 'Rest' -and $r742.Res[2].X -eq 26 -and $r742.Res[2].Y -eq 29 -and $r742.MeatIn -eq 4 -and $r742.MeatOut -eq 4 -and $r742.Meat -eq 0) "E2E[6c] tick742 猎人归巢 Rest 吃1块生肉：2x 恢复 #3 79->89（+10，eatCd=4，Rest(26,29)在据点内），库存1->0，累计交4=吃4" "t742 eaters=$($ev742.Eaters -join ',') delta=$($ev742.Delta) hunter=$($p741.Sat[2].Sat)->$($r742.Sat[2].Sat) state=$($r742.Res[2].State) ($($r742.Res[2].X),$($r742.Res[2].Y)) in/out=$($r742.MeatIn)/$($r742.MeatOut)"
$finalOut = Get-SummaryInt $eOut "累计吃肉"
Check ($finalOut -eq 4 -and $finalOut -eq $finalIn -and (Get-SummaryInt $eOut "肉类") -eq 0 -and $eRows[899].Meat -eq 0 -and $eRows[899].MeatIn -eq 4 -and $eRows[899].MeatOut -eq 4) "E2E[6d] 最终累计吃肉=$finalOut=累计交肉4；库存肉0（交肉全部被吃，守恒）" "in=$finalIn out=$finalOut stock=$(Get-SummaryInt $eOut '肉类')"

$dropRow = $null; $dropPrev = $null
for ($i = 720; $i -lt $eRows.Count; $i++) {
    if ($eRows[$i].Press[1] -lt $peak) { $dropRow = $eRows[$i]; $dropPrev = $eRows[$i - 1]; break }
}
$dropPrevOut = -1; $dropOutDelta = -1; $dropSatRise = 0
if ($null -ne $dropRow) {
    $dropPrevOut = $dropPrev.MeatOut
    $dropOutDelta = $dropRow.MeatOut - $dropPrev.MeatOut
    for ($j = 0; $j -lt 4; $j++) { if ($dropRow.Sat[$j].Sat -gt $dropPrev.Sat[$j].Sat) { $dropSatRise++ } }
}
Check ($null -ne $dropRow -and $dropRow.Tick -eq 741 -and $dropRow.Tick -gt $firstPressTick -and $dropRow.Press[1] -eq 16 -and $dropRow.HungerMeat -eq 16 -and $dropRow.ManualMeat -eq 0 -and $dropPrev.Press[1] -eq 100) "E2E[7a] 肉压从峰值回落：dropTick=$($dropRow.Tick)>triggeredTick，combined 100->16、hungerMeat 100->16、manual=0（首趟4肉入库同tick三人吃3块，剩余1块缺口 -> floor(1*100/6)=16）" "dropTick=$($dropRow.Tick) dropPressure=$($dropRow.Press[1]) prev=$($dropPrev.Press[1]) hunger=$($dropRow.HungerMeat)"
Check ($dropOutDelta -eq 3 -and $dropRow.MeatOut -eq 3 -and $dropPrevOut -eq 0 -and $dropSatRise -eq 3 -and $dropRow.MeatIn -eq 4) "E2E[7b] 回落同 tick 由吃肉触发：tick741 meatOut 0->3（+3）、meatIn 0->4、#1/#2/#4 三人饱食各上升80->85；进食降压与需求重算同 tick 生效，库存剩1" "prevOut=$dropPrevOut out=$($dropRow.MeatOut) delta=$dropOutDelta satRise=$dropSatRise"

$eFinal = $eRows[899]
$finalFp = Get-Fingerprint $eOut
$eFinalOk = ($eFinal.ManualMeat -eq 0 -and $eFinal.HungerMeat -eq 100 -and $eFinal.Press[1] -eq 100 -and $eFinal.Press[0] -eq 0 -and $eFinal.Press[2] -eq 0 -and $eFinal.Meat -eq 0 -and $eFinal.Wood -eq 0 -and $eFinal.Iron -eq 0 -and $eFinal.MeatIn -eq 4 -and $eFinal.MeatOut -eq 4 -and $eFinal.Hungry -eq 3 -and $eFinal.Ore -eq 6 -and $eFinal.Trees -eq 12)
Check $eFinalOk "E2E[终态] tick900 trace：manual0/hunger100/combined100（下一轮饥饿需求已再次拉起，压力未归零是规格）；木肉铁库存0；交4=吃4；上报饥饿3；矿脉6/树12未动" "t900 manual=$($eFinal.ManualMeat) hunger=$($eFinal.HungerMeat) combined=$($eFinal.Press[1]) stock=$($eFinal.Wood)/$($eFinal.Meat)/$($eFinal.Iron) in/out=$($eFinal.MeatIn)/$($eFinal.MeatOut) hungry=$($eFinal.Hungry)"
Check ((Get-SummaryInt $eOut "手动肉压") -eq 0 -and (Get-SummaryInt $eOut "饥饿肉压") -eq 100 -and (Get-SummaryInt $eOut "肉类压力") -eq 100 -and (Get-SummaryInt $eOut "肉类") -eq 0 -and (Get-SummaryInt $eOut "目标肉类") -eq 0 -and (Get-SummaryInt $eOut "肉类缺口") -eq 0 -and (Get-SummaryInt $eOut "累计交肉") -eq 4 -and (Get-SummaryInt $eOut "累计吃肉") -eq 4 -and (Get-SummaryInt $eOut "木材") -eq 0 -and (Get-SummaryInt $eOut "铁矿") -eq 0) "E2E[终态] 摘要：manual0/hunger100/combined100、库存0/目标0/缺口0（肉缺口按目标0）；累计交肉4=累计吃肉4；木/铁库存0"
Check ((Get-SummaryInt $eOut "上报饥饿") -eq 3 -and (Get-SummaryInt $eOut "上报虚弱") -eq 0 -and (Get-SummaryInt $eOut "上报饥饿态") -eq 0 -and $eFinal.Weak -eq 0 -and $eFinal.Starving -eq 0 -and $eFinal.Sat[0].Weak -eq 0 -and $eFinal.Sat[1].Weak -eq 0 -and $eFinal.Sat[2].Weak -eq 0 -and $eFinal.Sat[3].Weak -eq 0 -and $eFinal.Sat[0].Starving -eq 0 -and $eFinal.Sat[1].Starving -eq 0 -and $eFinal.Sat[2].Starving -eq 0 -and $eFinal.Sat[3].Starving -eq 0) "E2E[终态] 上报饥饿3、上报虚弱0、上报饥饿态0；tick900 四居民 weak/starving 元数据均0（R7 默认种子7狩猎补给及时：全员 Healthy，三态同局均未进 Weakened/Starving）" "hungry=$($eFinal.Hungry) reportedWeak=$(Get-SummaryInt $eOut '上报虚弱') reportedStarving=$(Get-SummaryInt $eOut '上报饥饿态')"
$eCards = @(Get-ResidentCards $eOut)
$eCardsOk = ($eCards.Count -eq 4)
if ($eCardsOk) {
    $eCardsOk = ($eCards[0].Satiety -eq 80 -and $eCards[1].Satiety -eq 80 -and $eCards[2].Satiety -eq 84 -and $eCards[3].Satiety -eq 80) -and ($eCards[0].Hp -eq 100 -and $eCards[1].Hp -eq 100 -and $eCards[2].Hp -eq 100 -and $eCards[3].Hp -eq 100) -and (-not $eCards[0].Weak -and -not $eCards[1].Weak -and -not $eCards[2].Weak -and -not $eCards[3].Weak) -and ($eCards[2].Job -eq '猎人' -and $eCards[2].State -eq 'Work' -and $eCards[2].Carry -eq 'None' -and $eCards[2].Inside -eq $true) -and ($eCards[0].State -eq 'Idle' -and $eCards[1].State -eq 'Idle' -and $eCards[3].State -eq 'Idle')
}
Check $eCardsOk "E2E[终态] 居民摘要（R7）：猎人#3 交肉4/吃1补给后曾归巢补给，tick899 再被下一轮饥饿需求拉起为据点内 Work (25,29) 饱食84/血量100健康；#1/#2/#4 在巢 Idle；饱食 80/80/84/80、血量均100、虚弱均否" "cards=$(($eCards | ForEach-Object { "#$($_.Index) $($_.State) ($($_.X),$($_.Y)) $($_.Carry) sat$($_.Satiety) hp$($_.Hp) weak$($_.Weak)" }) -join ' | ')"
Check ($eRows[899].Res[2].State -eq 'Work' -and $eRows[899].Res[2].Carry -eq 'None' -and $eRows[899].Res[2].CarryN -eq 0 -and $eRows[899].Res[2].CarryCap -eq 6 -and $eRows[899].Sat[2].Sat -eq 84 -and $eRows[899].Sat[2].Hp -eq 100) "E2E[终态] trace 末行猎人 #3：R7 实测已再次接到饥饿催单离巢 Work(25,29)、背 None 0/6、sat84/hp100/weak0；与摘要一致" "t900 #3 $($eFinal.Res[2].State) ($($eFinal.Res[2].X),$($eFinal.Res[2].Y)) $($eFinal.Res[2].Carry) $($eFinal.Res[2].CarryN)/$($eFinal.Res[2].CarryCap) sat=$($eFinal.Sat[2].Sat) hp=$($eFinal.Sat[2].Hp)"
$eFinalExpected = "20b3fe8b9b1e0a1b"
Check ($finalFp -eq $eFinalExpected -and $finalFp -eq $eFinal.Hash -and $finalFp -eq $lf1) "E2E[终态] 最终状态指纹=$finalFp（实测 seed7 无输入900tick = $eFinalExpected，与长程确定性一致）" "summary=$finalFp trace=$($eFinal.Hash) long=$lf1"
Test-V4Ledger $eOut "闭环E2E600终态"

# ===========================================================================
Write-Section "9. v4 生理三态 E2E（一）：seed7 100x50 重负载 '123' 到 tick7000 猎人 Weakened 不扣血仍工作（亮黄 [虚弱]）与 --color 分色"
# ===========================================================================
$s2Trace = Run-Game @("--seed","7","--width","100","--height","50","--frames","700","--speed","10","--turbo","--plain","--view","10x6","--trace","1","--script",$weakScript)
$s2Out = $s2Trace.StdOut
$s2Rows = @(Parse-Trace $s2Trace.StdErr)
Check ($s2Trace.ExitCode -eq 0 -and (Get-Fingerprint $s2Out) -eq "a551011ed76c7319") "三态重负载 7000 tick 确定性（100x50）：退出码0，指纹=a551011ed76c7319" (Get-Fingerprint $s2Out)
Test-V4Ledger $s2Out "三态重负载7000"
Check ((Get-SummaryInt $s2Out "累计交肉") -eq 252 -and (Get-SummaryInt $s2Out "累计吃肉") -eq 252 -and (Get-SummaryInt $s2Out "肉类") -eq 0 -and (Get-SummaryInt $s2Out "饥饿肉压") -eq 100 -and (Get-SummaryInt $s2Out "手动肉压") -eq 100 -and (Get-SummaryInt $s2Out "肉类压力") -eq 100) "三态重负载7000 tick 摘要：交肉252=吃肉252库存0；手动+饥饿肉压封顶100"
$s2Cards = @(Get-ResidentCards $s2Out)
Check ($s2Cards.Count -eq 4 -and $s2Cards[0].Job -eq '伐木工' -and $s2Cards[1].Job -eq '工匠' -and $s2Cards[2].Job -eq '猎人' -and $s2Cards[3].Job -eq '矿工' -and $s2Cards[2].Weak -and (-not $s2Cards[2].Starving) -and $s2Cards[2].Hp -eq 100 -and $s2Cards[2].State -eq 'Work') "三态重负载7000 tick 居民：#1 伐木工/#2 工匠/#4 矿工 Healthy，#3 猎人 Work 虚弱 Weakened hp100 不扣血"
Check ($s2Rows.Count -eq 700 -and $s2Rows[0].Tick -eq 10 -and $s2Rows[699].Tick -eq 7000) "三态重负载7000 tick --trace 1：700 行" "rows=$($s2Rows.Count)"
Test-TraceInvariants $s2Rows "三态重负载7000"
$s2HunterHpOk = $true; $s2HunterNeverStarving = $true; $s2HunterWeakRows = 0; $s2HunterWorkAfterWeak = 0
foreach ($r in $s2Rows) {
    $h = $r.Sat[2]
    if ($h.Hp -ne 100) { $s2HunterHpOk = $false }
    if ($h.Starving -ne 0) { $s2HunterNeverStarving = $false }
    if ($h.Weak -eq 1) {
        $s2HunterWeakRows++
        if ($r.Res[2].State -eq 'Work') { $s2HunterWorkAfterWeak++ }
    }
}
Check ($s2HunterHpOk -and $s2HunterNeverStarving -and $s2HunterWeakRows -ge 1 -and $s2HunterWorkAfterWeak -ge 1) "三态 trace 全 700 行：猎人 #3 hp 恒 100、永不 Starving，Weakened 采样 $s2HunterWeakRows 次且虚弱期间仍 Work($s2HunterWorkAfterWeak 次)" "weakRows=$s2HunterWeakRows workRows=$s2HunterWorkAfterWeak"

$s2Color = Run-Game @("--seed","7","--width","100","--height","50","--frames","700","--speed","10","--turbo","--color","--view","50x50","--script",$weakScript)
$cfS2 = @(Get-LastAnsiFrame $s2Color.StdOut 52)
$pfS2 = @($cfS2 | ForEach-Object { Get-PlainAnsi $_ })
$s2Same = ($cfS2.Count -eq 52 -and $pfS2.Count -eq 52)
if ($s2Same) { for ($i = 0; $i -lt 52; $i++) { if ($pfS2[$i] -ne $wf[$i]) { $s2Same = $false; break } } }
Check ($s2Color.ExitCode -eq 0 -and $s2Same) "三态重负载7000 tick --color 最终帧：去 ANSI 后与 --plain 52 行逐行相同"
$s2HunterStatusCol = Get-AnsiColorAt $cfS2[35] 103
$s2HunterHeldCol = Get-AnsiColorAt $cfS2[36] 103
Check ($s2HunterStatusCol -eq '93' -and $s2HunterHeldCol -eq '93' -and (Get-AnsiColorAt $cfS2[32] 103) -eq '97' -and (Get-AnsiColorAt $cfS2[34] 103) -eq '97' -and (Get-AnsiColorAt $cfS2[38] 103) -eq '97') "三态重负载7000 tick --color：Weakened 猎人 #3 右栏两行 BrightYellow(93)，Healthy #1/#2/#4 手持行 BrightWhite(97)" "hunter=$s2HunterStatusCol/$s2HunterHeldCol"

# ===========================================================================
Write-Section "10. 长程 8790 tick 确定性与守恒（100x50 重负载 '123'）"
# ===========================================================================
$triScript = "123" * 2930
$triPlain = Run-Game @("--seed","7","--width","100","--height","50","--frames","879","--speed","10","--turbo","--plain","--view","50x50","--trace","10","--script",$triScript)
$triOut = $triPlain.StdOut
$triRows = @(Parse-Trace $triPlain.StdErr)
Check ($triPlain.ExitCode -eq 0 -and (Get-Fingerprint $triOut) -eq "5cda7cbf833a4fc4" -and (Get-SummaryInt $triOut "经过 tick") -eq 8790) "重负载 8790 tick 确定性（100x50）：退出码0，经过 tick=8790，指纹=5cda7cbf833a4fc4" (Get-Fingerprint $triOut)
Test-V4Ledger $triOut "重负载8790"
Test-TraceInvariants $triRows "重负载8790"
$triF = Get-LastFrame $triOut 52
Test-FrameShape $triF 50 50 "重负载8790最终帧"

# ===========================================================================
Write-Section "11. Round 2 农业全链路 E2E：seed7 --farmers 1（新默认 4 元老已含 1 工匠），按 4 规划 -> 自动催木 -> 工匠施工 -> 农民播种/收获/交麦/吃麦"
# ===========================================================================
$agriScript = "4" + ("." * 2999)
$agriPlan = Run-Game @("--seed","7","--farmers","1","--script","4","--frames","1","--speed","1","--turbo","--plain","--view","10x6")
$agriPlanOut = $agriPlan.StdOut
Check ($agriPlan.ExitCode -eq 0 -and (Get-SummaryInt $agriPlanOut "经过 tick") -eq 1 -and (Get-SummaryInt $agriPlanOut "手动注入") -eq 0 -and (Get-SummaryInt $agriPlanOut "手动木压") -eq 0 -and (Get-SummaryInt $agriPlanOut "自动木压") -eq 100 -and (Get-SummaryInt $agriPlanOut "木头压力") -eq 100 -and (Get-SummaryInt $agriPlanOut "计划需木") -eq 6) "农业规划 tick1：仅按键4 -> 手动注入0/自动木压100/计划需木6"
$agriLong10 = Run-Game @("--seed","7","--farmers","1","--script",$agriScript,"--frames","300","--speed","10","--turbo","--plain","--view","10x6")
$agriLong50 = Run-Game @("--seed","7","--farmers","1","--script",$agriScript,"--frames","300","--speed","10","--turbo","--plain","--view","50x50")
$agOut = $agriLong10.StdOut
$agOut50 = $agriLong50.StdOut
$agFp10 = Get-Fingerprint $agOut
$agFp50 = Get-Fingerprint $agOut50
$agriFinalFp = "95664d5a6c25d0da"
Check ($agriLong10.ExitCode -eq 0 -and $agriLong50.ExitCode -eq 0 -and (Get-SummaryInt $agOut "经过 tick") -eq 3000 -and $agFp10 -eq $agriFinalFp -and $agFp50 -eq $agriFinalFp) "农业 3000 tick 无手动输入确定性：10x6 与 50x50 状态指纹均=$agriFinalFp（与 verify AgriHarness 一致）" "fp=$agFp10/$agFp50"
$agriWoodIn = Get-SummaryInt $agOut "累计交木"
$agriWoodUsed = Get-SummaryInt $agOut "累计耗木"
$agriWheatIn = Get-SummaryInt $agOut "累计交麦"
$agriWheatOut = Get-SummaryInt $agOut "累计吃麦"
$agriWheat = Get-SummaryInt $agOut "小麦"
$agriHarvest = Get-SummaryInt $agOut "累计收获"
$agriSown = Get-SummaryInt $agOut "累计播种"
Check ($agriWoodIn -eq 6 -and $agriWoodUsed -eq 6 -and (Get-SummaryInt $agOut "木材") -eq 0 -and (Get-SummaryInt $agOut "农场完工") -eq 1 -and (Get-SummaryInt $agOut "累计完工") -eq 1) "农业 3000 tick 建造守恒：交木6=耗木6余0，农场完工1"
Check ($agriSown -eq 216 -and $agriHarvest -eq 214 -and $agriWheatIn -eq 633 -and $agriWheatOut -eq 158 -and $agriWheat -eq 475 -and ($agriWheatIn - $agriWheatOut) -eq $agriWheat) "农业 3000 tick 小麦闭环：播种216/收获214/交麦633/吃麦158/库存475"
$agCards = @(Get-ResidentCards $agOut)
Check ($agCards.Count -eq 5 -and $agCards[0].Job -eq '伐木工' -and $agCards[1].Job -eq '工匠' -and $agCards[2].Job -eq '猎人' -and $agCards[3].Job -eq '矿工' -and $agCards[4].Job -eq '农民') "农业 3000 tick 5 人阵容：#1 伐木工 #2 工匠 #3 猎人 #4 矿工 #5 农民，全员 Healthy"
$agriF = Get-LastFrame $agOut50 52
Test-FrameShape $agriF 50 50 "农业3000最终帧"

# ===========================================================================
Write-Section "12. 自主演化经济 E2E + build.ps1 -Help：seed7 --auto-economy 零按键 3000 tick（初始 4 元老锁职 + 每 100 tick 外生增口 + 禁增猎人 + 自主建农场 + 动态转职）"
# ===========================================================================
$r3Script = "." * 3000
$r3Small = Run-Game @("--seed","7","--auto-economy","--script",$r3Script,"--frames","300","--speed","10","--turbo","--plain","--view","10x6")
$r3Out = $r3Small.StdOut
$r3View = Run-Game @("--seed","7","--auto-economy","--script",$r3Script,"--frames","300","--speed","10","--turbo","--plain","--view","50x50")
$r3ViewOut = $r3View.StdOut
$r3Fp = Get-Fingerprint $r3Out
$r3ViewFp = Get-Fingerprint $r3ViewOut
$r3ExpectedFp = "a2e28454fa0d66ad"
Check ($r3Small.ExitCode -eq 0 -and $r3View.ExitCode -eq 0 -and (Get-SummaryInt $r3Out "经过 tick") -eq 3000 -and $r3Fp -eq $r3ExpectedFp -and $r3ViewFp -eq $r3ExpectedFp) "自主演化 3000 tick 确定性：--auto-economy 零按键双视图（10x6/50x50）状态指纹均为 $r3ExpectedFp" "fp=$r3Fp/$r3ViewFp"

$r3Grown = Get-SummaryInt $r3Out "自然增口"
$r3Reassign = Get-SummaryInt $r3Out "动态转职"
$r3Interval = Get-SummaryInt $r3Out "增长周期"
$r3AutoFarms = Get-SummaryInt $r3Out "自动建农场数"
$r3FarmsDone = Get-SummaryInt $r3Out "农场完工"
$r3WheatIn = Get-SummaryInt $r3Out "累计交麦"
$r3WheatOut = Get-SummaryInt $r3Out "累计吃麦"
$r3Wheat = Get-SummaryInt $r3Out "小麦"
Check ($r3Interval -eq 100 -and $r3Grown -eq 30 -and $r3Reassign -ge 1 -and $r3AutoFarms -ge 1 -and $r3FarmsDone -ge 1 -and (Get-SummaryInt $r3Out "手动注入") -eq 0) "自主演化核心指标：增长周期100、自然增口30、动态转职$r3Reassign>=1、自主建农场$r3AutoFarms>=1、农场完工$r3FarmsDone>=1、手动注入0" "interval=$r3Interval grown=$r3Grown reassign=$r3Reassign farms=$r3AutoFarms/$r3FarmsDone"
Check ($r3WheatIn -gt 0 -and $r3WheatOut -gt 0 -and ($r3WheatIn - $r3WheatOut) -eq $r3Wheat) "自主演化农业粮食闭环：交麦$r3WheatIn - 吃麦$r3WheatOut = 小麦库存$r3Wheat"

$r3Cards = @(Get-ResidentCards $r3Out)
$r3HunterCount = (@($r3Cards | Where-Object { $_.Job -eq '猎人' })).Count
$r3FoundersOk = ($r3Cards.Count -eq 34 -and $r3Cards[0].Job -eq '伐木工' -and $r3Cards[1].Job -eq '工匠' -and $r3Cards[2].Job -eq '猎人' -and $r3Cards[3].Job -eq '矿工')
Check ($r3FoundersOk -and $r3HunterCount -eq 1) "自主演化人口与锁职：3000 tick 总人口 4+30=34；初始 4 元老(#1伐木/#2工匠/#3猎人/#4矿工)锁职不动；全图猎人严格恒为 1（绝不分配新猎人）" "cards=$($r3Cards.Count) hunters=$r3HunterCount"

$r3F10 = Get-LastFrame $r3Out 8
Test-FrameShape $r3F10 10 6 "自主演化3000紧凑10x6最终帧"
$r3F = Get-LastFrame $r3ViewOut 52
Test-FrameShape $r3F 50 50 "自主演化3000最终帧"
$r3Rt = Get-RightText $r3F 50 50
Check (($r3Rt.IndexOf("[自主经济]") -ge 0) -and ($r3Rt.IndexOf("增口") -ge 0) -and ($r3Rt.IndexOf("[第三层 个体层] 34 名王国实体") -ge 0)) "自主演化最终帧紧凑右栏：展示 [自主经济] 增口倒计时 与 34 名王国实体摘要"

$r3Help = Run-Game @("--help")
Check ($r3Help.ExitCode -eq 0 -and $r3Help.StdOut -match "--auto-economy" -and $r3Help.StdOut -match "100 tick") "CLI --help：列出 --auto-economy 与每 100 tick 增口/动态转职说明"
$buildHelpOut = (& (Join-Path $root "build.ps1") -Help 6>&1 | Out-String)
Check ($LASTEXITCODE -eq 0 -and $buildHelpOut -match "-AutoEconomy" -and $buildHelpOut -match "-Help" -and $buildHelpOut -match "初始 4 位创世元老" -and $buildHelpOut -match "每 100 tick") "build.ps1 -Help：退出码0，清晰展示启动命令、初始 4 元老、每 100 tick 增口与动态转职功能总览"
$r3VerifyNeedles = @("GATE:v5ThreeGroupCompressionPass", "GATE:v5NewbornCivilianPass", "GATE:v5EquipCostAndDismissPass", "GATE:v5EqualMortalityCleanupPass", "GATE:v5No48CapPass", "GATE:v5HouseBuildAndStackPass", "GATE:v5HomelessOrderAndCurePass", "GATE:v5NewRewardAndBottlenecksPass", "GATE:v5VictoryAndDeterminismPass", "GATE:v5HouseRenderGlyphsPass")
$r3VerifyMiss = @($r3VerifyNeedles | Where-Object { $vr.StdOut.IndexOf($_) -lt 0 })
Check ($r3VerifyMiss.Count -eq 0 -and $vr.ExitCode -eq 0 -and $vTotal -ge 1465 -and $vFail -eq 0) "verify 输出覆盖全部十项 v5 门控，断言数=$vTotal 且失败 0" ($r3VerifyMiss -join " , ")

# ===========================================================================
Write-Section "13. v5 Step 2 E2E：seed7 --auto-economy 12000 tick 零手动输入 -> 自主规划/建造 1x1 住房（H/h/+ 字形）、无家可归 0、R=(N-N_dying)/400、摘要与 HUD 一致"
# ===========================================================================
$v5Script = "." * 12000
$v5Long = Run-Game @("--seed","7","--auto-economy","--script",$v5Script,"--frames","120","--speed","100","--turbo","--plain","--view","50x50")
$v5Out = $v5Long.StdOut
Check ($v5Long.ExitCode -eq 0 -and $v5Long.StdErr -eq "" -and (Get-SummaryInt $v5Out "经过 tick") -eq 12000) "v5 住房 12000 tick：退出码0、stderr 为空、经过 tick=12000" "exit=$($v5Long.ExitCode) tick=$(Get-SummaryInt $v5Out '经过 tick')"
Check ($v5Out -match "奖励分\s*:\s*0\.3100 \(124/400\)" -and $v5Out -match "住房容量\s*:\s*124/184" -and $v5Out -match "住房状态\s*:\s*规划4 施工0 完工28 \(自动规划32 累计完工28\)") "v5 住房摘要：R=0.3100 (124/400)、容量 124/184（100+28*3）、规划4/施工0/完工28、累计自动规划32/完工28"
Check ($v5Out -match "三群体\s*:\s*居民108 工作16 士兵0 \| 饿死0 无房死0" -and $v5Out -match "手动注入\s*:\s*0 次" -and $v5Out -match "撤回居民\s*:\s*1" -and $v5Out -match "装备耗木\s*:\s*20" -and $v5Out -match "装备耗铁\s*:\s*11") "v5 住房期三群体/死亡/装备账本：108+16+0=124、饿死0/无房死0、手动注入0、撤回1、装备耗木20/铁11"
$v5FramesSeen = ([regex]::Matches($v5Out, "(?m)^\+- TANK KINGDOM")).Count
Check ($v5FramesSeen -eq 120) "v5 住房 12000 tick：--frames 120 / --speed 100 恰好输出 120 帧" "frames=$v5FramesSeen"
$v5F = Get-LastFrame $v5Out 52
Test-FrameShape $v5F 50 50 "v5住房12000最终帧"
$v5Rt = Get-RightText $v5F 50 50
Check ($v5Rt.IndexOf("[自主经济] R=0.310 (124/400)") -ge 0 -and $v5Rt.IndexOf("住房 124/184 (完28 施0 规4) | 无房0") -ge 0) "v5 住房 HUD：右栏显示 [自主经济] R=0.310 (124/400) 与 住房 124/184 (完28 施0 规4) | 无房0"
$sawHouseBuild = $false; $sawHousePlan = $false
foreach ($ln in ($v5Out -split "\r?\n")) {
    if ($ln.StartsWith("|") -and $ln.Length -ge 102) {
        $lm = $ln.Substring(0, 102)
        if ($lm.IndexOf("h") -ge 0) { $sawHouseBuild = $true }
        if ($lm.IndexOf("+") -ge 0) { $sawHousePlan = $true }
    }
}
Check ($sawHouseBuild -and $sawHousePlan) "v5 住房渲染：12000 tick 自主演化过程中左栏地图实际出现 h（在建）与 +（规划）1x1 字形；完工空房 H 字形由 verify GATE:v5HouseRenderGlyphsPass 专项覆盖（实景中完工房多被居民 o 覆盖）" "h=$sawHouseBuild +=$sawHousePlan"
Check ((Get-Fingerprint $v5Out) -eq "02888b35ffa9394d") "v5 住房 12000 tick 确定性锚点：状态指纹=02888b35ffa9394d" (Get-Fingerprint $v5Out)

# ===========================================================================
Write-Host ([Environment]::NewLine + "===== 端到端回归结果 =====") -ForegroundColor Cyan
$total = $script:pass + $script:fail
if ($script:fail -eq 0) {
    Write-Host "通过 $($script:pass) / $total 项，失败 0 项" -ForegroundColor Green
    Write-Host "全部通过" -ForegroundColor Green
    exit 0
} else {
    Write-Host "通过 $($script:pass) / $total 项，失败 $($script:fail) 项" -ForegroundColor Red
    exit 1
}
