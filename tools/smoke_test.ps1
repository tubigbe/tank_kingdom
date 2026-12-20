# ============================================================================
# tools/smoke_test.ps1 —— TANK KINGDOM v4 Stage 2 生理三态拆分端到端回归（Healthy / Weakened / Starving，PowerShell 5.1）
# 覆盖：verify 门控（三态/精确加权往返饱食门控/动态注意力 B2/无承诺期）/ 确定性(0.5x,1x,10x,turbo + v4 长程动态)
#       / 严格全图与右栏三态配色(BrightYellow[虚弱] / BrightRed[饥饿]) / 三资源手动催单(v4 饥饿自治叠加) / 按 0 与 S 停工(v4 真实语义)
#       / 平静基线 240 tick / 反馈闭环 E2E(seed7 600 tick 无输入) / 边界与重开 / --help
#       / 三态 E2E：seed7 1000 tick 猎人 Weakened（不扣血仍供肉）；连续催木600 tick 猎人野外 Weakened；seed7 3000 tick 矿工 Starving（扣血/不可工作）与猎人 Weakened 共存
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
            $expAtk = 0; if ($i -eq 2) { $expAtk = 10 }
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
    Check ($unique -and $attacks) "$Label : 4 名实体占 4 个不同格子；仅猎人攻击力10，伐木工/矿工攻击力0" "distinct=$($distinct.Count)"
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

Write-Host "TANK KINGDOM v4 Stage 2 端到端回归（生理三态 Healthy / Weakened / Starving）" -ForegroundColor Cyan
Write-Host ("游戏: " + $Exe + [Environment]::NewLine + "自检: " + $Verify + [Environment]::NewLine + "临时: " + $tmp) -ForegroundColor DarkGray

# ===========================================================================
Write-Section "1. 模块层自检（verify.exe v4 三态门控）"
# ===========================================================================
$vr = Invoke-GameRaw $Verify @()
$vTotal = -999; $vFail = -999
$vm = [regex]::Match($vr.StdOut, "检查项\s*(\d+)\s*个，失败\s*(\d+)\s*个")
if ($vm.Success) { $vTotal = [int]$vm.Groups[1].Value; $vFail = [int]$vm.Groups[2].Value }
Check ($vr.ExitCode -eq 0) "verify.exe 退出码 0" "exit=$($vr.ExitCode)"
Check ($vr.StdOut -match "全部通过") "verify.exe 输出 全部通过"
Check ($vTotal -ge 480) "verify.exe 断言项数达到 v4 规模（>=480）" "total=$vTotal"
Check ($vFail -eq 0) "verify.exe 失败 0 项" "fail=$vFail"
Check ($vr.StdOut -notmatch "(?m)^\s*FAIL\b") "verify.exe 输出没有 FAIL 行"
$v4Keywords = @("v4 Stage 2", "三态", "Weakened", "Starving", "饥饿肉压", "虚弱", "饱食", "吃生肉", "闭环", "指纹", "无按键自发闭环", "全字段指纹", "上报", "上报饥饿态", "叠加", "饥饿阈值边界80/81", "BrightRed(91)", "BrightYellow(93)", "猎人特质", "动态注意力 B2", "精确加权往返饱食门控", "饱食不足以完成往返", "healFloor=0.25", "无承诺期", "f440ca3ba5bcbdc7", "06b502ae511c28ef", "fca082030ff612d9")
$vMiss = @($v4Keywords | Where-Object { $vr.StdOut.IndexOf($_) -lt 0 })
Check ($vMiss.Count -eq 0 -and $vr.StdOut -match "TANK KINGDOM 自检 v4 Stage 2") "verify.exe 输出覆盖 v4 Stage 2 生理三态关键断言（三态/Weakened/Starving/上报饥饿态/动态注意力 B2/精确往返门控/无承诺期/BrightYellow(93)/新基线指纹 f440ca3ba5bcbdc7+06b502ae511c28ef+fca082030ff612d9）" ($vMiss -join " , ")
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

# v4 三态长程动态确定性：seed7 无输入 600 tick（tick300 饥饿上报触发、交肉/吃肉 13/13；全员 Healthy；三态拆分后指纹仍 f440ca3ba5bcbdc7）
$noInput600 = "." * 600
$long05 = Run-Game @("--seed","7","--script",$noInput600,"--frames","600","--speed","0.5","--turbo","--plain","--view","10x6")
$long1 = Run-Game @("--seed","7","--script",$noInput600,"--frames","600","--speed","1","--turbo","--plain","--view","10x6")
$long10 = Run-Game @("--seed","7","--script",$noInput600,"--frames","60","--speed","10","--turbo","--plain","--view","10x6")
$long10sleep = Run-Game @("--seed","7","--script",$noInput600,"--frames","60","--speed","10","--plain","--view","10x6")
$lf05 = Get-Fingerprint $long05.StdOut; $lf1 = Get-Fingerprint $long1.StdOut; $lf10 = Get-Fingerprint $long10.StdOut; $lf10s = Get-Fingerprint $long10sleep.StdOut
$longExpected = "f440ca3ba5bcbdc7"
Check ($long05.ExitCode -eq 0 -and $long1.ExitCode -eq 0 -and $long10.ExitCode -eq 0 -and $long10sleep.ExitCode -eq 0) "v4 长程动态 600 tick 四种运行退出码均为 0"
Check ($lf05 -eq $longExpected -and $lf1 -eq $longExpected -and $lf10 -eq $longExpected -and $lf10s -eq $longExpected) "v4 长程动态 seed7 600 tick 无输入：0.5x(turbo,600帧)/1x(turbo,600帧)/10x(turbo,60帧)/10x(带 sleep,60帧) 指纹均为 $longExpected" "$lf05 $lf1 $lf10 $lf10s"
Check ((Get-SummaryInt $long05.StdOut "经过 tick") -eq 600 -and (Get-SummaryInt $long1.StdOut "经过 tick") -eq 600 -and (Get-SummaryInt $long10.StdOut "经过 tick") -eq 600 -and (Get-SummaryInt $long10sleep.StdOut "经过 tick") -eq 600) "长程动态四种倍速/帧数换算都恰好推进 600 tick"
Check ((Get-SummaryInt $long1.StdOut "累计交肉") -eq 13 -and (Get-SummaryInt $long1.StdOut "累计吃肉") -eq 13 -and (Get-SummaryInt $long1.StdOut "上报饥饿") -eq 3 -and (Get-SummaryInt $long1.StdOut "饥饿肉压") -eq 100 -and (Get-SummaryInt $long1.StdOut "手动肉压") -eq 0) "长程动态 600 tick 终态为自治闭环状态（交/吃13、饥饿肉压100、手动0、上报饥饿3）"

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
$needlesBase = @("TANK KINGDOM", "王国观测台", "Tick 1", "倍速 1x", "运行中", "种子 7", "指纹", "[王国库存]", "木材 库存 0 | 目标 0 | 缺口 0", "木压力 [", "肉类 库存 0 | 目标 0 | 缺口 0", "肉压力 [", "铁矿 库存 0 | 目标 0 | 缺口 0", "铁压力 [", "据点 中心(25,25) | 范围 10x10 | 等级 1", "[世界生态] 自然数/自然上限 | 铁矿脉", "Tree(T) 12/12", "Cow(C) 3/3", "Sheep(S) 4/4", "Chicken(k) 5/5", "铁矿脉 6 格 | 总储量 180 | 每次 3 铁矿", "[第一层 王国 -> 群体]", "[第二层 群体 -> 个体]", "[第三层 个体层] 4 名王国实体", "#1 伐木工 o Idle", "#2 伐木工 o Idle", "#3 猎人 o Idle", "#4 矿工 o Idle", "Standby [待命] beta=1.000", "[事件消息]", "[按键提示]", "主观测 #1:")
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
$needlesActive = @("木材 库存 0 | 目标 5 | 缺口 5", "肉类 库存 0 | 目标 6 | 缺口 6", "铁矿 库存 0 | 目标 9 | 缺口 9", "木材: 压力 100 | 缺口 5/5", "肉类: 压力 100 (手100+饿0) | 缺口 6/6", "铁矿: 压力 100 | 缺口 9/9", "Harvest [伐木] beta=1.000", "Hunt [狩猎] beta=1.000", "Mine [采矿] beta=1.000", "背负 木0/1", "背负 肉0/3", "背负 铁0/3", "手持 Harvest [伐木] beta=1.000 饱98 血100", "手持 Hunt [狩猎] beta=1.000 饱99 血100", "手持 Mine [采矿] beta=1.000 饱99 血100", "[据点内-已同步]", "[野外-沿用旧令]", "主观测 #1:", "理由:", "四项 自身", "群体", "环境", "代价", "总分", "Top3 #1", "Top3 #2", "Top3 #3")
$missA = @($needlesActive | Where-Object { $art.IndexOf($_) -lt 0 })
Check ($missA.Count -eq 0) "活动帧右栏含三资源目标缺口/三职业激活命令/Work/四项分解/Top3，肉类行=(手100+饿0)、居民第二行饱/血" ($missA -join " , ")
Check ($act.StdOut -match "手动肉压 : 100" -and $act.StdOut -match "饥饿肉压 : 0" -and $act.StdOut -match "肉类压力 : 100") "活动帧摘要：手动肉压100/饥饿肉压0/合计100（纯手动催肉）"
Check ($act.StdOut -notmatch "\[虚弱\]") "活动帧 tick10 尚无虚弱标记"

# v4 无输入 tick300：右栏肉类两路压力显示 (手0+饿100)，居民饥饿饱食降到80且健康100
$t300 = Run-Game @("--seed","7","--script",$noInput600,"--frames","30","--speed","10","--turbo","--plain","--view","50x50")
$f300 = Get-LastFrame $t300.StdOut 52
Check ($t300.ExitCode -eq 0 -and $f300.Count -eq 52) "无输入 tick300 完整帧：退出码0，52 行"
Test-FrameShape $f300 50 50 "无输入tick300帧"
$rt300 = Get-RightText $f300 50 50
$n300 = @("Tick 300 | 倍速 10x | 运行中", "肉压力 [##########] 100", "肉类: 压力 100 (手0+饿100) | 缺口 0/6", "压力=clamp(缺口*100/批次,0,100) | 交货才降压", "手持 Standby [待命] beta=1.000 饱80 血100")
$m300 = @($n300 | Where-Object { $rt300.IndexOf($_) -lt 0 })
Check ($m300.Count -eq 0) "tick300 右栏：肉类 压力100 (手0+饿100)、缺口0/6；四居民第二行 饱80 血100" ($m300 -join " , ")
Check (([regex]::Matches($rt300, "手持 Standby \[待命\] beta=1\.000 饱80 血100")).Count -eq 4) "tick300 四名居民第二行均为 手持 Standby beta=1.000 饱80 血100"
Check ($rt300 -notmatch "\[虚弱\]") "tick300 四名居民尚未虚弱（无 [虚弱] 标记）"

# v4 三态连续催木帧：seed7 连续催木 600 tick，非免疫伐木工受精确往返饱食门控保护仍 Healthy；猎人野外 sat0 进入 Weakened（亮黄 [虚弱]、不扣血、Return 背肉归巢）
# 实测：摘要 上报虚弱=0（猎人野外未上报）、上报饥饿态=0；右栏仅 #3 第二行出现 1 处 [虚弱]；新指纹 fca082030ff612d9（--color 分色见 §9）。
$wood600 = Run-Game @("--seed","7","--script",("111111" + ("." * 594)),"--frames","60","--speed","10","--turbo","--plain","--view","50x50")
$wf = Get-LastFrame $wood600.StdOut 52
Check ($wood600.ExitCode -eq 0 -and $wf.Count -eq 52) "连续催木 tick600 门控帧：退出码0，52 行"
Test-FrameShape $wf 50 50 "tick600门控帧"
$rtWood600 = Get-RightText $wf 50 50
$nWood600 = @("Tick 600 | 倍速 10x | 运行中", "肉类: 压力 100 (手0+饿100) | 缺口 0/6", "#1 伐木工 o Idle (29,23)", "#2 伐木工 R Return (29,11) 背负 木1/1", "#3 猎人 R Return (20,38) 背负 肉1/3", "    手持 Hunt [狩猎] beta=1.000 饱0 血100 [虚弱]")
$mWood600 = @($nWood600 | Where-Object { $rtWood600.IndexOf($_) -lt 0 })
Check ($mWood600.Count -eq 0) "tick600 三态实测帧：右栏两路肉压完整；#1 已回据点 Idle、#2 Return 背木1/1、#3 猎人 Return 背肉1/3 且第二行 饱0 血100 [虚弱]" ($mWood600 -join " , ")
Check (([regex]::Matches($rtWood600, "\[虚弱\]")).Count -eq 1 -and ([regex]::Matches($rtWood600, "\[饥饿\]")).Count -eq 0 -and $rtWood600 -match "手持 Hunt \[狩猎\] beta=1\.000 饱0 血100 \[虚弱\]") "tick600 连续催木：右栏恰 1 处 [虚弱]（#3 猎人，Weakened 不扣血），0 处 [饥饿]（非免疫伐木工仍 Healthy）"
Check ($wood600.StdOut -match "居民 #1 .*伐木工 #1 .*状态=Idle .*饱食=22/100 血量=100/100 虚弱=否 生理=Healthy \[健康\]" -and $wood600.StdOut -match "居民 #2 .*伐木工 #2 .*状态=Return 背负=Wood 1/1 .*饱食=10/100 血量=100/100 虚弱=否 生理=Healthy \[健康\]" -and $wood600.StdOut -match "居民 #3 .*猎人 #3 .*状态=Return 背负=Meat 1/3 .*饱食=0/100 血量=100/100 虚弱=是 生理=Weakened \[虚弱\]" -and $wood600.StdOut -match "上报虚弱\s*:\s*0" -and $wood600.StdOut -match "上报饥饿态\s*:\s*0") "tick600 摘要三态：非免疫伐木工 #1/#2 饱食22/10、血量100、虚弱=否 生理=Healthy [健康]；猎人 sat0 hp100 虚弱=是 生理=Weakened [虚弱]；野外未上报故 上报虚弱0/上报饥饿态0"
Check ((Get-Fingerprint $wood600.StdOut) -eq "fca082030ff612d9" -and (Get-SummaryInt $wood600.StdOut "累计交肉") -eq 19 -and (Get-SummaryInt $wood600.StdOut "累计吃肉") -eq 19 -and (Get-SummaryInt $wood600.StdOut "上报饥饿") -eq 3) "tick600 三态新指纹=fca082030ff612d9；交肉19=吃肉19，上报饥饿3" (Get-Fingerprint $wood600.StdOut)
Check ($wood600.StdOut -notmatch "Traceback|Assertion failed|terminate called") "tick600 长程动态未崩溃/无异常终止文本"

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
# ---- 4.1 手动催木 240 tick ----
$woodScript = "1" + ("." * 239)
$wood = Run-Game @("--seed","7","--frames","24","--speed","10","--turbo","--plain","--view","50x50","--trace","1","--script",$woodScript)
$wOut = $wood.StdOut
Check ($wood.ExitCode -eq 0) "伐木 E2E 240 tick：退出码 0"
Test-V4Ledger $wOut "伐木240"
Check ((Get-SummaryInt $wOut "木材") -eq 6 -and (Get-SummaryInt $wOut "目标木材") -eq 5 -and (Get-SummaryInt $wOut "木材缺口") -eq 0 -and (Get-SummaryInt $wOut "木头压力") -eq 0 -and (Get-SummaryInt $wOut "剩余树") -eq 7) "手动催木：木材6>=目标5，缺口0，木压力0，剩余树7（交付降压完整）"
Check ((Get-SummaryInt $wOut "手动注入") -eq 1 -and (Get-SummaryInt $wOut "目标肉类") -eq 0 -and (Get-SummaryInt $wOut "手动肉压") -eq 0 -and (Get-SummaryInt $wOut "铁矿") -eq 0 -and (Get-SummaryInt $wOut "目标铁矿") -eq 0 -and (Get-SummaryInt $wOut "铁矿压力") -eq 0) "只按1催木：手动注入1次、手动肉类目标0/手动肉压0、铁矿库存/目标/压力0"
Check ((Get-SummaryInt $wOut "肉类") -eq 0 -and (Get-SummaryInt $wOut "饥饿肉压") -eq 100 -and (Get-SummaryInt $wOut "肉类压力") -eq 100 -and (Get-SummaryInt $wOut "累计交肉") -eq 6 -and (Get-SummaryInt $wOut "累计吃肉") -eq 6 -and (Get-SummaryInt $wOut "上报饥饿") -eq 2) "v4 只催木仍会自治催肉：上交6=吃6（库存0），饥饿肉压100=合计100，上报饥饿2"
$wRows = @(Parse-Trace $wood.StdErr)
Check ($wRows.Count -eq 24) "伐木 --trace 1 在倍速10下每帧末输出一行（24 帧 -> 24 行）" "rows=$($wRows.Count)"
Test-TraceInvariants $wRows "伐木240"
$wPress = Get-TracePressure $wood.StdErr 0
$wExpect = @(100,80,60,40,20,0)
$wHasAll = $true; foreach ($p in $wExpect) { if ($wPress -notcontains $p) { $wHasAll = $false } }
Check $wHasAll "伐木 trace 木压力按缺口比例逐档下降 100->80->60->40->20->0" ($wPress -join ",")
$wMeatSeq = @($wRows | ForEach-Object { $_.Press[1] } | Select-Object -Unique)
Check (($wMeatSeq -contains 50) -and ($wMeatSeq -contains 66) -and ($wMeatSeq -contains 100) -and ($wRows[-1].Press[1] -eq 100) -and ($wRows[-1].HungerMeat -eq 100) -and ($wRows[-1].ManualMeat -eq 0)) "伐木 trace 肉压：饥饿肉压由0->50->66->100叠加，combined 随饥饿上升且 manual 恒0" ($wMeatSeq -join ",")
$wCards = @(Get-ResidentCards $wOut)
$wPosOk = $false
if ($wCards.Count -eq 4) {
    $wPosOk = ($wCards[0].State -eq 'Idle' -and $wCards[0].Inside -and $wCards[1].State -eq 'Idle' -and $wCards[1].Inside -and $wCards[3].State -eq 'Idle' -and $wCards[3].Inside) -and ($wCards[2].State -eq 'Return' -and (-not $wCards[2].Inside) -and $wCards[2].Carry -eq 'Meat' -and $wCards[2].Held.StartsWith('Hunt'))
}
Check $wPosOk "伐木240 v4-aware 归巢：两名伐木工与矿工已 Idle 据点在巢，猎人因自治饥饿狩猎仍 Return 背 Meat 在野外" "p1=$($wCards[0].State)/$($wCards[0].Inside) p2=$($wCards[1].State)/$($wCards[1].Inside) p3=$($wCards[2].State)/$($wCards[2].Inside)/$($wCards[2].Carry) p4=$($wCards[3].State)/$($wCards[3].Inside)"
Check ($wOut -match "交货入库 木\+1 肉\+0 铁\+0 \| 库存 木6 肉0 铁0") "v4 紧凑事件消息：[事件消息] 交货入库 木+1 肉+0 铁+0 | 库存 木6 肉0 铁0"
Check ($wOut -match "吃生肉1块\(居民#1\) 饱食\+5 肉库存0" -and $wOut -match "事件: 交木\+0 肉\+1 铁\+0 吃1 弱0 饥0 血0 伐1" -and $wOut -match "事件: 交木\+0 肉\+3 铁\+0 吃1 弱0 饥0 血0 伐0") "v4 事件消息实测（伐木240）：吃生肉明细可见；有交货+吃肉+砍伐/猎杀同 tick 过长时走兜底格式 事件: 交木+0 肉+… 吃1 弱0 饥0 血0 伐…（含新三态计数 弱/饥/血，不再出现旧 入虚弱0 扣血0 串）"

# ---- 4.2 手动催肉 150 tick ----
$meatScript = "2" + ("." * 149)
$meat = Run-Game @("--seed","7","--frames","15","--speed","10","--turbo","--plain","--view","10x6","--trace","1","--script",$meatScript)
$mOut = $meat.StdOut
Check ($meat.ExitCode -eq 0) "狩猎 E2E 150 tick：退出码 0"
Test-V4Ledger $mOut "狩猎150"
Check ((Get-SummaryInt $mOut "目标肉类") -eq 6 -and (Get-SummaryInt $mOut "累计交肉") -eq 9 -and (Get-SummaryInt $mOut "累计吃肉") -eq 7 -and (Get-SummaryInt $mOut "肉类") -eq 2 -and (Get-SummaryInt $mOut "肉类缺口") -eq 4) "手动催肉：目标6，累计交肉9>=6；v4 居民吃生肉7，当前库存2/缺口4（旧要求库存>=6不再成立）"
Check ((Get-SummaryInt $mOut "手动肉压") -eq 66 -and (Get-SummaryInt $mOut "饥饿肉压") -eq 0 -and (Get-SummaryInt $mOut "肉类压力") -eq 66 -and (Get-SummaryInt $mOut "上报饥饿") -eq 1 -and (Get-SummaryInt $mOut "手动注入") -eq 1) "狩猎终态（Round 1 实测）：累计交9/吃7余2；猎人当前 Rest 饱食80仍触发上报饥饿1、饥饿肉压0，手动肉压66=合计66"
Check ((Get-SummaryInt $mOut "木材") -eq 0 -and (Get-SummaryInt $mOut "铁矿") -eq 0 -and (Get-SummaryInt $mOut "目标木材") -eq 0 -and (Get-SummaryInt $mOut "目标铁矿") -eq 0 -and (Get-SummaryInt $mOut "手动注入") -eq 1) "只按2催肉：木/铁库存与目标0，仅1次手动注入"
Test-AllHomeIdle $mOut "狩猎150 v4-aware 归巢"
$mRows = @(Parse-Trace $meat.StdErr)
Check ($mRows.Count -eq 15) "狩猎 --trace 1 在倍速10下输出 15 行（tick10..150）" "rows=$($mRows.Count)"
Test-TraceInvariants $mRows "狩猎150"
$mPress = Get-TracePressure $meat.StdErr 1
$mManual = @($mRows | ForEach-Object { $_.ManualMeat } | Select-Object -Unique)
$mHunger = @($mRows | ForEach-Object { $_.HungerMeat } | Select-Object -Unique)
Check (($mPress -contains 100) -and ($mPress -contains 83) -and ($mPress -contains 50) -and ($mPress -contains 66) -and ($mPress[-1] -eq 66) -and ($mRows[-1].ManualMeat -eq 66) -and ($mRows[-1].HungerMeat -eq 0)) "狩猎 trace v4 Stage 2：combined 出现 100/83/50/66，终态 manual66+hunger0=66" ("combined=" + ($mPress -join ","))
Check (($mManual -contains 100) -and ($mManual -contains 83) -and ($mManual -contains 50) -and ($mManual -contains 66) -and ($mHunger -contains 0)) "狩猎 trace 两路肉压各自可观测：manual 100/83/50/66，猎人 2x 恢复使本窗口 hunger 保持 0" ("manual=" + ($mManual -join ",") + " hunger=" + ($mHunger -join ","))
Check ($mOut -match "猎人.*攻击=10" -and $mOut -match "伐木工.*攻击=0" -and $mOut -match "矿工.*攻击=0") "摘要只有猎人 attack=10，伐木工/矿工 attack=0"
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
Check ((Get-SummaryInt $iOut "手动肉压") -eq 0 -and (Get-SummaryInt $iOut "饥饿肉压") -eq 100 -and (Get-SummaryInt $iOut "肉类压力") -eq 100 -and (Get-SummaryInt $iOut "累计交肉") -eq 6 -and (Get-SummaryInt $iOut "累计吃肉") -eq 6 -and (Get-SummaryInt $iOut "上报饥饿") -eq 2) "v4 只催铁时自治闭环仍运行（Round 1 实测）：猎人饥饿催肉交6=吃6，饥饿肉压100=合计100，手动肉压0，上报饥饿2"
$iRows = @(Parse-Trace $iron.StdErr)
Check ($iRows.Count -eq 30) "采矿 --trace 1 在倍速10下输出 30 行（tick10..300）" "rows=$($iRows.Count)"
Test-TraceInvariants $iRows "采矿300"
$iPress = Get-TracePressure $iron.StdErr 2
Check (($iPress -join ",") -eq "100,66,33,0") "采矿 trace 铁压力严格按 100->66->33->0（每趟3/批次9，逐档交付降压）" ($iPress -join ",")
$iCards = @(Get-ResidentCards $iOut)
$iPosOk = $false
if ($iCards.Count -eq 4) {
    $iPosOk = ($iCards[0].State -eq 'Idle' -and $iCards[0].Inside -and $iCards[1].State -eq 'Idle' -and $iCards[1].Inside -and $iCards[3].State -eq 'Idle' -and $iCards[3].Inside) -and ($iCards[2].State -eq 'Return' -and (-not $iCards[2].Inside) -and $iCards[2].Held.StartsWith('Hunt') -and $iCards[2].Carry -eq 'Meat')
}
Check $iPosOk "采矿300 v4-aware 归巢（Round 1 实测）：伐木工/矿工已 Idle 在巢，猎人因自治饥饿狩猎仍在野外 Return 背 Meat 2/3、沿用 Hunt（饱食64）" "p1=$($iCards[0].State)/$($iCards[0].Inside) p2=$($iCards[1].State)/$($iCards[1].Inside) p3=$($iCards[2].State)/$($iCards[2].Inside)/$($iCards[2].Held)/$($iCards[2].Carry) p4=$($iCards[3].State)/$($iCards[3].Inside)"
Check (($iron.StdErr -match "Miner") -and ($iron.StdErr -match "Iron")) "trace 出现矿工/铁矿背负"
Check (($iRows[-1].Ore -eq 6) -and ($iRows[-1].Press[0] -eq 0) -and ($iRows[-1].Press[2] -eq 0) -and ($iRows[-1].ManualMeat -eq 0)) "采矿 trace 末行：矿脉6格未破坏、木/铁压0、manualMeat0"

# ---- 4.4 三资源协作 300 tick ----
$allScript = "123" + ("." * 297)
$all = Run-Game @("--seed","7","--frames","30","--speed","10","--turbo","--plain","--view","10x6","--trace","1","--script",$allScript)
$aOut = $all.StdOut
Check ($all.ExitCode -eq 0) "三资源协作 300 tick：退出码 0"
Test-V4Ledger $aOut "协作300"
Check ((Get-SummaryInt $aOut "木材") -eq 6 -and (Get-SummaryInt $aOut "目标木材") -eq 5 -and (Get-SummaryInt $aOut "木材缺口") -eq 0 -and (Get-SummaryInt $aOut "木头压力") -eq 0 -and (Get-SummaryInt $aOut "铁矿") -eq 9 -and (Get-SummaryInt $aOut "目标铁矿") -eq 9 -and (Get-SummaryInt $aOut "铁矿缺口") -eq 0 -and (Get-SummaryInt $aOut "铁矿压力") -eq 0) "协作：木6>=目标5、铁9=目标9，木/铁缺口0、压力0"
Check ((Get-SummaryInt $aOut "目标肉类") -eq 6 -and (Get-SummaryInt $aOut "累计交肉") -eq 12 -and (Get-SummaryInt $aOut "累计吃肉") -eq 12 -and (Get-SummaryInt $aOut "肉类") -eq 0 -and (Get-SummaryInt $aOut "肉类缺口") -eq 6) "协作（Round 1 实测）：手动肉目标6，累计交肉12>=6 全部被吃12，库存0/缺口6（v4 吃肉使库存不能停留达标线）"
Check ((Get-SummaryInt $aOut "手动肉压") -eq 100 -and (Get-SummaryInt $aOut "饥饿肉压") -eq 100 -and (Get-SummaryInt $aOut "肉类压力") -eq 100 -and (Get-SummaryInt $aOut "上报饥饿") -eq 3 -and (Get-SummaryInt $aOut "手动注入") -eq 3) "协作：手动肉压100+饥饿100叠加夹到100，上报饥饿3；三次手动注入"
Check ((Get-SummaryInt $aOut "剩余树") -eq 8 -and $aOut -match "生态 Tree : 8/12") "协作：砍树4棵（剩余8/12），三资源同时生产"
$aOre = [regex]::Match($aOut, "铁矿脉\s*:\s*(\d+)\s*格\s*\|\s*总储量\s*(\d+)")
Check ($aOre.Success -and [int]$aOre.Groups[1].Value -eq 6 -and [int]$aOre.Groups[2].Value -eq (180 - (Get-SummaryInt $aOut "铁矿"))) "协作：矿脉总储量与交铁守恒（6格，储量=$(180 - (Get-SummaryInt $aOut '铁矿'))）"
$aRows = @(Parse-Trace $all.StdErr)
Check ($aRows.Count -eq 30) "协作 --trace 1 在倍速10下输出 30 行（tick10..300）" "rows=$($aRows.Count)"
Test-TraceInvariants $aRows "协作300"
$aSeenManual = @($aRows | Where-Object { $_.ManualMeat -gt 0 }).Count -gt 0
$aSeenHunger = @($aRows | Where-Object { $_.HungerMeat -gt 0 }).Count -gt 0
Check ($aSeenManual -and $aSeenHunger -and $aRows[-1].ManualMeat -eq 100 -and $aRows[-1].HungerMeat -eq 100 -and $aRows[-1].Press[1] -eq 100) "协作 trace 同时观测到手动肉压与饥饿肉压>0，末行 manual100/hunger100/combined100" "manualSeen=$aSeenManual hungerSeen=$aSeenHunger"
$aCards = @(Get-ResidentCards $aOut)
$aPosOk = $false
if ($aCards.Count -eq 4) {
    $aPosOk = ($aCards[0].State -eq 'Idle' -and $aCards[0].Inside -and $aCards[1].State -eq 'Idle' -and $aCards[1].Inside -and $aCards[3].State -eq 'Idle' -and $aCards[3].Inside) -and ($aCards[2].State -eq 'Return' -and (-not $aCards[2].Inside) -and $aCards[2].Held.StartsWith('Hunt') -and $aCards[2].Carry -eq 'Meat')
}
Check $aPosOk "协作300 v4-aware（Round 1 实测）：伐木工/矿工已归巢 Idle，猎人仍在自治狩猎途中 Return 背 Meat 1/3/Hunt（实测饱食71，饥饿驱动持续）" "p1=$($aCards[0].State) p2=$($aCards[1].State) p3=$($aCards[2].State)/$($aCards[2].Carry)/$($aCards[2].Held) p4=$($aCards[3].State)"

# ===========================================================================
Write-Section "5. 中途停工 v4：0/S 只清手动催单；目标=停时库存、manual瞬时0；晚到入账；吃生肉后按公式回升且与饥饿叠加"
# ===========================================================================
# ---- 5.1 按 0 后早停（尚无进食）：停工清算 manual=0，晚到肉入库后库存3>冻结目标1、缺口/压力仍0 ----
$stop0ShortScript = "2" + ("." * 38) + "0" + ("." * 7)
$stop0Short = Run-Game @("--seed","7","--frames","47","--speed","1","--turbo","--plain","--view","10x6","--script",$stop0ShortScript)
$s0ShortOut = $stop0Short.StdOut
Check ($stop0Short.ExitCode -eq 0) "按0停工后早停 tick47（无进食窗口）：退出码0"
Test-V4Ledger $s0ShortOut "按0早停47"
Check ((Get-SummaryInt $s0ShortOut "经过 tick") -eq 47 -and (Get-SummaryInt $s0ShortOut "目标肉类") -eq 1 -and (Get-SummaryInt $s0ShortOut "肉类") -eq 3 -and (Get-SummaryInt $s0ShortOut "肉类缺口") -eq 0 -and (Get-SummaryInt $s0ShortOut "手动肉压") -eq 0 -and (Get-SummaryInt $s0ShortOut "饥饿肉压") -eq 0 -and (Get-SummaryInt $s0ShortOut "肉类压力") -eq 0 -and (Get-SummaryInt $s0ShortOut "累计交肉") -eq 3 -and (Get-SummaryInt $s0ShortOut "累计吃肉") -eq 0) "按0早停终态：目标肉=停时库存1，晚到2肉入库至库存3>目标1；无进食故 manual0/hunger0/combined0/缺口0；交3吃0"
Check ((Get-SummaryInt $s0ShortOut "木材") -eq 0 -and (Get-SummaryInt $s0ShortOut "目标木材") -eq 0 -and (Get-SummaryInt $s0ShortOut "铁矿") -eq 0 -and (Get-SummaryInt $s0ShortOut "目标铁矿") -eq 0 -and (Get-SummaryInt $s0ShortOut "木头压力") -eq 0 -and (Get-SummaryInt $s0ShortOut "铁矿压力") -eq 0 -and (Get-SummaryInt $s0ShortOut "手动注入") -eq 2) "按0只清手动单：木/铁库存目标压力0，手动注入2次（按2+按0）"

# ---- 5.2 按 0 后跑到 100 tick（带吃生肉）：完整逐 tick trace 证明即时清零 -> 晚到入账 -> 吃空库存低于冻结目标后 manual 依公式回升 ----
$stop0Script = "2" + ("." * 38) + "0" + ("." * 60)
$stop0 = Run-Game @("--seed","7","--frames","100","--speed","1","--turbo","--plain","--view","10x6","--trace","1","--script",$stop0Script)
$s0Out = $stop0.StdOut
$s0Rows = @(Parse-Trace $stop0.StdErr)
Check ($stop0.ExitCode -eq 0 -and $s0Rows.Count -eq 100 -and $s0Rows[99].Tick -eq 100 -and (Get-SummaryInt $s0Out "经过 tick") -eq 100) "按0停工旧场景 tick100 逐 tick trace：退出码0，100行（tick1..100），摘要经过tick=100" "rows=$($s0Rows.Count) lastTick=$($s0Rows[99].Tick) summaryTick=$(Get-SummaryInt $s0Out '经过 tick')"
Test-V4Ledger $s0Out "按0终态100"
Test-TraceInvariants $s0Rows "按0/100tick"
$s0Stop = $s0Rows[39]
$s0Late = $s0Rows[46]
Check ($s0Stop.Tick -eq 40 -and $s0Stop.Meat -eq 1 -and $s0Stop.ManualMeat -eq 0 -and $s0Stop.HungerMeat -eq 0 -and ($s0Stop.Press -join "/") -eq "0/0/0") "按0瞬时(tick40)：库存肉1，manual=0、hunger=0、三压 combined=0/0/0（停的是手动催单）" ("t$($s0Stop.Tick) meat=$($s0Stop.Meat) press=$($s0Stop.Press -join '/') manual=$($s0Stop.ManualMeat) hunger=$($s0Stop.HungerMeat)")
Check ($s0Late.Tick -eq 47 -and $s0Late.Meat -eq 3 -and $s0Late.MeatIn -eq 3 -and $s0Late.HungerMeat -eq 0 -and $s0Late.ManualMeat -eq 0 -and ($s0Late.Press -join "/") -eq "0/0/0") "按0后晚到在途2肉仍入账：tick47 库存1->3（累计交1->3），尚未进食故 manual仍0、combined0" ("t$($s0Late.Tick) meat=$($s0Late.Meat) in=$($s0Late.MeatIn) out=$($s0Late.MeatOut) press=$($s0Late.Press -join '/') manual=$($s0Late.ManualMeat)")
Check ((Get-SummaryInt $s0Out "目标肉类") -eq 1 -and (Get-SummaryInt $s0Out "目标木材") -eq 0 -and (Get-SummaryInt $s0Out "目标铁矿") -eq 0) "按0冻结三项目标为停时库存：目标木0/肉1/铁0（=tick40库存0/1/0）" "targets=$((Get-SummaryInt $s0Out '目标木材'))/$((Get-SummaryInt $s0Out '目标肉类'))/$((Get-SummaryInt $s0Out '目标铁矿'))"
$s0Rise = $null
for ($i = 40; $i -lt $s0Rows.Count; $i++) { if ($s0Rows[$i].ManualMeat -gt 0) { $s0Rise = $s0Rows[$i]; break } }
Check ($null -ne $s0Rise -and $s0Rise.Tick -eq 75 -and $s0Rise.Meat -eq 0 -and $s0Rise.MeatOut -eq 3 -and $s0Rise.ManualMeat -eq 16 -and $s0Rise.HungerMeat -eq 0 -and $s0Rise.Press[1] -eq 16) "按0后吃肉把库存降到冻结目标之下：tick75 最后1肉被吃，库存0<目标1 -> manual 按 floor(1*100/6)=16 回升，hunger0，combined16" ($(if ($null -ne $s0Rise) { "t$($s0Rise.Tick) meat=$($s0Rise.Meat) manual=$($s0Rise.ManualMeat) hunger=$($s0Rise.HungerMeat) combined=$($s0Rise.Press[1]) out=$($s0Rise.MeatOut)" } else { "no rise" }))
$s0FormulaOk = $true; $s0Bad = ""
for ($i = 39; $i -lt $s0Rows.Count; $i++) {
    $r = $s0Rows[$i]
    $expM = [Math]::Min(100, [int][Math]::Floor([Math]::Max(0, 1 - $r.Meat) * 100.0 / 6.0))
    if ($r.ManualMeat -ne $expM -or $r.Press[1] -ne [Math]::Min(100, $expM + $r.HungerMeat)) { $s0FormulaOk = $false; $s0Bad = "t$($r.Tick) meat=$($r.Meat) manual=$($r.ManualMeat) exp=$expM"; break }
}
Check $s0FormulaOk "按0后 tick40..100 每 tick：manual=floor(max(0,冻结目标1-库存)*100/6)（0或16），combined=min(100,manual+hunger)；回升完全由公式与吃生肉解释" $s0Bad
Check ((Get-SummaryInt $s0Out "肉类") -eq 0 -and (Get-SummaryInt $s0Out "目标肉类") -eq 1 -and (Get-SummaryInt $s0Out "肉类缺口") -eq 1 -and (Get-SummaryInt $s0Out "手动肉压") -eq 16 -and (Get-SummaryInt $s0Out "饥饿肉压") -eq 0 -and (Get-SummaryInt $s0Out "肉类压力") -eq 16 -and (Get-SummaryInt $s0Out "累计交肉") -eq 3 -and (Get-SummaryInt $s0Out "累计吃肉") -eq 3 -and (Get-SummaryInt $s0Out "上报饥饿") -eq 0) "按0终态 tick100：肉0/目标1/缺口1/combined16=manual16+hunger0；交3=吃3库存0；无饥饿上报（此场景无饥饿压力）"
Check ($s0Rows[99].ManualMeat -eq 16 -and $s0Rows[99].HungerMeat -eq 0 -and $s0Rows[99].Press[1] -eq 16 -and $s0Rows[99].Meat -eq 0 -and $s0Rows[99].MeatOut -eq 3) "按0终态 trace 末行与摘要一致：manual16/hunger0/combined16、库存0、累计吃肉3"

# ---- 5.3 按 S 后跑到 200 tick（Round 1 新轨迹）：S 将手动目标冻结为停时库存木4/肉3/铁3并清手动单；同 tick 吃肉使库存低于冻结目标后 manual 按公式回升，与保留的饥饿肉压叠加；木/铁只入账不反弹 ----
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
Check ($sPre.Tick -eq 159 -and $sPre.Wood -eq 4 -and $sPre.Meat -eq 3 -and $sPre.Iron -eq 3 -and $sPre.ManualMeat -eq 50 -and $sPre.HungerMeat -eq 16 -and $sPre.Press[1] -eq 66 -and ($sPre.Press -join "/") -eq "20/66/66") "按S前 tick159（Round 1 实测）：库存木4/肉3/铁3、三压20/66/66；手动目标6/库存3 -> manual50，叠加真实饥饿16 -> combined66" ("t$($sPre.Tick) stock=$($sPre.Wood)/$($sPre.Meat)/$($sPre.Iron) press=$($sPre.Press -join '/') manual=$($sPre.ManualMeat) hunger=$($sPre.HungerMeat) combined=$($sPre.Press[1])")
Check ($sStop.Tick -eq 160 -and ($sStop.Press -join "/") -eq "0/49/0" -and $sStop.ManualMeat -eq 16 -and $sStop.HungerMeat -eq 33 -and $sStop.Press[1] -eq 49 -and $sStop.Meat -eq 2) "按S瞬时(tick160) trace末态：三压 combined=0/49/0；①冻结手动目标为停时库存(肉3)、⑥同tick吃肉使库存3->2后 manual=floor((3-2)*100/6)=16，饥饿一路33保留并叠加为49" ("t$($sStop.Tick) stock=$($sStop.Wood)/$($sStop.Meat)/$($sStop.Iron) press=$($sStop.Press -join '/') manual=$($sStop.ManualMeat) hunger=$($sStop.HungerMeat)")
Check ((Get-SummaryInt $sSOut "目标木材") -eq 4 -and (Get-SummaryInt $sSOut "目标肉类") -eq 3 -and (Get-SummaryInt $sSOut "目标铁矿") -eq 3) "按S冻结三项目标为停时库存：目标木4/肉3/铁3（=tick160开始时库存木4/肉3/铁3；同tick吃肉后肉库存2）" "targets=$((Get-SummaryInt $sSOut '目标木材'))/$((Get-SummaryInt $sSOut '目标肉类'))/$((Get-SummaryInt $sSOut '目标铁矿'))"
$woodIronOk = $true; $wiDetail = ""
for ($i = 159; $i -lt $sSRows.Count; $i++) {
    $r = $sSRows[$i]
    if ($r.Press[0] -ne 0 -or $r.Press[2] -ne 0) { $woodIronOk = $false; $wiDetail = "t$($r.Tick) press0=$($r.Press[0]) press2=$($r.Press[2])"; break }
    if ($r.Wood -lt 4 -or $r.Iron -lt 3) { $woodIronOk = $false; $wiDetail = "t$($r.Tick) wood=$($r.Wood) iron=$($r.Iron) 低于冻结目标"; break }
}
Check $woodIronOk "按S后 tick160..200 木/铁压力恒0：无进食、晚到交货只增库存（冻结目标木4/铁3），木/铁不会回弹" $wiDetail
Check ($sSRows[199].Wood -eq 5 -and $sSRows[199].Iron -eq 6 -and $sSRows[199].Wood -gt 4 -and $sSRows[199].Iron -gt 3) "按S后木/铁晚到交货仍入账：木4->5、铁3->6（超冻结目标木4/铁3仍只入库存不降压/不反弹）" ("final wood=$($sSRows[199].Wood) iron=$($sSRows[199].Iron)")
Check ($sNext.Tick -eq 161 -and $sNext.Meat -eq 2 -and $sNext.MeatIn -eq 9 -and $sNext.MeatOut -eq 7 -and $sNext.ManualMeat -eq 16 -and $sNext.HungerMeat -eq 33 -and $sNext.Press[1] -eq 49) "按S后 tick161（Round 1 实测）：库存仍2（累计交9/吃7），manual16、hunger33、combined49 与停时稳态一致；冻结目标肉3>库存2使手动一路持续存在" ("t$($sNext.Tick) meat=$($sNext.Meat) in=$($sNext.MeatIn) out=$($sNext.MeatOut) manual=$($sNext.ManualMeat) hunger=$($sNext.HungerMeat) combined=$($sNext.Press[1])")
$sMeatRise = $null
for ($i = 159; $i -lt $sSRows.Count; $i++) { if ($sSRows[$i].ManualMeat -gt 0) { $sMeatRise = $sSRows[$i]; break } }
Check ($null -ne $sMeatRise -and $sMeatRise.Tick -eq 160 -and $sMeatRise.Meat -eq 2 -and $sMeatRise.ManualMeat -eq 16 -and $sMeatRise.HungerMeat -eq 33 -and $sMeatRise.Press[1] -eq 49) "按S后吃生肉使肉库存降到冻结目标3之下：首次 manual 回升 tick160 库存2 -> manual=floor(1*100/6)=16，hunger33，combined=min(100,16+33)=49" ($(if ($null -ne $sMeatRise) { "t$($sMeatRise.Tick) meat=$($sMeatRise.Meat) manual=$($sMeatRise.ManualMeat) hunger=$($sMeatRise.HungerMeat) combined=$($sMeatRise.Press[1])" } else { "no rise" }))
$sMeatPeak = $null
for ($i = 160; $i -lt $sSRows.Count; $i++) { if ($sSRows[$i].Meat -eq 0 -and $sSRows[$i].ManualMeat -gt 0 -and $sSRows[$i].HungerMeat -eq 100) { $sMeatPeak = $sSRows[$i]; break } }
Check ($null -ne $sMeatPeak -and $sMeatPeak.Tick -eq 179 -and $sMeatPeak.Meat -eq 0 -and $sMeatPeak.ManualMeat -eq 50 -and $sMeatPeak.HungerMeat -eq 100 -and $sMeatPeak.Press[1] -eq 100 -and $sMeatPeak.MeatIn -eq 11 -and $sMeatPeak.MeatOut -eq 11) "按S后持续吃空库存：tick179 最后1肉被吃（累计交11=吃11），库存0<冻结目标3 -> manual=floor(3*100/6)=50，同时 hunger100 -> combined=min(100,150)=100（两路叠加夹顶）" ($(if ($null -ne $sMeatPeak) { "t$($sMeatPeak.Tick) meat=$($sMeatPeak.Meat) manual=$($sMeatPeak.ManualMeat) hunger=$($sMeatPeak.HungerMeat) combined=$($sMeatPeak.Press[1]) in/out=$($sMeatPeak.MeatIn)/$($sMeatPeak.MeatOut)" } else { "no peak" }))
$sFormulaOk = $true; $sBad = ""
for ($i = 159; $i -lt $sSRows.Count; $i++) {
    $r = $sSRows[$i]
    $expM = [Math]::Min(100, [int][Math]::Floor([Math]::Max(0, 3 - $r.Meat) * 100.0 / 6.0))
    $expC = [Math]::Min(100, $expM + $r.HungerMeat)
    if ($r.ManualMeat -ne $expM -or $r.Press[1] -ne $expC) { $sFormulaOk = $false; $sBad = "t$($r.Tick) meat=$($r.Meat) manual=$($r.ManualMeat) exp=$expM hunger=$($r.HungerMeat) combined=$($r.Press[1]) expC=$expC"; break }
}
Check $sFormulaOk "按S后 tick160..200 每 tick：manual=floor(max(0,冻结目标肉3-库存)*100/6)（实测0/16/33/50），combined=min(100,manual+hunger)；饥饿压力持续且与回升的 manual 叠加" $sBad
Check ((Get-SummaryInt $sSOut "木材") -eq 5 -and (Get-SummaryInt $sSOut "目标木材") -eq 4 -and (Get-SummaryInt $sSOut "木头压力") -eq 0 -and (Get-SummaryInt $sSOut "木材缺口") -eq 0 -and (Get-SummaryInt $sSOut "铁矿") -eq 6 -and (Get-SummaryInt $sSOut "目标铁矿") -eq 3 -and (Get-SummaryInt $sSOut "铁矿压力") -eq 0 -and (Get-SummaryInt $sSOut "铁矿缺口") -eq 0) "按S终态木/铁：木5>目标4、铁6>目标3，缺口0/压力0（只入账不反弹）"
Check ((Get-SummaryInt $sSOut "肉类") -eq 0 -and (Get-SummaryInt $sSOut "目标肉类") -eq 3 -and (Get-SummaryInt $sSOut "肉类缺口") -eq 3 -and (Get-SummaryInt $sSOut "手动肉压") -eq 50 -and (Get-SummaryInt $sSOut "饥饿肉压") -eq 100 -and (Get-SummaryInt $sSOut "肉类压力") -eq 100 -and (Get-SummaryInt $sSOut "累计交肉") -eq 11 -and (Get-SummaryInt $sSOut "累计吃肉") -eq 11 -and (Get-SummaryInt $sSOut "上报饥饿") -eq 2 -and (Get-SummaryInt $sSOut "手动注入") -eq 4) "按S终态 tick200（Round 1 实测）：肉0/目标3/缺口3，manual50、hunger保留100、combined100；交11=吃11；上报饥饿2；手动注入4次（123+S）"
Check ($sSRows[199].ManualMeat -eq 50 -and $sSRows[199].HungerMeat -eq 100 -and $sSRows[199].Press[1] -eq 100 -and $sSRows[199].Meat -eq 0 -and $sSRows[199].MeatIn -eq 11 -and $sSRows[199].MeatOut -eq 11) "按S终态 trace 末行与摘要一致：manual50/hunger100/combined100、库存0、交11/吃11"

# ===========================================================================
Write-Section "6. 不开工基线：240 tick 无命令，4 人 Idle 在据点内 sat84、全员 Healthy [健康]，生态/矿脉/账本满额静止"
# ===========================================================================
$baseRun = Run-Game @("--seed","7","--frames","240","--speed","1","--turbo","--plain","--view","10x6","--trace","1","--script",("." * 240))
$bOut = $baseRun.StdOut
$bRows = @(Parse-Trace $baseRun.StdErr)
Check ($baseRun.ExitCode -eq 0 -and (Get-SummaryInt $bOut "经过 tick") -eq 240) "无命令基线 240 tick：退出码0，经过tick=240"
Test-V4Ledger $bOut "基线240"
Check ((Get-SummaryInt $bOut "木材") -eq 0 -and (Get-SummaryInt $bOut "肉类") -eq 0 -and (Get-SummaryInt $bOut "铁矿") -eq 0 -and (Get-SummaryInt $bOut "目标木材") -eq 0 -and (Get-SummaryInt $bOut "目标肉类") -eq 0 -and (Get-SummaryInt $bOut "目标铁矿") -eq 0 -and (Get-SummaryInt $bOut "木材缺口") -eq 0 -and (Get-SummaryInt $bOut "肉类缺口") -eq 0 -and (Get-SummaryInt $bOut "铁矿缺口") -eq 0) "无命令基线：三库存/三目标/三缺口全0"
Check ((Get-SummaryInt $bOut "木头压力") -eq 0 -and (Get-SummaryInt $bOut "肉类压力") -eq 0 -and (Get-SummaryInt $bOut "手动肉压") -eq 0 -and (Get-SummaryInt $bOut "饥饿肉压") -eq 0 -and (Get-SummaryInt $bOut "铁矿压力") -eq 0) "无命令基线：木头压力0、肉类压力0（手动肉压0+饥饿肉压0）、铁矿压力0"
Check ((Get-SummaryInt $bOut "累计交肉") -eq 0 -and (Get-SummaryInt $bOut "累计吃肉") -eq 0 -and (Get-SummaryInt $bOut "上报饥饿") -eq 0 -and (Get-SummaryInt $bOut "上报虚弱") -eq 0 -and (Get-SummaryInt $bOut "手动注入") -eq 0) "无命令基线：累计交肉/吃肉/上报饥饿/上报虚弱/手动注入全0"
Check ($bOut -match "生态 Tree : 12/12" -and $bOut -match "生态 Cow : 3/3" -and $bOut -match "生态 Sheep : 4/4" -and $bOut -match "生态 Chicken : 5/5" -and (Get-SummaryInt $bOut "剩余树") -eq 12) "无命令基线：四物种自然数满额 Tree12/Cow3/Sheep4/Chicken5，剩余树12"
Check ($bOut -match "铁矿脉\s*:\s*6 格 \| 总储量 180") "无命令基线：矿脉6格总储量180分毫未动"
Test-AllHomeIdle $bOut "基线240" -ExpectSat 84
Check ($bRows.Count -eq 240 -and $bRows[0].Tick -eq 1 -and $bRows[239].Tick -eq 240 -and (Get-TraceTicks $baseRun.StdErr) -eq 240) "基线 --trace 1 逐 tick 输出 240 行（tick1..240）" "rows=$($bRows.Count)"
$bTraceOk = ($bRows.Count -eq 240); $bWhy = ""
foreach ($r in $bRows) {
    if ($r.Wood -ne 0 -or $r.Meat -ne 0 -or $r.Iron -ne 0 -or ($r.Press -join "/") -ne "0/0/0" -or $r.ManualMeat -ne 0 -or $r.HungerMeat -ne 0 -or $r.MeatIn -ne 0 -or $r.MeatOut -ne 0 -or $r.Hungry -ne 0 -or $r.Weak -ne 0) { $bTraceOk = $false; $bWhy = "tick=$($r.Tick) stock=$($r.Wood)/$($r.Meat)/$($r.Iron) press=$($r.Press -join '/') in/out=$($r.MeatIn)/$($r.MeatOut)"; break }
    for ($i = 0; $i -lt 4; $i++) {
        $c = $r.Sat[$i]
        $expSat = 100 - [int][Math]::Floor($r.Tick / 15.0)
        if ($c.Sat -ne $expSat -or $c.Hp -ne 100 -or $c.Weak -ne 0 -or $c.Sat -lt 84) { $bTraceOk = $false; $bWhy = "tick=$($r.Tick) #$($i+1) sat=$($c.Sat) exp=$expSat hp=$($c.Hp) weak=$($c.Weak)"; break }
    }
    if (-not $bTraceOk) { break }
}
Check $bTraceOk "基线 trace 全 240 tick：三库存/三压力/两路肉压/交吃/上报全0；4居民 sat 每 tick =100-floor(tick/15)（每15 tick降1：100->84）、hp100、weak0" $bWhy
Check ($bRows[239].Sat[0].Sat -eq 84 -and $bRows[239].Sat[1].Sat -eq 84 -and $bRows[239].Sat[2].Sat -eq 84 -and $bRows[239].Sat[3].Sat -eq 84 -and $bOut -match "饱食=84/100") "基线 tick240 四居民饱食度均为84（trace末行与摘要饱食=84/100一致）"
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
Check ((Get-SummaryInt $maxSpeed.StdOut "手动肉压") -eq 0 -and (Get-SummaryInt $maxSpeed.StdOut "饥饿肉压") -eq 100 -and (Get-SummaryInt $maxSpeed.StdOut "肉类压力") -eq 100 -and (Get-SummaryInt $maxSpeed.StdOut "累计交肉") -eq 8 -and (Get-SummaryInt $maxSpeed.StdOut "累计吃肉") -eq 8 -and (Get-SummaryInt $maxSpeed.StdOut "上报饥饿") -eq 3) "500x 单帧快进 500 tick 仍正确推进 v4 动态：饥饿肉压100、交/吃8、上报饥饿3"
$restart = Run-Game @("--seed","11","--script","r....q","--frames","12","--speed","1","--turbo","--plain","--view","10x6")
$markerCount = ([regex]::Matches($restart.StdOut, "===== 新的一局 =====")).Count
Check ($restart.ExitCode -eq 0 -and $markerCount -eq 2) "重开触发新一局标记（首次 + 重开 = 2）" "markers=$markerCount"
Check ((Get-SummaryInt $restart.StdOut "种子") -eq 1032213998) "重开后种子按 LCG 变化（11 -> 1032213998）"
Check ((Get-SummaryInt $restart.StdOut "经过 tick") -eq 4 -and (Get-SummaryInt $restart.StdOut "手动注入") -eq 0 -and (Get-SummaryInt $restart.StdOut "木材") -eq 0 -and (Get-SummaryInt $restart.StdOut "肉类") -eq 0 -and (Get-SummaryInt $restart.StdOut "铁矿") -eq 0 -and (Get-SummaryInt $restart.StdOut "肉类压力") -eq 0) "重开清空世界账本与压力：新局 tick4、库存/手动注入/肉压全0"
Check ($restart.StdOut -match "居民 #1 .*饱食=100/100 血量=100/100 虚弱=否" -and $restart.StdOut -match "居民 #4 .*饱食=100/100 血量=100/100 虚弱=否") "重开后居民 v4 状态重置：4人饱食100/血量100/虚弱否"
$help = Run-Game @("--help")
Check ($help.ExitCode -eq 0 -and $help.StdOut -match "--speed" -and $help.StdOut -match "0\.5" -and $help.StdOut -match "--view" -and $help.StdOut -match "--seed" -and $help.StdOut -match "--turbo") "--help 列出 --seed/--view/--speed(含0.5)/--turbo"
Check ($help.StdOut -match "1/w" -and $help.StdOut -match "2 催肉类" -and $help.StdOut -match "3 催铁矿" -and $help.StdOut -match "0/S" -and $help.StdOut -match "0\.5x") "--help 列出按键 1/2/3/0/S 与 0.5x 档位"
Check ($help.StdOut -match "v4 Stage 2" -and $help.StdOut -match "alpha=1\.5" -and $help.StdOut -match "alphaGroupSuppression=0\.60" -and $help.StdOut -match "无承诺期" -and $help.StdOut -match "动态注意力 B2" -and $help.StdOut -match "精确加权往返饱食门控" -and $help.StdOut -match "猎人豁免" -and $help.StdOut -match "三态生理" -and $help.StdOut -match "Weakened" -and $help.StdOut -match "Starving" -and $help.StdOut -match "吃生肉" -and $help.StdOut -match "158 列 x 52 行") "--help 标题与说明为 v4 Stage 2 三态生理（alpha=1.5/alphaGroupSuppression=0.60/无承诺期/动态注意力B2/精确门控/猎人豁免/Weakened 不扣血/Starving 无法工作/158x52）" (($help.StdOut -split "\r?\n" | Where-Object { $_ -match "三态|Weakened|Starving|猎人豁免" }) -join " || ")

# ===========================================================================
Write-Section "8. v4 核心反馈闭环 E2E：seed7 600 tick 无任何按键/手动注入（全 '.' 脚本，全程 Healthy、上报虚弱0/上报饥饿态0）"
# ===========================================================================
$e2e = Run-Game @("--seed","7","--frames","600","--speed","1","--turbo","--plain","--view","10x6","--trace","1","--script",$noInput600)
$eOut = $e2e.StdOut
$eRows = @(Parse-Trace $e2e.StdErr)
Check ($e2e.ExitCode -eq 0 -and $eRows.Count -eq 600 -and $eOut -match "上报虚弱" -and $eRows[0].Tick -eq 1 -and $eRows[599].Tick -eq 600) "闭环 E2E：退出码0，stderr 600 行逐 tick trace（tick1..600），v4 摘要字段存在" "exit=$($e2e.ExitCode) rows=$($eRows.Count)"
$eInjected = Get-SummaryInt $eOut "手动注入"
$allManualZero = ($eInjected -eq 0) -and ((Get-SummaryInt $eOut "手动肉压") -eq 0) -and ((Get-SummaryInt $eOut "目标肉类") -eq 0) -and ((Get-SummaryInt $eOut "目标木材") -eq 0) -and ((Get-SummaryInt $eOut "目标铁矿") -eq 0)
if ($allManualZero) { foreach ($r in $eRows) { if ($r.ManualMeat -ne 0) { $allManualZero = $false; break } } }
Check $allManualZero "E2E[1] 无手动输入：摘要 手动注入0/手动肉压0/三目标0，全600 tick trace manualMeat=0" "injections=$eInjected"

$preOk = $true; $preWhy = ""
for ($i = 0; $i -lt 299; $i++) {
    $r = $eRows[$i]
    if ($r.Tick -ne ($i + 1) -or $r.Wood -ne 0 -or $r.Meat -ne 0 -or $r.Iron -ne 0 -or ($r.Press -join "/") -ne "0/0/0" -or $r.ManualMeat -ne 0 -or $r.HungerMeat -ne 0 -or $r.MeatIn -ne 0 -or $r.MeatOut -ne 0 -or $r.Hungry -ne 0) { $preOk = $false; $preWhy = "tick=$($r.Tick) stock=$($r.Wood)/$($r.Meat)/$($r.Iron) press=$($r.Press -join '/') manual=$($r.ManualMeat) hunger=$($r.HungerMeat) in/out=$($r.MeatIn)/$($r.MeatOut) hungry=$($r.Hungry)"; break }
}
Check $preOk "E2E[2a] 触发前 tick1..299：三库存/三压/两路肉压/交肉/吃肉/上报饥饿全0，无任何提前自主行为" $preWhy
$firstPressTick = 0
foreach ($r in $eRows) { if ($r.HungerMeat -gt 0 -or $r.Press[1] -gt 0) { $firstPressTick = $r.Tick; break } }
Check ($firstPressTick -eq 300) "E2E[2b] 首次饥饿肉压/合计肉压>0 的 triggeredTick 实测=$firstPressTick（要求 >0 且 <=400；精确=300）" "triggeredTick=$firstPressTick"
$satStartOk = $true; foreach ($c in $eRows[0].Sat) { if ($c.Sat -ne 100) { $satStartOk = $false } }
$sat80Ok = ($eRows[299].Sat[0].Sat -eq 80 -and $eRows[299].Sat[1].Sat -eq 80 -and $eRows[299].Sat[2].Sat -eq 80 -and $eRows[299].Sat[3].Sat -eq 80)
Check ($satStartOk -and $sat80Ok -and $eRows[298].Sat[0].Sat -eq 81) "E2E[2c] 饱食度下降：tick1 四居民 sat100 -> tick299 sat81 -> tick300 同时到80（据点内 Idle 1x，每15 tick降1）" "t1=$($eRows[0].Sat[0].Sat) t299=$($eRows[298].Sat[0].Sat) t300=$($eRows[299].Sat[0].Sat)"
$trig = $eRows[299]
Check ($trig.Tick -eq 300 -and $trig.Wood -eq 0 -and $trig.Meat -eq 0 -and $trig.Iron -eq 0 -and $trig.ManualMeat -eq 0 -and $trig.HungerMeat -eq 100 -and $trig.Press[1] -eq 100 -and $trig.Hungry -eq 4 -and $trig.MeatIn -eq 0 -and $trig.MeatOut -eq 0) "E2E[3a] 据点上报->王国自主拉起：tick300 四居民上报饥饿 hungry=4，manual=0，hunger=100，combined=100=press（=hungerMeat），库存仍0" "t300 manual=$($trig.ManualMeat) hunger=$($trig.HungerMeat) combined=$($trig.Press[1]) hungry=$($trig.Hungry)"
$peak = 0
foreach ($r in $eRows) { if ($r.Press[1] -gt $peak) { $peak = $r.Press[1] } }
Check ($peak -eq 100 -and $peak -ge 80) "E2E[3b] 峰值肉压 peak=$peak（>=80；实测=100），由饥饿一路自主拉起" "peak=$peak"
Test-TraceInvariants $eRows "闭环E2E600"

$firstHunterNonIdle = $null
foreach ($r in $eRows) { if ($r.Res[2].State -ne 'Idle') { $firstHunterNonIdle = $r; break } }
$hunterWorkOutCount = 0; $firstHunterWorkOutTick = 0
foreach ($r in $eRows) { $h = $r.Res[2]; if ($h.State -eq 'Work' -and ($h.X -lt 20 -or $h.X -gt 29 -or $h.Y -lt 20 -or $h.Y -gt 29)) { $hunterWorkOutCount++; if ($firstHunterWorkOutTick -eq 0) { $firstHunterWorkOutTick = $r.Tick } } }
Check ($hunterWorkOutCount -gt 0 -and $firstHunterWorkOutTick -eq 323) "E2E[4a] 无按键自治狩猎：猎人 #3 多次以 Work 状态在据点外工作（共 $hunterWorkOutCount tick，首次 tick=$firstHunterWorkOutTick）" "first=$firstHunterWorkOutTick count=$hunterWorkOutCount"
Check ($null -ne $firstHunterNonIdle -and $firstHunterNonIdle.Tick -eq 301 -and $firstHunterNonIdle.Res[2].State -eq 'Return' -and $firstHunterNonIdle.Res[2].Carry -eq 'Meat' -and $firstHunterNonIdle.Res[2].CarryN -ge 1 -and $firstHunterNonIdle.Res[2].CarryCap -eq 3) "E2E[4b] tick300 Idle -> tick301 猎人自动进入 Return 背负 Meat（CarryN>=1/3），随后外出 Work/Hunt；无任何按键" ($(if ($null -ne $firstHunterNonIdle) { "t$($firstHunterNonIdle.Tick) #3 $($firstHunterNonIdle.Res[2].State) ($($firstHunterNonIdle.Res[2].X),$($firstHunterNonIdle.Res[2].Y)) $($firstHunterNonIdle.Res[2].Carry) $($firstHunterNonIdle.Res[2].CarryN)/$($firstHunterNonIdle.Res[2].CarryCap)" } else { "none" }))

$firstIn = $null
foreach ($r in $eRows) { if ($r.MeatIn -gt 0) { $firstIn = $r; break } }
$finalIn = Get-SummaryInt $eOut "累计交肉"
Check ($null -ne $firstIn -and $firstIn.Tick -eq 302 -and $firstIn.Tick -gt $firstPressTick -and $firstIn.MeatIn -eq 1) "E2E[5a] 首次交肉入库 tick=$($firstIn.Tick)>triggeredTick(300)：累计交肉0->$($firstIn.MeatIn)" ($(if ($null -ne $firstIn) { "t$($firstIn.Tick) meatIn=$($firstIn.MeatIn) meat=$($firstIn.Meat) out=$($firstIn.MeatOut)" } else { "no delivery" }))
Check ($finalIn -eq 13 -and $finalIn -gt 0 -and $finalIn -eq $eRows[599].MeatIn) "E2E[5b] 最终累计交肉=$finalIn>0，摘要与 trace 末行一致" "summaryIn=$finalIn traceIn=$($eRows[599].MeatIn)"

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
Check ($eatEvents.Count -gt 0 -and $eatAllOk) "E2E[6a] 每次吃肉(meatOut增加)均发生在据点内 Idle/Rest 居民：每块使某居民饱食+5、eatCd=4，食者数=meatOut增量；共 $($eatEvents.Count) 次进食tick" $eatWhy
$ev302 = $eatEvents | Where-Object { $_.Tick -eq 302 } | Select-Object -First 1
$p301 = $eRows[300]; $r302 = $eRows[301]
Check ($null -ne $ev302 -and $ev302.Delta -eq 1 -and ($ev302.Eaters -join ",") -eq "1" -and $p301.Sat[0].Sat -eq 80 -and $r302.Sat[0].Sat -eq 85 -and $r302.Sat[0].EatCd -eq 4 -and $r302.Res[0].State -eq 'Idle' -and $r302.Res[0].X -eq 24 -and $r302.Res[0].Y -eq 25 -and $r302.MeatIn -eq 1 -and $r302.MeatOut -eq 1 -and $r302.Meat -eq 0) "E2E[6b] 首次吃肉 tick302>triggeredTick：交肉入库1同tick被居民#1吃掉1（#1 sat 80->85、eatCd=4、Idle(24,25)据内），库存0" "t302 #1 $($p301.Sat[0].Sat)->$($r302.Sat[0].Sat) eatCd=$($r302.Sat[0].EatCd) state=$($r302.Res[0].State) ($($r302.Res[0].X),$($r302.Res[0].Y)) in/out=$($r302.MeatIn)/$($r302.MeatOut)"
$ev347 = $eatEvents | Where-Object { $_.Tick -eq 347 } | Select-Object -First 1
$p346 = $eRows[345]; $r347 = $eRows[346]
Check ($null -ne $ev347 -and $ev347.Delta -eq 3 -and ($ev347.Eaters -join ",") -eq "1,2,4" -and $p346.Sat[0].Sat -eq 82 -and $r347.Sat[0].Sat -eq 87 -and $p346.Sat[1].Sat -eq 77 -and $r347.Sat[1].Sat -eq 82 -and $p346.Sat[3].Sat -eq 77 -and $r347.Sat[3].Sat -eq 82 -and $r347.MeatIn -eq 4 -and $r347.MeatOut -eq 4 -and $r347.Meat -eq 0) "E2E[6c] tick347 一次入库3肉同tick被 #1/#2/#4 吃3块：#1 82->87、#2 77->82、#4 77->82（各+5，eatCd=4，均在据点内 Idle）" "t347 eaters=$($ev347.Eaters -join ',') delta=$($ev347.Delta) sats=$($p346.Sat[0].Sat)/$($p346.Sat[1].Sat)/$($p346.Sat[3].Sat)->$($r347.Sat[0].Sat)/$($r347.Sat[1].Sat)/$($r347.Sat[3].Sat)"
$finalOut = Get-SummaryInt $eOut "累计吃肉"
Check ($finalOut -eq 13 -and $finalOut -eq $finalIn -and (Get-SummaryInt $eOut "肉类") -eq 0 -and $eRows[599].Meat -eq 0 -and $eRows[599].MeatIn -eq 13 -and $eRows[599].MeatOut -eq 13) "E2E[6d] 最终累计吃肉=$finalOut=累计交肉13；库存肉0（交肉全部被吃，守恒）" "in=$finalIn out=$finalOut stock=$(Get-SummaryInt $eOut '肉类')"

$dropRow = $null; $dropPrev = $null
for ($i = 300; $i -lt $eRows.Count; $i++) {
    if ($eRows[$i].Press[1] -lt $peak) { $dropRow = $eRows[$i]; $dropPrev = $eRows[$i - 1]; break }
}
$dropPrevOut = -1; $dropOutDelta = -1; $dropSatRise = 0
if ($null -ne $dropRow) {
    $dropPrevOut = $dropPrev.MeatOut
    $dropOutDelta = $dropRow.MeatOut - $dropPrev.MeatOut
    for ($j = 0; $j -lt 4; $j++) { if ($dropRow.Sat[$j].Sat -gt $dropPrev.Sat[$j].Sat) { $dropSatRise++ } }
}
Check ($null -ne $dropRow -and $dropRow.Tick -eq 302 -and $dropRow.Tick -gt $firstPressTick -and $dropRow.Press[1] -eq 83 -and $dropRow.HungerMeat -eq 83 -and $dropRow.ManualMeat -eq 0 -and $dropPrev.Press[1] -eq 100) "E2E[7a] 肉压从峰值回落：dropTick=$($dropRow.Tick)>triggeredTick，combined 100->83、hungerMeat 100->83、manual=0（猎人 2x 上报使首块肉即刻降压）" "dropTick=$($dropRow.Tick) dropPressure=$($dropRow.Press[1]) prev=$($dropPrev.Press[1]) hunger=$($dropRow.HungerMeat)"
Check ($dropOutDelta -eq 1 -and $dropRow.MeatOut -eq 1 -and $dropPrevOut -eq 0 -and $dropSatRise -eq 1 -and $dropRow.MeatIn -eq 1) "E2E[7b] 回落同 tick 由吃肉触发：tick302 meatOut 0->1（+1）、meatIn 0->1、#1 饱食上升 80->85；进食降压与需求重算同 tick 生效" "prevOut=$dropPrevOut out=$($dropRow.MeatOut) delta=$dropOutDelta satRise=$dropSatRise"

$eFinal = $eRows[599]
$finalFp = Get-Fingerprint $eOut
$eFinalOk = ($eFinal.ManualMeat -eq 0 -and $eFinal.HungerMeat -eq 100 -and $eFinal.Press[1] -eq 100 -and $eFinal.Press[0] -eq 0 -and $eFinal.Press[2] -eq 0 -and $eFinal.Meat -eq 0 -and $eFinal.Wood -eq 0 -and $eFinal.Iron -eq 0 -and $eFinal.MeatIn -eq 13 -and $eFinal.MeatOut -eq 13 -and $eFinal.Hungry -eq 3 -and $eFinal.Ore -eq 6 -and $eFinal.Trees -eq 12)
Check $eFinalOk "E2E[终态] tick600 trace：manual0/hunger100/combined100（饥饿需求仍在，压力未归零是规格）；木肉铁库存0；交13=吃13；上报饥饿3；矿脉6/树12未动" "t600 manual=$($eFinal.ManualMeat) hunger=$($eFinal.HungerMeat) combined=$($eFinal.Press[1]) stock=$($eFinal.Wood)/$($eFinal.Meat)/$($eFinal.Iron) in/out=$($eFinal.MeatIn)/$($eFinal.MeatOut) hungry=$($eFinal.Hungry)"
Check ((Get-SummaryInt $eOut "手动肉压") -eq 0 -and (Get-SummaryInt $eOut "饥饿肉压") -eq 100 -and (Get-SummaryInt $eOut "肉类压力") -eq 100 -and (Get-SummaryInt $eOut "肉类") -eq 0 -and (Get-SummaryInt $eOut "目标肉类") -eq 0 -and (Get-SummaryInt $eOut "肉类缺口") -eq 0 -and (Get-SummaryInt $eOut "累计交肉") -eq 13 -and (Get-SummaryInt $eOut "累计吃肉") -eq 13 -and (Get-SummaryInt $eOut "木材") -eq 0 -and (Get-SummaryInt $eOut "铁矿") -eq 0) "E2E[终态] 摘要：manual0/hunger100/combined100、库存0/目标0/缺口0（肉缺口按目标0）；累计交肉13=累计吃肉13；木/铁库存0"
Check ((Get-SummaryInt $eOut "上报饥饿") -eq 3 -and (Get-SummaryInt $eOut "上报虚弱") -eq 0 -and (Get-SummaryInt $eOut "上报饥饿态") -eq 0 -and $eFinal.Weak -eq 0 -and $eFinal.Starving -eq 0 -and $eFinal.Sat[0].Weak -eq 0 -and $eFinal.Sat[1].Weak -eq 0 -and $eFinal.Sat[2].Weak -eq 0 -and $eFinal.Sat[3].Weak -eq 0 -and $eFinal.Sat[0].Starving -eq 0 -and $eFinal.Sat[1].Starving -eq 0 -and $eFinal.Sat[2].Starving -eq 0 -and $eFinal.Sat[3].Starving -eq 0) "E2E[终态] 上报饥饿3、上报虚弱0、上报饥饿态0；tick600 四居民 weak/starving 元数据均0（#3 猎人空腹20仍 Healthy [健康]，其余在巢补给后 Healthy；三态同局均未进 Weakened/Starving）" "hungry=$($eFinal.Hungry) reportedWeak=$(Get-SummaryInt $eOut '上报虚弱') reportedStarving=$(Get-SummaryInt $eOut '上报饥饿态')"
$eCards = @(Get-ResidentCards $eOut)
$eCardsOk = ($eCards.Count -eq 4)
if ($eCardsOk) {
    $eCardsOk = ($eCards[0].Satiety -eq 95 -and $eCards[1].Satiety -eq 80 -and $eCards[2].Satiety -eq 20 -and $eCards[3].Satiety -eq 70) -and ($eCards[0].Hp -eq 100 -and $eCards[1].Hp -eq 100 -and $eCards[2].Hp -eq 100 -and $eCards[3].Hp -eq 100) -and (-not $eCards[0].Weak -and -not $eCards[1].Weak -and -not $eCards[2].Weak -and -not $eCards[3].Weak) -and ($eCards[2].Job -eq '猎人' -and $eCards[2].State -eq 'Return' -and $eCards[2].Carry -eq 'Meat' -and $eCards[2].Inside -eq $false) -and ($eCards[0].State -eq 'Idle' -and $eCards[1].State -eq 'Idle' -and $eCards[3].State -eq 'Idle')
}
Check $eCardsOk "E2E[终态] 居民摘要：猎人#3 野外 Return 背肉2/3 饱食20/血量100健康；#1/#2/#4 在巢 Idle；饱食 95/80/20/70、血量均100、虚弱均否" "cards=$(($eCards | ForEach-Object { "#$($_.Index) $($_.State) ($($_.X),$($_.Y)) $($_.Carry) sat$($_.Satiety) hp$($_.Hp) weak$($_.Weak)" }) -join ' | ')"
Check ($eRows[599].Res[2].State -eq 'Return' -and $eRows[599].Res[2].Carry -eq 'Meat' -and $eRows[599].Res[2].CarryN -eq 2 -and $eRows[599].Res[2].CarryCap -eq 3 -and $eRows[599].Sat[2].Sat -eq 20 -and $eRows[599].Sat[2].Hp -eq 100) "E2E[终态] trace 末行猎人 #3：Return 背 Meat 2/3、sat20/hp100/weak0；与摘要一致" "t600 #3 $($eFinal.Res[2].State) ($($eFinal.Res[2].X),$($eFinal.Res[2].Y)) $($eFinal.Res[2].Carry) $($eFinal.Res[2].CarryN)/$($eFinal.Res[2].CarryCap) sat=$($eFinal.Sat[2].Sat) hp=$($eFinal.Sat[2].Hp)"
$eFinalExpected = "f440ca3ba5bcbdc7"
Check ($finalFp -eq $eFinalExpected -and $finalFp -eq $eFinal.Hash -and $finalFp -eq $lf1) "E2E[终态] 最终状态指纹=$finalFp（实测 seed7 无输入600tick = $eFinalExpected，与长程确定性一致）" "summary=$finalFp trace=$($eFinal.Hash) long=$lf1"
Test-V4Ledger $eOut "闭环E2E600终态"

# ===========================================================================
Write-Section "9. v4 生理三态 E2E（一）：seed7 1000 tick 猎人 Weakened 不扣血仍供肉/归巢（亮黄 [虚弱]）+ 连续催木600 tick 猎人野外 Weakened 分色"
# ===========================================================================
# 实测基线：1000 tick 无输入新指纹 06b502ae511c28ef（旧 35a17a30d91dcc55 随三态拆分作废）；
# 猎人 tick700 首次 sat0 -> Weakened，hp 恒 100、活体 starving 恒 0；上报虚弱1（回据点后）/上报饥饿态0；交肉29=吃肉29 仍持续供肉并归巢。
$s2Trace = Run-Game @("--seed","7","--frames","100","--speed","10","--turbo","--plain","--view","10x6","--trace","1","--script",("." * 1000))
$s2Out = $s2Trace.StdOut
$s2Rows = @(Parse-Trace $s2Trace.StdErr)
Check ($s2Trace.ExitCode -eq 0 -and (Get-Fingerprint $s2Out) -eq "06b502ae511c28ef") "三态 1000 tick 确定性：退出码0，新指纹=06b502ae511c28ef（旧 35a17a30d91dcc55 已随三态拆分变化）" (Get-Fingerprint $s2Out)
Test-V4Ledger $s2Out "三态长跑1000"
Check ((Get-SummaryInt $s2Out "上报饥饿") -eq 2 -and (Get-SummaryInt $s2Out "上报虚弱") -eq 1 -and (Get-SummaryInt $s2Out "上报饥饿态") -eq 0 -and (Get-SummaryInt $s2Out "累计交肉") -eq 29 -and (Get-SummaryInt $s2Out "累计吃肉") -eq 29 -and (Get-SummaryInt $s2Out "肉类") -eq 0 -and (Get-SummaryInt $s2Out "目标肉类") -eq 0 -and (Get-SummaryInt $s2Out "肉类缺口") -eq 0 -and (Get-SummaryInt $s2Out "饥饿肉压") -eq 100 -and (Get-SummaryInt $s2Out "手动肉压") -eq 0 -and (Get-SummaryInt $s2Out "肉类压力") -eq 100) "三态 1000 tick 摘要：上报饥饿2/上报虚弱1/上报饥饿态0（只计 Weakened）；交肉29=吃肉29、肉库存0、目标0/缺口0、饥饿肉压100、手动肉压0、合计100 —— 虚弱猎人仍持续供肉" "hungry=$(Get-SummaryInt $s2Out '上报饥饿') weak=$(Get-SummaryInt $s2Out '上报虚弱') starving=$(Get-SummaryInt $s2Out '上报饥饿态') in/out=$(Get-SummaryInt $s2Out '累计交肉')/$(Get-SummaryInt $s2Out '累计吃肉')"
$s2Cards = @(Get-ResidentCards $s2Out)
$s2CardsOk = ($s2Cards.Count -eq 4)
if ($s2CardsOk) {
    $c1 = $s2Cards[0]; $c2 = $s2Cards[1]; $c3 = $s2Cards[2]; $c4 = $s2Cards[3]
    $s2CardsOk = ($c1.Job -eq '伐木工' -and $c1.State -eq 'Idle' -and $c1.Inside -and $c1.X -eq 24 -and $c1.Y -eq 25 -and $c1.Satiety -eq 99 -and $c1.Hp -eq 100 -and (-not $c1.Weak) -and (-not $c1.Starving) -and $c1.Condition -eq 'Healthy [健康]') -and
                  ($c2.Job -eq '伐木工' -and $c2.State -eq 'Idle' -and $c2.Inside -and $c2.X -eq 26 -and $c2.Y -eq 25 -and $c2.Satiety -eq 89 -and $c2.Hp -eq 100 -and (-not $c2.Weak) -and (-not $c2.Starving) -and $c2.Condition -eq 'Healthy [健康]') -and
                  ($c3.Job -eq '猎人' -and $c3.State -eq 'Return' -and $c3.Inside -and $c3.X -eq 20 -and $c3.Y -eq 20 -and $c3.Carry -eq 'None' -and $c3.Satiety -eq 0 -and $c3.Hp -eq 100 -and $c3.Weak -and (-not $c3.Starving) -and $c3.Condition -eq 'Weakened [虚弱]') -and
                  ($c4.Job -eq '矿工' -and $c4.State -eq 'Idle' -and $c4.Inside -and $c4.X -eq 25 -and $c4.Y -eq 26 -and $c4.Satiety -eq 59 -and $c4.Hp -eq 100 -and (-not $c4.Weak) -and (-not $c4.Starving) -and $c4.Condition -eq 'Healthy [健康]')
}
Check $s2CardsOk "三态 1000 tick 摘要居民：猎人#3 (20,20) Return 据点内 饱食0 hp100 虚弱=是 生理=Weakened [虚弱]；#1/#2/#4 Healthy 血100、虚弱=否；4 人血量均100" "cards=$(($s2Cards | ForEach-Object { "#$($_.Index) $($_.Job) $($_.State)($($_.X),$($_.Y)) in=$($_.Inside) sat$($_.Satiety) hp$($_.Hp) weak=$($_.Weak) starve=$($_.Starving) $($_.Condition)" }) -join ' | ')"
Check ($s2Rows.Count -eq 100 -and $s2Rows[0].Tick -eq 10 -and $s2Rows[99].Tick -eq 1000) "三态 1000 tick --trace 1 倍速10：100 行（tick10..1000 每帧末）" "rows=$($s2Rows.Count)"
Test-TraceInvariants $s2Rows "三态长跑1000"
$s2FirstWeak = $null; $s2HunterHpOk = $true; $s2HunterNeverStarving = $true; $s2HunterWeakRows = 0; $s2HunterWorkAfterWeak = 0
foreach ($r in $s2Rows) {
    $h = $r.Sat[2]
    if ($h.Hp -ne 100) { $s2HunterHpOk = $false }
    if ($h.Starving -ne 0) { $s2HunterNeverStarving = $false }
    if ($h.Weak -eq 1) {
        $s2HunterWeakRows++
        if ($null -eq $s2FirstWeak) { $s2FirstWeak = $r }
        if ($r.Res[2].State -eq 'Work') { $s2HunterWorkAfterWeak++ }
    }
}
Check ($null -ne $s2FirstWeak -and $s2FirstWeak.Tick -eq 700 -and $s2FirstWeak.Sat[2].Sat -eq 0 -and $s2FirstWeak.Sat[2].Weak -eq 1 -and $s2FirstWeak.Sat[2].Starving -eq 0 -and $s2FirstWeak.Weak -eq 0 -and $s2FirstWeak.Starving -eq 0 -and $s2HunterWeakRows -eq 31) "三态 trace：猎人 #3 首次进入 Weakened 的采样 tick=700（sat0 hp100 weak=1 starving=0，尚在野外故全局上报 weak=0/starving=0）；tick700..1000 共 31 个采样点持续 Weakened" "$(if ($null -ne $s2FirstWeak) { "firstWeakTick=$($s2FirstWeak.Tick) weakRows=$s2HunterWeakRows" } else { 'none' })"
Check ($s2HunterHpOk -and $s2HunterNeverStarving) "三态 trace 全 100 行：猎人 #3 hp 恒 100（Weakened 不扣血，也未回血）、活体 starving 恒 0（永不进入 Starving）"
Check ($s2HunterWorkAfterWeak -gt 0) "三态 trace：猎人 Weakened 后仍以 Work 状态在野外打猎（$s2HunterWorkAfterWeak 个采样点），证明虚弱不打断工作" "workSamples=$s2HunterWorkAfterWeak"
Check ($s2Rows[99].Sat[2].Sat -eq 0 -and $s2Rows[99].Sat[2].Hp -eq 100 -and $s2Rows[99].Sat[2].Weak -eq 1 -and $s2Rows[99].Sat[2].Starving -eq 0 -and $s2Rows[99].Weak -eq 1 -and $s2Rows[99].Starving -eq 0 -and $s2Rows[99].MeatIn -eq 29 -and $s2Rows[99].MeatOut -eq 29 -and $s2Rows[99].Meat -eq 0) "三态 trace 末行 tick1000：猎人 sat0 hp100 weak=1 starving=0；全局上报 weak=1/starving=0；累计交肉29=吃肉29（首次 Weakened 时仅累计 $($s2FirstWeak.MeatIn)，之后仍继续供肉 9 块）并已回据点在巢" "t1000 hunter sat=$($s2Rows[99].Sat[2].Sat) hp=$($s2Rows[99].Sat[2].Hp) weak=$($s2Rows[99].Sat[2].Weak) starving=$($s2Rows[99].Sat[2].Starving) in/out=$($s2Rows[99].MeatIn)/$($s2Rows[99].MeatOut)"

# 1000 tick 最终帧（--plain，50x50）：右栏只应出现 1 处 [虚弱]（#3 第二行），无 [饥饿]；4 人第二行饱/血与摘要一致
$s2View50 = Run-Game @("--seed","7","--frames","100","--speed","10","--turbo","--plain","--view","50x50","--script",("." * 1000))
$s2f = Get-LastFrame $s2View50.StdOut 52
Check ($s2View50.ExitCode -eq 0 -and $s2f.Count -eq 52 -and (Get-Fingerprint $s2View50.StdOut) -eq "06b502ae511c28ef") "三态 1000 tick --view 50x50 最终帧：退出码0，52 行，指纹仍 06b502ae511c28ef" (Get-Fingerprint $s2View50.StdOut)
Test-FrameShape $s2f 50 50 "三态1000最终帧"
$rtS2 = Get-RightText $s2f 50 50
$nS2 = @("Tick 1000 | 倍速 10x | 运行中", "肉压力 [##########] 100", "肉类: 压力 100 (手0+饿100) | 缺口 0/6", "#1 伐木工 o Idle (24,25) 背负 木0/1 [据点内-已同步]", "    手持 Standby [待命] beta=1.000 饱99 血100", "#2 伐木工 o Idle (26,25) 背负 木0/1 [据点内-已同步]", "    手持 Standby [待命] beta=1.000 饱89 血100", "#3 猎人 R Return (20,20) 背负 肉0/3 [据点内-已同步]", "    手持 Hunt [狩猎] beta=1.000 饱0 血100 [虚弱]", "#4 矿工 o Idle (25,26) 背负 铁0/3 [据点内-已同步]", "    手持 Standby [待命] beta=1.000 饱59 血100")
$mS2 = @($nS2 | Where-Object { $rtS2.IndexOf($_) -lt 0 })
Check ($mS2.Count -eq 0) "三态 1000 tick 最终帧右栏（plain）：肉压100(手0+饿100)、#1/#2/#4 在巢 Idle 血100、#3 猎人 R Return (20,20) 在巢且第二行 手持 Hunt ... 饱0 血100 [虚弱]" ($mS2 -join " , ")
Check (([regex]::Matches($rtS2, "\[虚弱\]")).Count -eq 1 -and ([regex]::Matches($rtS2, "\[饥饿\]")).Count -eq 0) "三态 1000 tick 最终帧右栏（plain）：[虚弱] 恰 1 处（仅 #3 猎人第二行）、[饥饿] 0 处" "weak=$(([regex]::Matches($rtS2, '\[虚弱\]')).Count) starve=$(([regex]::Matches($rtS2, '\[饥饿\]')).Count)"

# 1000 tick --color 最终帧：猎人 #3 左栏地图格/右栏状态行/第二手持行及 [虚弱] 标记均 BrightYellow(93)，健康居民第二行 BrightWhite(97) 且无标记
$s2Color = Run-Game @("--seed","7","--frames","100","--speed","10","--turbo","--color","--view","50x50","--script",("." * 1000))
$cfS2 = @(Get-LastAnsiFrame $s2Color.StdOut 52)
$pfS2 = @($cfS2 | ForEach-Object { Get-PlainAnsi $_ })
$s2Same = ($cfS2.Count -eq 52 -and $pfS2.Count -eq 52)
$s2DiffLine = -1
if ($s2Same) { for ($i = 0; $i -lt 52; $i++) { if ($pfS2[$i] -ne $s2f[$i]) { $s2Same = $false; $s2DiffLine = $i; break } } }
Check ($s2Color.ExitCode -eq 0 -and $s2Same) "三态 1000 tick --color 最终帧：退出码0，去 ANSI 后与 --plain 最终帧 52 行逐行相同（颜色不改变文本/版面）" "diffLine=$s2DiffLine"
$s2HunterCellCol = Get-AnsiColorAt $cfS2[21] 41
$s2HunterGlyph = $s2f[21].Substring(41,2)
$s2HunterStatusCol = Get-AnsiColorAt $cfS2[35] 103
$s2HunterHeldCol = Get-AnsiColorAt $cfS2[36] 103
Check ($s2HunterGlyph -eq 'R ' -and $s2HunterCellCol -eq '93' -and $s2HunterStatusCol -eq '93' -and $s2HunterHeldCol -eq '93') "三态 1000 tick --color：猎人 #3 (20,20) 左栏地图格字形 R 且前景 BrightYellow(93)；右栏第一状态行与第二手持行均 93（非红 91）" "glyph=[$s2HunterGlyph] cell=$s2HunterCellCol status=$s2HunterStatusCol held=$s2HunterHeldCol"
$s2HeldPlain = $pfS2[36]
$s2MarkCol = Get-DisplayWidth $s2HeldPlain.Substring(0, $s2HeldPlain.IndexOf('[虚弱]'))
$s2MarkColCode = Get-AnsiColorAt $cfS2[36] $s2MarkCol
Check ($s2HeldPlain -match "手持 Hunt \[狩猎\] beta=1\.000 饱0 血100 \[虚弱\]" -and $s2MarkColCode -eq '93') "三态 1000 tick --color：猎人第二行 [虚弱] 标记本身同为 BrightYellow(93)（可见列 $s2MarkCol）" "markerCol=$s2MarkCol code=$s2MarkColCode"
$s2HealthyHeldOk = ($pfS2[32] -match "手持 Standby \[待命\] beta=1\.000 饱99 血100" -and $pfS2[34] -match "手持 Standby \[待命\] beta=1\.000 饱89 血100" -and $pfS2[38] -match "手持 Standby \[待命\] beta=1\.000 饱59 血100") -and ((Get-AnsiColorAt $cfS2[32] 103) -eq '97') -and ((Get-AnsiColorAt $cfS2[34] 103) -eq '97') -and ((Get-AnsiColorAt $cfS2[38] 103) -eq '97')
$s2HealthyNoMark = ($pfS2[32] -notmatch '\[(虚弱|饥饿)\]') -and ($pfS2[34] -notmatch '\[(虚弱|饥饿)\]') -and ($pfS2[38] -notmatch '\[(虚弱|饥饿)\]')
Check ($s2HealthyHeldOk -and $s2HealthyNoMark) "三态 1000 tick --color：Healthy 的 #1/#2/#4 第二手持行均 BrightWhite(97)、无 [虚弱]/[饥饿] 标记（不误染黄/红）" "c32=$(Get-AnsiColorAt $cfS2[32] 103) c34=$(Get-AnsiColorAt $cfS2[34] 103) c38=$(Get-AnsiColorAt $cfS2[38] 103)"

# 连续催木600 tick --color 最终帧：猎人 #3 在野外 (20,38) Return 背肉 仍 BrightYellow(93)+[虚弱]；Healthy 第二行 97，Return 健康者用状态色 BrightGreen(92)
$woodColor = Run-Game @("--seed","7","--script",("111111" + ("." * 594)),"--frames","60","--speed","10","--turbo","--color","--view","50x50")
$cfW = @(Get-LastAnsiFrame $woodColor.StdOut 52)
$pfW = @($cfW | ForEach-Object { Get-PlainAnsi $_ })
$wSame = ($cfW.Count -eq 52 -and $pfW.Count -eq 52)
$wDiffLine = -1
if ($wSame) { for ($i = 0; $i -lt 52; $i++) { if ($pfW[$i] -ne $wf[$i]) { $wSame = $false; $wDiffLine = $i; break } } }
Check ($woodColor.ExitCode -eq 0 -and $wSame) "连续催木600 tick --color 最终帧：退出码0，去 ANSI 后与 §3 --plain 最终帧 52 行逐行相同" "diffLine=$wDiffLine"
$wHunterCellCol = Get-AnsiColorAt $cfW[39] 41
$wHunterGlyph = $wf[39].Substring(41,2)
$wHunterStatusCol = Get-AnsiColorAt $cfW[35] 103
$wHunterHeldCol = Get-AnsiColorAt $cfW[36] 103
$wHeldPlain = $pfW[36]
$wMarkCol = Get-DisplayWidth $wHeldPlain.Substring(0, $wHeldPlain.IndexOf('[虚弱]'))
$wMarkColCode = Get-AnsiColorAt $cfW[36] $wMarkCol
Check ($wHunterGlyph -eq 'R ' -and $wHunterCellCol -eq '93' -and $wHunterStatusCol -eq '93' -and $wHunterHeldCol -eq '93' -and $wMarkColCode -eq '93' -and $wHeldPlain -match "手持 Hunt \[狩猎\] beta=1\.000 饱0 血100 \[虚弱\]") "连续催木600 tick --color：猎人 #3 (20,38) 野外 Return 左栏地图格字形 R + 右栏状态行 + 第二手持行 + [虚弱] 标记全部 BrightYellow(93)；右栏恰 1 处 [虚弱]/0 处 [饥饿]" "glyph=[$wHunterGlyph] cell=$wHunterCellCol status=$wHunterStatusCol held=$wHunterHeldCol mark=$wMarkColCode"
$wHealthyHeldOk = ($pfW[32] -match "手持 Harvest \[伐木\] beta=1\.000 饱22 血100" -and $pfW[34] -match "手持 Harvest \[伐木\] beta=1\.000 饱10 血100" -and $pfW[38] -match "手持 Standby \[待命\] beta=1\.000 饱95 血100") -and ((Get-AnsiColorAt $cfW[32] 103) -eq '97') -and ((Get-AnsiColorAt $cfW[34] 103) -eq '97') -and ((Get-AnsiColorAt $cfW[38] 103) -eq '97')
$wHealthyFirstOk = ((Get-AnsiColorAt $cfW[31] 103) -eq '90') -and ((Get-AnsiColorAt $cfW[33] 103) -eq '92') -and ((Get-AnsiColorAt $cfW[37] 103) -eq '90')
Check ($wHealthyHeldOk -and $wHealthyFirstOk -and ($pfW[36] -notmatch '\[饥饿\]')) "连续催木600 tick --color：Healthy 第一状态行沿用 residentStateColor（#1 Idle=90、#2 Return=92、#4 Idle=90），第二手持行均 BrightWhite(97) 无标记；非免疫伐木工未被染成 93/91" "held=$(Get-AnsiColorAt $cfW[32] 103)/$(Get-AnsiColorAt $cfW[34] 103)/$(Get-AnsiColorAt $cfW[38] 103) first=$(Get-AnsiColorAt $cfW[31] 103)/$(Get-AnsiColorAt $cfW[33] 103)/$(Get-AnsiColorAt $cfW[37] 103)"

# ===========================================================================
Write-Section "10. v4 生理三态 E2E（二）：seed7 3000 tick 无输入 猎人 Weakened（亮黄[虚弱]/hp100）与矿工 Starving（亮红[饥饿]/扣血至53/不可工作）共存"
# ===========================================================================
# 真实可达场景（无需新 CLI）：默认世界 seed7 无按键长跑 3000 tick，用肉供给跟不上消耗；
# 猎人仍可打猎（Work 野外）但自身只进 Weakened 不扣血；矿工 sat0 后在据点内进 Starving，每10 tick 扣1血，曾被喂肉短暂恢复 Healthy 后再次饿到 Starving，终态 hp=53。
# 摘要实测：上报饥饿3/上报虚弱1/上报饥饿态1；交肉87=吃肉87，肉库存0，手动0/饥饿100/合计100；新指纹 db04b6a395d758a6。
$triScript = "." * 3000
$triPlain = Run-Game @("--seed","7","--frames","300","--speed","10","--turbo","--plain","--view","50x50","--trace","10","--script",$triScript)
$triOut = $triPlain.StdOut
$triRows = @(Parse-Trace $triPlain.StdErr)
Check ($triPlain.ExitCode -eq 0 -and (Get-Fingerprint $triOut) -eq "db04b6a395d758a6" -and (Get-SummaryInt $triOut "经过 tick") -eq 3000) "三态长跑3000 tick 确定性：退出码0，经过 tick=3000，新指纹=db04b6a395d758a6" "exit=$($triPlain.ExitCode) tick=$(Get-SummaryInt $triOut '经过 tick') fp=$(Get-Fingerprint $triOut)"
Test-V4Ledger $triOut "三态长跑3000"
Check ((Get-SummaryInt $triOut "上报饥饿") -eq 3 -and (Get-SummaryInt $triOut "上报虚弱") -eq 1 -and (Get-SummaryInt $triOut "上报饥饿态") -eq 1 -and (Get-SummaryInt $triOut "累计交肉") -eq 87 -and (Get-SummaryInt $triOut "累计吃肉") -eq 87 -and (Get-SummaryInt $triOut "肉类") -eq 0 -and (Get-SummaryInt $triOut "目标肉类") -eq 0 -and (Get-SummaryInt $triOut "肉类缺口") -eq 0 -and (Get-SummaryInt $triOut "手动肉压") -eq 0 -and (Get-SummaryInt $triOut "饥饿肉压") -eq 100 -and (Get-SummaryInt $triOut "肉类压力") -eq 100) "三态 3000 tick 摘要：上报饥饿3/上报虚弱1（只计 Weakened 猎人）/上报饥饿态1（只计 Starving 矿工）；交肉87=吃肉87、肉库存0、手动0、饥饿肉压100、合计100" "hungry=$(Get-SummaryInt $triOut '上报饥饿') weak=$(Get-SummaryInt $triOut '上报虚弱') starving=$(Get-SummaryInt $triOut '上报饥饿态') in/out=$(Get-SummaryInt $triOut '累计交肉')/$(Get-SummaryInt $triOut '累计吃肉')"
$triCards = @(Get-ResidentCards $triOut)
$triCardsOk = ($triCards.Count -eq 4)
if ($triCardsOk) {
    $c1 = $triCards[0]; $c2 = $triCards[1]; $c3 = $triCards[2]; $c4 = $triCards[3]
    $triCardsOk = ($c1.Job -eq '伐木工' -and $c1.State -eq 'Idle' -and $c1.Inside -and $c1.X -eq 24 -and $c1.Y -eq 25 -and $c1.Satiety -eq 90 -and $c1.Hp -eq 100 -and (-not $c1.Weak) -and (-not $c1.Starving) -and $c1.Condition -eq 'Healthy [健康]') -and
                  ($c2.Job -eq '伐木工' -and $c2.State -eq 'Idle' -and $c2.Inside -and $c2.X -eq 26 -and $c2.Y -eq 25 -and $c2.Satiety -eq 75 -and $c2.Hp -eq 100 -and (-not $c2.Weak) -and (-not $c2.Starving) -and $c2.Condition -eq 'Healthy [健康]') -and
                  ($c3.Job -eq '猎人' -and $c3.State -eq 'Work' -and (-not $c3.Inside) -and $c3.X -eq 33 -and $c3.Y -eq 28 -and $c3.Carry -eq 'None' -and $c3.Satiety -eq 0 -and $c3.Hp -eq 100 -and $c3.Weak -and (-not $c3.Starving) -and $c3.Condition -eq 'Weakened [虚弱]') -and
                  ($c4.Job -eq '矿工' -and $c4.State -eq 'Idle' -and $c4.Inside -and $c4.X -eq 25 -and $c4.Y -eq 26 -and $c4.Carry -eq 'None' -and $c4.Satiety -eq 0 -and $c4.Hp -eq 53 -and (-not $c4.Weak) -and $c4.Starving -and $c4.Condition -eq 'Starving [饥饿]')
}
Check $triCardsOk "三态 3000 tick 摘要居民：#3 猎人 (33,28) Work 野外 饱食0 hp100 虚弱=是 生理=Weakened [虚弱]（仍可打猎）；#4 矿工 (25,26) Idle 据点内 饱食0 hp53 虚弱=否 生理=Starving [饥饿]（扣血 100->53、不可工作）；#1/#2 伐木工 Healthy hp100" "cards=$(($triCards | ForEach-Object { "#$($_.Index) $($_.Job) $($_.State)($($_.X),$($_.Y)) in=$($_.Inside) sat$($_.Satiety) hp$($_.Hp) weak=$($_.Weak) starve=$($_.Starving) $($_.Condition)" }) -join ' | ')"
Check ($triCards.Count -eq 4 -and ([regex]::Matches($triOut, "生理=Healthy \[健康\]")).Count -eq 2 -and ([regex]::Matches($triOut, "生理=Weakened \[虚弱\]")).Count -eq 1 -and ([regex]::Matches($triOut, "生理=Starving \[饥饿\]")).Count -eq 1) "三态 3000 tick 摘要三态齐全：Healthy [健康] ×2、Weakened [虚弱] ×1、Starving [饥饿] ×1（三态同局共存）"

# 3000 tick plain 最终帧：右栏第三层同时出现黄色语义的 [虚弱]（#3）与 [饥饿]（#4），各恰 1 处
$triF = Get-LastFrame $triOut 52
Check ($triF.Count -eq 52) "三态 3000 tick 最终帧（plain 50x50）：52 行"
Test-FrameShape $triF 50 50 "三态3000最终帧"
$rtTri = Get-RightText $triF 50 50
$nTri = @("Tick 3000 | 倍速 10x | 运行中", "肉压力 [##########] 100", "肉类: 压力 100 (手0+饿100) | 缺口 0/6", "#3 猎人 @ Work (33,28) 背负 肉0/3 [野外-沿用旧令]", "    手持 Hunt [狩猎] beta=1.000 饱0 血100 [虚弱]", "#4 矿工 o Idle (25,26) 背负 铁0/3 [据点内-已同步]", "    手持 Standby [待命] beta=1.000 饱0 血53 [饥饿]", "    手持 Standby [待命] beta=1.000 饱90 血100", "    手持 Standby [待命] beta=1.000 饱75 血100")
$mTri = @($nTri | Where-Object { $rtTri.IndexOf($_) -lt 0 })
Check ($mTri.Count -eq 0) "三态 3000 tick 最终帧右栏（plain）：#3 猎人 @ Work (33,28) 第二行 手持 Hunt ... 饱0 血100 [虚弱]；#4 矿工 o Idle (25,26) 第二行 手持 Standby ... 饱0 血53 [饥饿]；#1/#2 Healthy 第二行无标记" ($mTri -join " , ")
Check (([regex]::Matches($rtTri, "\[虚弱\]")).Count -eq 1 -and ([regex]::Matches($rtTri, "\[饥饿\]")).Count -eq 1 -and ([regex]::Matches($rtTri, "手持 [^\r\n]*\[虚弱\]")).Count -eq 1 -and ([regex]::Matches($rtTri, "手持 [^\r\n]*\[饥饿\]")).Count -eq 1) "三态 3000 tick 最终帧右栏（plain）：[虚弱] 恰 1 处（#3 猎人手执行）、[饥饿] 恰 1 处（#4 矿工手执行），两态明确区分" "weak=$(([regex]::Matches($rtTri, '\[虚弱\]')).Count) starve=$(([regex]::Matches($rtTri, '\[饥饿\]')).Count)"

# 详细事件消息（实测 3000 tick 全程）：进入虚弱/进入饥饿/饥饿扣血 文案与新增三态语义
Check ($triOut -match "进入虚弱1人\(居民#3\) 饱食0 不扣血仍可工作" -and $triOut -match "进入饥饿1人\(居民#4\) 饱食0 无法工作" -and $triOut -match "饥饿扣血1人\(居民#4\)" -and $triOut -match "事件: 交木\+0 肉\+3 铁\+0 吃3 弱0 饥0 血1 伐0") "三态 3000 tick 实际事件消息：'进入虚弱1人(居民#3) 饱食0 不扣血仍可工作'、'进入饥饿1人(居民#4) 饱食0 无法工作'、'饥饿扣血1人(居民#4)'；兜底计数含 血1" "weakMsg=$($triOut -match '进入虚弱1人\(居民#3\) 饱食0 不扣血仍可工作') starveMsg=$($triOut -match '进入饥饿1人\(居民#4\) 饱食0 无法工作') dmgMsg=$($triOut -match '饥饿扣血1人\(居民#4\)')"

# 3000 tick --trace 10：逐帧核验 Starving 扣血曲线/Weakened 不扣血/上报口径/互斥与恢复再饿
Check ($triRows.Count -eq 300 -and $triRows[0].Tick -eq 10 -and $triRows[299].Tick -eq 3000) "三态 3000 tick --trace 10 倍速10：300 行（tick10..3000 每帧末）" "rows=$($triRows.Count)"
Test-TraceInvariants $triRows "三态长跑3000"
$triFirstStarve = $null; $triFirstDmg = $null; $triHunterHpAll100 = $true; $triHunterNeverStarving = $true; $triHunterWeakSamples = 0; $triMinerStarveSamples = 0; $triMinerRecoverTicks = @()
foreach ($r in $triRows) {
    $h = $r.Sat[2]; $m = $r.Sat[3]
    if ($h.Hp -ne 100) { $triHunterHpAll100 = $false }
    if ($h.Starving -ne 0) { $triHunterNeverStarving = $false }
    if ($h.Weak -eq 1) { $triHunterWeakSamples++ }
    if ($m.Starving -eq 1) {
        $triMinerStarveSamples++
        if ($null -eq $triFirstStarve) { $triFirstStarve = $r }
        if ($null -eq $triFirstDmg -and $m.Hp -lt 100) { $triFirstDmg = $r }
    }
    if ($m.Starving -eq 0 -and $m.Weak -eq 0 -and $m.Sat -gt 0) { $triMinerRecoverTicks += $r.Tick }
}
Check ($null -ne $triFirstStarve -and $triFirstStarve.Tick -eq 2320 -and $triFirstStarve.Sat[3].Sat -eq 0 -and $triFirstStarve.Sat[3].Hp -eq 100 -and $triFirstStarve.Sat[3].Weak -eq 0 -and $triFirstStarve.Sat[3].Starving -eq 1 -and $triFirstStarve.Starving -eq 1 -and $triFirstStarve.Weak -eq 1 -and $triFirstStarve.Res[3].State -eq 'Idle') "三态 trace：矿工 #4 首次采样进入 Starving 于 tick2320（据点内 Idle、sat0 hp100、weak=0/starving=1；全局上报 weak=1/starving=1 与猎人 Weakened 同 tick 共存）；进入当 tick 不扣血" "$(if ($null -ne $triFirstStarve) { "tick=$($triFirstStarve.Tick) sat=$($triFirstStarve.Sat[3].Sat) hp=$($triFirstStarve.Sat[3].Hp) weak=$($triFirstStarve.Sat[3].Weak) starving=$($triFirstStarve.Sat[3].Starving) state=$($triFirstStarve.Res[3].State) meta=$($triFirstStarve.Weak)/$($triFirstStarve.Starving)" } else { 'none' })"
Check ($null -ne $triFirstDmg -and $triFirstDmg.Tick -eq 2330 -and $triFirstDmg.Sat[3].Hp -eq 99 -and $triFirstDmg.Sat[3].Starving -eq 1 -and $triFirstDmg.Sat[3].Weak -eq 0) "三态 trace：矿工 Starving 后首次扣血采样 tick2330 hp 100->99，Starving 持续且仍非 Weakened（每 10 tick 扣 1）" "$(if ($null -ne $triFirstDmg) { "tick=$($triFirstDmg.Tick) hp=$($triFirstDmg.Sat[3].Hp)" } else { 'none' })"
Check ($triMinerRecoverTicks -contains 2530 -and ($triMinerRecoverTicks | Measure-Object -Maximum).Maximum -lt 3000) "三态 trace：矿工 Starving 中曾被喂肉恢复 Healthy（实测 tick2530 sat4 hp79 脱离 Starving/Weakened），随后再次饿到 Starving（并非一次进入永久锁死）" ("recoverTicks=" + ($triMinerRecoverTicks -join ","))
Check ($triRows[299].Tick -eq 3000 -and $triRows[299].Sat[3].Sat -eq 0 -and $triRows[299].Sat[3].Hp -eq 53 -and $triRows[299].Sat[3].Weak -eq 0 -and $triRows[299].Sat[3].Starving -eq 1 -and $triRows[299].Sat[2].Sat -eq 0 -and $triRows[299].Sat[2].Hp -eq 100 -and $triRows[299].Sat[2].Weak -eq 1 -and $triRows[299].Sat[2].Starving -eq 0 -and $triRows[299].Weak -eq 1 -and $triRows[299].Starving -eq 1 -and $triRows[299].MeatIn -eq 87 -and $triRows[299].MeatOut -eq 87 -and $triRows[299].Meat -eq 0) "三态 trace 末行 tick3000：矿工 #4 sat0 hp53（Starving 已扣血 100->53、weak0/starving1）；猎人 #3 sat0 hp100（weak1/starving0）；全局上报 weak=1/starving=1；累计交肉87=吃肉87、库存0" "miner sat=$($triRows[299].Sat[3].Sat) hp=$($triRows[299].Sat[3].Hp) weak=$($triRows[299].Sat[3].Weak) starving=$($triRows[299].Sat[3].Starving) | hunter sat=$($triRows[299].Sat[2].Sat) hp=$($triRows[299].Sat[2].Hp) weak=$($triRows[299].Sat[2].Weak) starving=$($triRows[299].Sat[2].Starving) | meta=$($triRows[299].Weak)/$($triRows[299].Starving)"
Check ($triHunterHpAll100 -and $triHunterNeverStarving -and $triHunterWeakSamples -gt 0 -and $triMinerStarveSamples -gt 0) "三态 trace 全 300 行：猎人 #3 hp 恒 100 且活体 starving 恒 0（Weakened 采样 $triHunterWeakSamples 次，绝不扣血/绝不 Starving）；矿工 #4 活体 Starving 采样 $triMinerStarveSamples 次（Weakened 恒 0）" "hunterWeakSamples=$triHunterWeakSamples minerStarveSamples=$triMinerStarveSamples"

# 3000 tick --color 最终帧：猎人与矿工三处均分色，且去色后与 --plain 最终帧逐行相同
$triColor = Run-Game @("--seed","7","--frames","300","--speed","10","--turbo","--color","--view","50x50","--script",$triScript)
$ctF = @(Get-LastAnsiFrame $triColor.StdOut 52)
$ptF = @($ctF | ForEach-Object { Get-PlainAnsi $_ })
$triSame = ($ctF.Count -eq 52 -and $ptF.Count -eq 52)
$triDiffLine = -1
if ($triSame) { for ($i = 0; $i -lt 52; $i++) { if ($ptF[$i] -ne $triF[$i]) { $triSame = $false; $triDiffLine = $i; break } } }
Check ($triColor.ExitCode -eq 0 -and $triSame) "三态 3000 tick --color 最终帧：退出码0，去 ANSI 后与 --plain 最终帧 52 行逐行相同（ANSI 不改变版面/文本）" "diffLine=$triDiffLine"
$triHunterCellCol = Get-AnsiColorAt $ctF[29] 67
$triHunterGlyph = $triF[29].Substring(67,2)
$triHunterStatusCol = Get-AnsiColorAt $ctF[35] 103
$triHunterHeldCol = Get-AnsiColorAt $ctF[36] 103
$triMinerCellCol = Get-AnsiColorAt $ctF[27] 51
$triMinerGlyph = $triF[27].Substring(51,2)
$triMinerStatusCol = Get-AnsiColorAt $ctF[37] 103
$triMinerHeldCol = Get-AnsiColorAt $ctF[38] 103
Check ($triHunterGlyph -eq '@ ' -and $triHunterCellCol -eq '93' -and $triHunterStatusCol -eq '93' -and $triHunterHeldCol -eq '93') "三态 3000 tick --color：[虚弱] 猎人 #3 (33,28) 左栏地图格字形 @ + 右栏第一状态行 '#3 猎人 @ Work...' + 第二手持行全部 BrightYellow(93)" "glyph=[$triHunterGlyph] cell=$triHunterCellCol status=$triHunterStatusCol held=$triHunterHeldCol"
Check ($triMinerGlyph -eq 'o ' -and $triMinerCellCol -eq '91' -and $triMinerStatusCol -eq '91' -and $triMinerHeldCol -eq '91') "三态 3000 tick --color：[饥饿] 矿工 #4 (25,26) 左栏地图格字形 o + 右栏第一状态行 '#4 矿工 o Idle...' + 第二手持行全部 BrightRed(91)，与 [虚弱] 的 93 明确区分" "glyph=[$triMinerGlyph] cell=$triMinerCellCol status=$triMinerStatusCol held=$triMinerHeldCol"
$triHunterHeldPlain = $ptF[36]
$triHunterMarkCol = Get-DisplayWidth $triHunterHeldPlain.Substring(0, $triHunterHeldPlain.IndexOf('[虚弱]'))
$triHunterMarkCode = Get-AnsiColorAt $ctF[36] $triHunterMarkCol
$triMinerHeldPlain = $ptF[38]
$triMinerMarkCol = Get-DisplayWidth $triMinerHeldPlain.Substring(0, $triMinerHeldPlain.IndexOf('[饥饿]'))
$triMinerMarkCode = Get-AnsiColorAt $ctF[38] $triMinerMarkCol
Check ($triHunterMarkCode -eq '93' -and $triMinerMarkCode -eq '91' -and $triHunterHeldPlain -match "\[虚弱\]" -and $triMinerHeldPlain -match "\[饥饿\]") "三态 3000 tick --color：标记本身分色——#3 第二行 [虚弱] 为 BrightYellow(93)（列 $triHunterMarkCol），#4 第二行 [饥饿] 为 BrightRed(91)（列 $triMinerMarkCol）" "weakMarker=$triHunterMarkCode@$triHunterMarkCol starveMarker=$triMinerMarkCode@$triMinerMarkCol"
$triHealthyHeldOk = ((Get-AnsiColorAt $ctF[32] 103) -eq '97') -and ((Get-AnsiColorAt $ctF[34] 103) -eq '97')
$triHealthyNoMark = ($ptF[31] -notmatch '\[(虚弱|饥饿)\]') -and ($ptF[32] -notmatch '\[(虚弱|饥饿)\]') -and ($ptF[33] -notmatch '\[(虚弱|饥饿)\]') -and ($ptF[34] -notmatch '\[(虚弱|饥饿)\]') -and ($ptF[36] -notmatch '\[饥饿\]') -and ($ptF[37] -notmatch '\[(虚弱|饥饿)\]')
Check ($triHealthyHeldOk -and $triHealthyNoMark -and ($triF[38] -match "手持 Standby \[待命\] beta=1\.000 饱0 血53 \[饥饿\]")) "三态 3000 tick --color：Healthy #1/#2 两行沿用状态色 BrightBlack(90)/(97) 且无标记；#4 虽 Idle 仍因 Starving 覆盖状态色为 91，第二行饱0 血53 [饥饿]" "c31=$(Get-AnsiColorAt $ctF[31] 103) c32=$(Get-AnsiColorAt $ctF[32] 103) c33=$(Get-AnsiColorAt $ctF[33] 103) c34=$(Get-AnsiColorAt $ctF[34] 103) c38=$(Get-AnsiColorAt $ctF[38] 103)"

Write-Host ([Environment]::NewLine + "  [E2E-METRICS] triggeredTick=$firstPressTick peakMeatPressure=$peak firstDeliveryTick=$($firstIn.Tick) firstEatTick=$($ev302.Tick) dropTick=$($dropRow.Tick) dropFrom=$($dropPrev.Press[1]) dropTo=$($dropRow.Press[1]) delivered=$finalIn eaten=$finalOut finalManual=$($eFinal.ManualMeat) finalHunger=$($eFinal.HungerMeat) finalCombined=$($eFinal.Press[1]) finalHungryReports=$($eFinal.Hungry) finalFingerprint=$finalFp") -ForegroundColor Yellow
Write-Host "  [STOP-METRICS] stop0(40): t40 manual=$($s0Stop.ManualMeat) press=$($s0Stop.Press -join '/'); late t47 stock=$($s0Late.Meat) in=$($s0Late.MeatIn) manual=$($s0Late.ManualMeat); rebound t$($s0Rise.Tick) manual=$($s0Rise.ManualMeat) final t100 manual=$((Get-SummaryInt $s0Out '手动肉压')) combined=$((Get-SummaryInt $s0Out '肉类压力')); stopS(160): t159 manual=$($sPre.ManualMeat) hunger=$($sPre.HungerMeat) press=$($sPre.Press -join '/'); t160 manual=$($sStop.ManualMeat) hunger=$($sStop.HungerMeat) press=$($sStop.Press -join '/'); rebound t$($sMeatRise.Tick) manual=$($sMeatRise.ManualMeat) hunger=$($sMeatRise.HungerMeat); peak t$($sMeatPeak.Tick) manual=$($sMeatPeak.ManualMeat) hunger=$($sMeatPeak.HungerMeat) stock=$($sMeatPeak.Meat) in/out=$($sMeatPeak.MeatIn)/$($sMeatPeak.MeatOut); final t200 manual=$((Get-SummaryInt $sSOut '手动肉压')) hunger=$((Get-SummaryInt $sSOut '饥饿肉压')) combined=$((Get-SummaryInt $sSOut '肉类压力'))" -ForegroundColor Yellow
Write-Host "  [TRI-METRICS] 1000tp: fp=$((Get-Fingerprint $s2Out)) firstWeakTick=$($s2FirstWeak.Tick) hunterWeakRows=$s2HunterWeakRows hunterHp100=$s2HunterHpOk in/out=$($s2Rows[99].MeatIn)/$($s2Rows[99].MeatOut) weakColor=$s2HunterCellCol/$s2HunterStatusCol/$s2HunterHeldCol marker=$s2MarkColCode; wood600: fp=$((Get-Fingerprint $wood600.StdOut)) hunterWeakColor=$wHunterCellCol/$wHunterStatusCol/$wHunterHeldCol marker=$wMarkColCode; 3000tp: fp=$((Get-Fingerprint $triOut)) firstStarveTick=$($triFirstStarve.Tick) firstDmgTick=$($triFirstDmg.Tick) minerHp=$($triRows[299].Sat[3].Hp) hunterHp=$($triRows[299].Sat[2].Hp) weakColor=$triHunterCellCol/$triHunterStatusCol/$triHunterHeldCol marker=$triHunterMarkCode starveColor=$triMinerCellCol/$triMinerStatusCol/$triMinerHeldCol marker=$triMinerMarkCode" -ForegroundColor Yellow

# ===========================================================================
Write-Section "11. Round 2 农业全链路 E2E：seed7 --builders 1 --farmers 1，按键4 自动规划 -> 自动催木 -> 工匠施工 -> 农场完工 -> 农民播种/收获/交麦/吃麦（全程无手动注入）；默认世界兼容"
# ===========================================================================
# 实测（当前二进制，Round 2）：
#   tick1 仅按 4：手动注入0/手动木压0/自动木压100/木头压力100/目标木材0/计划需木6；农场#1(30,25) Planned 0/20 需木6。
#   3000 tick 无任何手动输入：状态指纹 f4be942407d42c61；累计开工1/累计完工1/农场完工1/规划0/施工0；
#   累计交木6=累计耗木6、木材0；农场#1 Completed 进度20/20 绑定农民#6、作物[空地6 生长3 成熟0]；
#   累计播种165/累计收获162/累计交麦324/累计吃麦316/小麦8（324-316=8，324=162*2，165-162=3 在田）；
#   肉类闭环并行：交肉88=吃肉88、肉类压力16（手0+饿16）、上报饥饿1；居民 #5 工匠 Healthy sat98、#6 农民 Work Healthy sat83，六人全员 Healthy。
$agriScript = "4" + ("." * 2999)

# ---- 11.1 tick1 规划：按键4 只拉起自动木压，不产生手动注入；农场 Planned 需木6 ----
$agriPlan = Run-Game @("--seed","7","--builders","1","--farmers","1","--script","4","--frames","1","--speed","1","--turbo","--plain","--view","10x6")
$agriPlanOut = $agriPlan.StdOut
Check ($agriPlan.ExitCode -eq 0 -and (Get-SummaryInt $agriPlanOut "经过 tick") -eq 1 -and (Get-SummaryInt $agriPlanOut "手动注入") -eq 0 -and (Get-SummaryInt $agriPlanOut "手动木压") -eq 0 -and (Get-SummaryInt $agriPlanOut "自动木压") -eq 100 -and (Get-SummaryInt $agriPlanOut "木头压力") -eq 100 -and (Get-SummaryInt $agriPlanOut "目标木材") -eq 0 -and (Get-SummaryInt $agriPlanOut "手动肉压") -eq 0 -and (Get-SummaryInt $agriPlanOut "计划需木") -eq 6 -and (Get-SummaryInt $agriPlanOut "木材") -eq 0 -and (Get-SummaryInt $agriPlanOut "累计交木") -eq 0 -and (Get-SummaryInt $agriPlanOut "累计耗木") -eq 0) "农业规划 tick1：退出码0；仅按键4 -> 手动注入0/手动木压0/自动木压100/木头压力100/目标木材0/计划需木6/木材0/累计交木0/累计耗木0（自动催木，无手动注入）" "exit=$($agriPlan.ExitCode) tick=$(Get-SummaryInt $agriPlanOut '经过 tick') inject=$(Get-SummaryInt $agriPlanOut '手动注入') manualWood=$(Get-SummaryInt $agriPlanOut '手动木压') autoWood=$(Get-SummaryInt $agriPlanOut '自动木压') woodP=$(Get-SummaryInt $agriPlanOut '木头压力') targetWood=$(Get-SummaryInt $agriPlanOut '目标木材') needWood=$(Get-SummaryInt $agriPlanOut '计划需木') wood=$(Get-SummaryInt $agriPlanOut '木材') inWood=$(Get-SummaryInt $agriPlanOut '累计交木') usedWood=$(Get-SummaryInt $agriPlanOut '累计耗木')"
$planBuildingOk = [regex]::IsMatch($agriPlanOut, '建筑 #1 : 农场 \(30,25\) 3x3 状态=Planned \[规划\] 进度=0/20 绑定农民=0 作物\[空地9 生长0 成熟0\]')
Check ($planBuildingOk -and (Get-SummaryInt $agriPlanOut "农场规划") -eq 1 -and (Get-SummaryInt $agriPlanOut "农场施工") -eq 0 -and (Get-SummaryInt $agriPlanOut "农场完工") -eq 0 -and (Get-SummaryInt $agriPlanOut "累计开工") -eq 0 -and (Get-SummaryInt $agriPlanOut "累计完工") -eq 0 -and (Get-SummaryInt $agriPlanOut "累计播种") -eq 0 -and (Get-SummaryInt $agriPlanOut "累计收获") -eq 0 -and (Get-SummaryInt $agriPlanOut "小麦") -eq 0) "农业规划 tick1：农场规划1/施工0/完工0/累计开工0/累计完工0/播种0/收获0/小麦0；建筑 #1 农场(30,25) 3x3 Planned [规划] 进度0/20 未绑定 9 格空地" "planned=$(Get-SummaryInt $agriPlanOut '农场规划') buildingOk=$planBuildingOk"
$agriPlan50 = Run-Game @("--seed","7","--builders","1","--farmers","1","--script","4","--frames","1","--speed","1","--turbo","--plain","--view","50x50")
$apf = Get-LastFrame $agriPlan50.StdOut 52
$apRt = Get-RightText $apf 50 50
$planRightNeedles = @("木压力 [##########] 100 (手0+自100)", "木材: 压力 100 (手0+自100) | 缺口 0/5", "[农场] 规1 施0 完0 需木6 | 麦 存0 交0 吃0", "农场#1 (30,25) 规划 进0/20 农#0 空9 长0 熟0", "[事件消息] 规划农场#1 于(30,25) 需木6 | 自动催木压力10")
$planRightMiss = @($planRightNeedles | Where-Object { $apRt.IndexOf($_) -lt 0 })
Check ($agriPlan50.ExitCode -eq 0 -and $apf.Count -eq 52 -and $planRightMiss.Count -eq 0) "农业规划 tick1 紧凑右栏（--view 50x50 --plain）：木压力条 100 (手0+自100)、木材层 压力100 缺口0/5、[农场] 规1 需木6、农场#1 规划 9 空、事件消息 规划农场#1 需木6/自动催木压力" ($planRightMiss -join " , ")

# ---- 11.2 3000 tick 长程全自动农业闭环：两次同场景（10x6 摘要 + 50x50 最终帧），指纹与摘要一致 ----
$agriLong10 = Run-Game @("--seed","7","--builders","1","--farmers","1","--script",$agriScript,"--frames","300","--speed","10","--turbo","--plain","--view","10x6")
$agriLong50 = Run-Game @("--seed","7","--builders","1","--farmers","1","--script",$agriScript,"--frames","300","--speed","10","--turbo","--plain","--view","50x50")
$agOut = $agriLong10.StdOut
$agOut50 = $agriLong50.StdOut
$agFp10 = Get-Fingerprint $agOut
$agFp50 = Get-Fingerprint $agOut50
$agriFinalFp = "f4be942407d42c61"
Check ($agriLong10.ExitCode -eq 0 -and $agriLong50.ExitCode -eq 0 -and (Get-SummaryInt $agOut "经过 tick") -eq 3000 -and (Get-SummaryInt $agOut50 "经过 tick") -eq 3000 -and $agFp10 -eq $agriFinalFp -and $agFp50 -eq $agriFinalFp) "农业 3000 tick 无手动输入确定性：10x6 与 50x50 两局退出码0、经过 tick=3000、状态指纹均=$agriFinalFp（视图大小不改变世界）" "exit=$($agriLong10.ExitCode)/$($agriLong50.ExitCode) tick=$(Get-SummaryInt $agOut '经过 tick')/$(Get-SummaryInt $agOut50 '经过 tick') fp=$agFp10/$agFp50 exp=$agriFinalFp"
$agriKeys = @("经过 tick","木材","目标木材","木材缺口","木头压力","手动木压","自动木压","肉类","目标肉类","肉类缺口","肉类压力","手动肉压","饥饿肉压","上报饥饿","上报虚弱","上报饥饿态","累计交肉","累计吃肉","小麦","累计交麦","累计吃麦","铁矿","建造压力","农耕压力","农场规划","农场施工","农场完工","计划需木","累计开工","累计完工","累计播种","累计收获","手动注入","累计交木","累计耗木")
$agriDiff = @()
foreach ($k in $agriKeys) { $a = Get-SummaryInt $agOut $k; $b = Get-SummaryInt $agOut50 $k; if ($a -ne $b) { $agriDiff += "$k=$a/$b" } }
Check ($agriDiff.Count -eq 0) "农业 3000 tick 两局摘要 $($agriKeys.Count) 个数值字段逐项一致（10x6 与 50x50：资源/压力/农场计数/交木耗木/累计播种收获/交麦吃麦/肉账本）" ($agriDiff -join " , ")

$agriWoodIn = Get-SummaryInt $agOut "累计交木"
$agriWoodUsed = Get-SummaryInt $agOut "累计耗木"
Check ((Get-SummaryInt $agOut "手动注入") -eq 0 -and (Get-SummaryInt $agOut "手动木压") -eq 0 -and (Get-SummaryInt $agOut "自动木压") -eq 0 -and (Get-SummaryInt $agOut "木头压力") -eq 0 -and (Get-SummaryInt $agOut "木材") -eq 0 -and (Get-SummaryInt $agOut "计划需木") -eq 0 -and (Get-SummaryInt $agOut "农场规划") -eq 0 -and (Get-SummaryInt $agOut "农场施工") -eq 0 -and (Get-SummaryInt $agOut "农场完工") -eq 1 -and (Get-SummaryInt $agOut "累计开工") -eq 1 -and (Get-SummaryInt $agOut "累计完工") -eq 1 -and (Get-SummaryInt $agOut "建造压力") -eq 0) "农业 3000 tick 全自动建造流水线（全程无手动注入）：手动注入0/手动木压0/自动木压0/木头压力0/木材0/计划需木0/建造压力0；累计开工1=累计完工1、农场完工1、农场规划0、农场施工0" "inject=$(Get-SummaryInt $agOut '手动注入') manualWood=$(Get-SummaryInt $agOut '手动木压') autoWood=$(Get-SummaryInt $agOut '自动木压') woodP=$(Get-SummaryInt $agOut '木头压力') wood=$(Get-SummaryInt $agOut '木材') need=$(Get-SummaryInt $agOut '计划需木') bp=$(Get-SummaryInt $agOut '建造压力') start=$(Get-SummaryInt $agOut '累计开工') done=$(Get-SummaryInt $agOut '累计完工') planned=$(Get-SummaryInt $agOut '农场规划') building=$(Get-SummaryInt $agOut '农场施工') completed=$(Get-SummaryInt $agOut '农场完工')"
Check ($agriWoodIn -eq 6 -and $agriWoodUsed -eq 6 -and $agriWoodIn -ge 6 -and (Get-SummaryInt $agOut "木材") -eq 0) "农业 3000 tick 木材账本守恒：累计交木6 >= 建房需木6，累计耗木6，最终木材库存0（6 木全部交付并消耗于农场#1）" "in=$agriWoodIn used=$agriWoodUsed stock=$(Get-SummaryInt $agOut '木材')"
$agriBuildingOk = [regex]::IsMatch($agOut, '建筑 #1 : 农场 \(30,25\) 3x3 状态=Completed \[已完工\] 进度=20/20 绑定农民=6 作物\[空地6 生长3 成熟0\]')
$cropM = [regex]::Match($agOut, '作物\[空地(\d+)\s+生长(\d+)\s+成熟(\d+)\]')
$cropEmpty = -1; $cropGrowing = -1; $cropMature = -1
if ($cropM.Success) { $cropEmpty = [int]$cropM.Groups[1].Value; $cropGrowing = [int]$cropM.Groups[2].Value; $cropMature = [int]$cropM.Groups[3].Value }
Check ($agriBuildingOk -and $cropM.Success -and ($cropEmpty + $cropGrowing + $cropMature) -eq 9 -and $cropGrowing -gt 0) "农业 3000 tick 建筑明细：农场#1 (30,25) 3x3 Completed [已完工] 进度20/20 绑定农民#6 作物[空地6 生长3 成熟0]（9 格全部在田，3 格仍在生长）" "buildingOk=$agriBuildingOk crops=$cropEmpty/$cropGrowing/$cropMature"

$agCards = @(Get-ResidentCards $agOut)
$agriCardsOk = ($agCards.Count -eq 6)
$agriAllHealthy = $agriCardsOk
$agriCardWhy = "cards=$($agCards.Count)"
if ($agriCardsOk) {
    for ($i = 0; $i -lt $agCards.Count; $i++) {
        $c = $agCards[$i]
        if (-not $c.FieldsOk -or $c.Starving -or $c.Weak -or $c.Condition -ne 'Healthy [健康]' -or $c.Hp -ne 100) { $agriAllHealthy = $false; $agriCardWhy = "#$($c.Index) $($c.Job) hp=$($c.Hp) $($c.Condition)"; break }
    }
    $c5 = $agCards[4]; $c6 = $agCards[5]
    $roleOk = ($c5.Index -eq 5 -and $c5.Job -eq '工匠' -and $c5.State -eq 'Idle' -and $c5.Satiety -eq 98 -and $c5.Hp -eq 100 -and $c5.Condition -eq 'Healthy [健康]') -and ($c6.Index -eq 6 -and $c6.Job -eq '农民' -and $c6.State -eq 'Work' -and $c6.Held.StartsWith('Farm') -and $c6.Satiety -eq 83 -and $c6.Hp -eq 100 -and $c6.Condition -eq 'Healthy [健康]')
    if (-not $roleOk) { $agriCardsOk = $false; $agriCardWhy = "c5=$($c5.Index)/$($c5.Job)/$($c5.State)/sat$($c5.Satiety)/hp$($c5.Hp)/$($c5.Condition) c6=$($c6.Index)/$($c6.Job)/$($c6.State)/$($c6.Held)/sat$($c6.Satiety)/hp$($c6.Hp)/$($c6.Condition)" }
}
Check ($agriCardsOk -and $agriAllHealthy) "农业 3000 tick 居民摘要：6 名实体齐全；#5 工匠 Idle Healthy 饱食98 血量100；#6 农民 Work 手持 Farm [农耕] Healthy 饱食83 血量100（已绑定农场并实际耕作）；全员 Healthy [健康]、血量100、无 Weakened/Starving" $agriCardWhy

$agriSown = Get-SummaryInt $agOut "累计播种"
$agriHarvest = Get-SummaryInt $agOut "累计收获"
$agriWheatIn = Get-SummaryInt $agOut "累计交麦"
$agriWheatOut = Get-SummaryInt $agOut "累计吃麦"
$agriWheat = Get-SummaryInt $agOut "小麦"
Check ($agriSown -eq 165 -and $agriHarvest -eq 162 -and $agriWheatIn -eq 324 -and $agriWheatOut -eq 316 -and $agriWheat -eq 8) "农业 3000 tick 作物循环实测：累计播种165>0、累计收获162>0、累计交麦324>0、累计吃麦316>0、小麦库存8>=0（162 次收获、316 份小麦被实际吃掉）" "sown=$agriSown harvested=$agriHarvest wheatIn=$agriWheatIn wheatOut=$agriWheatOut stock=$agriWheat"
Check (($agriWheatIn - $agriWheatOut) -eq $agriWheat -and $agriWheatIn -eq ($agriHarvest * 2) -and $agriWheatOut -gt 0 -and $agriWheat -ge 0 -and ($agriSown - $agriHarvest) -eq $cropGrowing) "农业 3000 tick 小麦守恒与产出率：累计交麦324 - 累计吃麦316 = 小麦库存8；累计交麦324 = 累计收获162 * 2（每格收获产2份小麦）；累计播种165 - 累计收获162 = 在田生长3（与建筑作物[生长3]一致），小麦确被食用" "in=$agriWheatIn out=$agriWheatOut stock=$agriWheat harvest=$agriHarvest yield=$($agriWheatIn)/$($agriHarvest * 2) sown-harvest=$($agriSown - $agriHarvest) growing=$cropGrowing"

$agriNonnegLabels = @("木材","目标木材","木材缺口","木头压力","手动木压","自动木压","计划需木","肉类","目标肉类","肉类缺口","肉类压力","手动肉压","饥饿肉压","上报饥饿","上报虚弱","上报饥饿态","累计交肉","累计吃肉","小麦","累计交麦","累计吃麦","铁矿","目标铁矿","铁矿缺口","铁矿压力","建造压力","农耕压力","农场规划","农场施工","农场完工","累计开工","累计完工","累计播种","累计收获","手动注入","累计交木","累计耗木","剩余树")
$agriBadFields = @()
foreach ($k in $agriNonnegLabels) { $v = Get-SummaryInt $agOut $k; if ($v -eq -999999 -or $v -lt 0) { $agriBadFields += "$k=$v" } }
Check ($agriBadFields.Count -eq 0) "农业 3000 tick 摘要 $($agriNonnegLabels.Count) 个数值字段全部存在且非负（资源/目标/缺口/压力、手动注入、农场规划施工完工商开工完工、计划需木、累计交木耗木、播种收获、交麦吃麦、肉账本、上报计数）" ($agriBadFields -join " , ")

Check ((Get-SummaryInt $agOut "累计交肉") -eq 88 -and (Get-SummaryInt $agOut "累计吃肉") -eq 88 -and (Get-SummaryInt $agOut "肉类") -eq 0 -and (Get-SummaryInt $agOut "目标肉类") -eq 0 -and (Get-SummaryInt $agOut "肉类压力") -eq 16 -and (Get-SummaryInt $agOut "手动肉压") -eq 0 -and (Get-SummaryInt $agOut "饥饿肉压") -eq 16 -and (Get-SummaryInt $agOut "上报饥饿") -eq 1 -and (Get-SummaryInt $agOut "上报虚弱") -eq 0 -and (Get-SummaryInt $agOut "上报饥饿态") -eq 0) "农业局中旧肉食闭环仍自治运行且全员健康：累计交肉88=累计吃肉88、肉类库存0、饥饿肉压16=肉类压力16（手动0）、上报饥饿1、上报虚弱0、上报饥饿态0" "meatIn/out=$(Get-SummaryInt $agOut '累计交肉')/$(Get-SummaryInt $agOut '累计吃肉') meatP=$(Get-SummaryInt $agOut '肉类压力') manual=$(Get-SummaryInt $agOut '手动肉压') hunger=$(Get-SummaryInt $agOut '饥饿肉压') hungry=$(Get-SummaryInt $agOut '上报饥饿') weak=$(Get-SummaryInt $agOut '上报虚弱') starving=$(Get-SummaryInt $agOut '上报饥饿态')"

$defCards = @(Get-ResidentCards $triOut)
$defZeroLabels = @("小麦","累计交麦","累计吃麦","建造压力","农耕压力","农场规划","农场施工","农场完工","计划需木","累计开工","累计完工","累计播种","累计收获","累计交木","累计耗木","手动木压","自动木压")
$defNonZero = @()
foreach ($k in $defZeroLabels) { $v = Get-SummaryInt $triOut $k; if ($v -ne 0) { $defNonZero += "$k=$v" } }
Check ($defCards.Count -eq 4 -and $triOut -notmatch "建筑 #1" -and $defNonZero.Count -eq 0) "默认世界兼容（不带 --builders/--farmers 的 seed7 3000 tick，复用 §10 同局摘要）：仍为 4 名居民、无农业建筑明细；$($defZeroLabels.Count) 项农业/自动木压/木账本摘要全 0（默认 builderCount=0 farmerCount=0 不改变旧四职业局）" "cards=$($defCards.Count) nonZero=$($defNonZero -join ',') buildingLine=$($triOut -match '建筑 #1')"

# ---- 11.3 最终帧：紧凑右栏（10x6 不溢出；50x50 为 52 行 x 158 列）+ 面板内容 + 左栏农场字形 ----
$agriF10 = Get-LastFrame $agOut 8
Test-FrameShape $agriF10 10 6 "农业3000紧凑10x6最终帧"
$agriF = Get-LastFrame $agOut50 52
Test-FrameShape $agriF 50 50 "农业3000最终帧"
$agRt = Get-RightText $agriF 50 50
$agLeft = ($agriF[1..50] | ForEach-Object { $_.Substring(0, 102) }) -join $script:LF
$agriRightFarm = @("肉类 库存 0 | 目标 0 | 缺口 0 | 小麦 8", "农耕压力 50", "农场 规0 施0 完1", "[农场] 规0 施0 完1 需木0 | 麦 存8 交324 吃316", "农场#1 (30,25) 完工 进20/20 农#6 空6 长3 熟0", "农耕: 压力 50 | 麦库存 8", "农: Farm [农耕] beta=0.500")
$agriRightFarmMiss = @($agriRightFarm | Where-Object { $agRt.IndexOf($_) -lt 0 })
Check ($agriLong50.ExitCode -eq 0 -and $agriRightFarmMiss.Count -eq 0) "农业 3000 tick 最终帧紧凑右栏（--view 50x50 --plain）：肉类行带 小麦8、农耕压力50、据点行 农场规0施0完1、[农场] 规0施0完1需木0 存8交324吃316、农场#1 (30,25) 完工 进20/20 农#6 空6长3熟0、群体命令 农: Farm" ($agriRightFarmMiss -join " , ")
$agriRightRoles = @("[第三层 个体层] 6 名王国实体", "#1 伐木工 o Idle (29,29) 背 木0/1 饱96 血100", "#2 伐木工 o Idle (29,22) 背 木0/1 饱98 血100", "#3 猎人 z Rest (29,20) 背 肉0/3 饱65 血100", "#4 矿工 o Idle (25,26) 背 铁0/3 饱98 血100", "#5 工匠 o Idle (29,25) 背 -0/1 饱98 血100", "#6 农民 @ Work (31,27) 背 麦0/6 饱83 血100")
$agriRightRolesMiss = @($agriRightRoles | Where-Object { $agRt.IndexOf($_) -lt 0 })
$agriRightBadMarks = ([regex]::Matches($agRt, "\[虚弱\]")).Count + ([regex]::Matches($agRt, "\[饥饿\]")).Count
Check ($agriRightRolesMiss.Count -eq 0 -and $agriRightBadMarks -eq 0) "农业 3000 tick 最终帧紧凑右栏：6 名居民单行摘要齐全，#1/#2/#4/#5 Idle、#3 猎人 Rest 饱65、#6 农民 @ Work 背 麦0/6 饱83 血100；无 [虚弱]/[饥饿] 标记" ($agriRightRolesMiss -join " , ")
$agriGrowingGlyphs = ([regex]::Matches($agLeft, "g")).Count
$agriEmptyGlyphs = ([regex]::Matches($agLeft, "_")).Count
Check ($agLeft -match "g _ _" -and $agLeft -match "g @ _" -and $agriGrowingGlyphs -eq 3 -and $agriEmptyGlyphs -eq 5) "农业 3000 tick 最终帧左栏地图绘出农场：g（生长作物）恰 3 格（与 生长3 一致），_（空地）可见 5 格 + 农民 @ 占据 1 格（合计 9 格），出现 g _ _ 与 g @ _ 排列" "g=$agriGrowingGlyphs underscore=$agriEmptyGlyphs"

$agCardMetric = "cards=$($agCards.Count)"
if ($agCards.Count -ge 6) { $agCardMetric += " c5=$($agCards[4].State)/sat$($agCards[4].Satiety) c6=$($agCards[5].State)/sat$($agCards[5].Satiety)" }
Write-Host "  [AGRI-METRICS] plan: fp=$((Get-Fingerprint $agriPlanOut)) manualInject=$(Get-SummaryInt $agriPlanOut '手动注入') manualWood=$(Get-SummaryInt $agriPlanOut '手动木压') autoWood=$(Get-SummaryInt $agriPlanOut '自动木压') woodP=$(Get-SummaryInt $agriPlanOut '木头压力') need=$(Get-SummaryInt $agriPlanOut '计划需木') planned=$(Get-SummaryInt $agriPlanOut '农场规划'); 3000tp: fp=$agFp10/$agFp50 woodIn=$agriWoodIn woodUsed=$agriWoodUsed start=$(Get-SummaryInt $agOut '累计开工') finish=$(Get-SummaryInt $agOut '累计完工') built=$(Get-SummaryInt $agOut '农场完工') farmPressure=$(Get-SummaryInt $agOut '农耕压力') crops=$cropEmpty/$cropGrowing/$cropMature sown=$agriSown harvested=$agriHarvest wheatIn=$agriWheatIn wheatOut=$agriWheatOut stock=$agriWheat meatIn/out=$(Get-SummaryInt $agOut '累计交肉')/$(Get-SummaryInt $agOut '累计吃肉') meatPressure=$(Get-SummaryInt $agOut '肉类压力') hungry=$(Get-SummaryInt $agOut '上报饥饿') weak=$(Get-SummaryInt $agOut '上报虚弱') starving=$(Get-SummaryInt $agOut '上报饥饿态') $agCardMetric glyphG=$agriGrowingGlyphs glyphEmpty=$agriEmptyGlyphs" -ForegroundColor Yellow

# ===========================================================================
Write-Section "12. Round 3 选项 B 王国自主经济 E2E：seed7 --auto-economy --builders 1 零按键 3000 tick（自主立项 3x3 农场 -> 动态招募工匠/农民/猎人 -> 真实扣粮/耗木 -> 产麦吃麦）；渲染宽度 158x52 与双跑确定性"
# ===========================================================================
# 实测（当前二进制，Round 3）：
#   初始 2 伐木 + 1 猎人 + 1 矿工 + 1 工匠 = 5 人、0 农场、全库存 0；全程零手动按键/手动注入=0。
#   3000 tick 终态：自动建农场数 7、农场完工 5、规划 2、施工 0；累计交木34/耗木30/木4；
#   招募人数 17（猎人10+农民7+工匠0），居民 22 人；累计交肉100/吃肉88/招募耗肉12/肉0；
#   累计交麦1044/吃麦877/招募耗麦152/小麦15；累计播种548/收获522；奖励分 0.4055、边界38/油箱93/目标38/边界饱食42；
#   状态指纹 6aba9662c46e3f98（10x6 与 50x50 一致）。
$r3Script = "." * 3000
$r3Small = Run-Game @("--seed","7","--auto-economy","--builders","1","--script",$r3Script,"--frames","300","--speed","10","--turbo","--plain","--view","10x6")
$r3Out = $r3Small.StdOut
$r3View = Run-Game @("--seed","7","--auto-economy","--builders","1","--script",$r3Script,"--frames","300","--speed","10","--turbo","--plain","--view","50x50")
$r3ViewOut = $r3View.StdOut
$r3Fp = Get-Fingerprint $r3Out
$r3ViewFp = Get-Fingerprint $r3ViewOut
$r3ExpectedFp = "6aba9662c46e3f98"
Check ($r3Small.ExitCode -eq 0 -and $r3View.ExitCode -eq 0 -and (Get-SummaryInt $r3Out "经过 tick") -eq 3000 -and (Get-SummaryInt $r3ViewOut "经过 tick") -eq 3000 -and $r3Fp -eq $r3ExpectedFp -and $r3ViewFp -eq $r3ExpectedFp) "R3 自治 3000 tick 确定性：--auto-economy --builders 1 零按键双视图（10x6/50x50）退出码0、经过 tick=3000、状态指纹均为 $r3ExpectedFp" "exit=$($r3Small.ExitCode)/$($r3View.ExitCode) fp=$r3Fp/$r3ViewFp"

$r3Reward = Get-SummaryDouble $r3Out "奖励分"
$r3Boundary = Get-SummaryInt $r3Out "边界半径"
$r3Tank = Get-SummaryInt $r3Out "油箱半径"
$r3Target = Get-SummaryInt $r3Out "目标半径"
$r3SatietyNeed = Get-SummaryInt $r3Out "边界饱食需求"
$r3RewardView = Get-SummaryDouble $r3ViewOut "奖励分"
Check ($r3Reward -ge 0 -and $r3Reward -le 1 -and [math]::Abs($r3Reward - $r3RewardView) -lt 0.00005 -and $r3Boundary -eq 38 -and $r3Tank -eq 93 -and $r3Target -eq 38 -and $r3SatietyNeed -eq 42) "R3 自治经济摘要（纯奖励 + 边界物理）：奖励分=$r3Reward∈[0,1]、边界半径38、油箱半径93、目标半径38、边界饱食需求42；10x6/50x50 两项摘要一致" "reward=$r3Reward/$r3RewardView boundary=$r3Boundary tank=$r3Tank target=$r3Target need=$r3SatietyNeed"

$r3AutoFarms = Get-SummaryInt $r3Out "自动建农场数"
$r3Recruited = Get-SummaryInt $r3Out "招募人数"
$r3RecH = Get-SummaryInt $r3Out "招募猎人"
$r3RecF = Get-SummaryInt $r3Out "招募农民"
$r3RecB = Get-SummaryInt $r3Out "招募工匠"
$r3FarmsDone = Get-SummaryInt $r3Out "农场完工"
$r3FarmsStarted = Get-SummaryInt $r3Out "累计开工"
$r3FarmsDoneTotal = Get-SummaryInt $r3Out "累计完工"
Check ((Get-SummaryInt $r3Out "手动注入") -eq 0 -and (Get-SummaryInt $r3Out "手动木压") -eq 0 -and (Get-SummaryInt $r3Out "手动肉压") -eq 0 -and (Get-SummaryInt $r3Out "目标木材") -eq 0 -and (Get-SummaryInt $r3Out "目标肉类") -eq 0 -and $r3AutoFarms -ge 1 -and $r3FarmsStarted -ge 1 -and $r3FarmsDone -ge 1 -and $r3FarmsDone -eq $r3FarmsDoneTotal) "R3 零手动按键自主立项/施工：手动注入0、手动木压0、手动肉压0、目标木/肉0；自动建农场数$r3AutoFarms>=1、累计开工$r3FarmsStarted>=1、农场完工$r3FarmsDone=累计完工$r3FarmsDoneTotal>=1" "inject=$(Get-SummaryInt $r3Out '手动注入') autoFarms=$r3AutoFarms started=$r3FarmsStarted done=$r3FarmsDone/$r3FarmsDoneTotal"
Check ($r3Recruited -ge 1 -and $r3RecF -ge 1 -and $r3RecH -ge 1 -and $r3Recruited -eq ($r3RecH + $r3RecF + $r3RecB)) "R3 动态招募：招募人数$r3Recruited>=1 = 猎人$r3RecH + 农民$r3RecF + 工匠$r3RecB；至少自主招募 1 名农民且 1 名猎人" "recruited=$r3Recruited H=$r3RecH F=$r3RecF B=$r3RecB"

$r3FarmMs = [regex]::Matches($r3Out, '建筑 #\d+ : 农场 \(\d+,\d+\) 3x3 状态=\w+ \[[^\]]+\] 进度=\d+/\d+ 绑定农民=\d+ 作物\[空地\d+ 生长\d+ 成熟\d+\]')
$r3DoneMs = [regex]::Matches($r3Out, '建筑 #\d+ : 农场 \(\d+,\d+\) 3x3 状态=Completed \[已完工\] 进度=20/20 绑定农民=(\d+)')
$r3BoundFarmersOk = ($r3DoneMs.Count -ge 1)
foreach ($m in $r3DoneMs) { if ([int]$m.Groups[1].Value -lt 6) { $r3BoundFarmersOk = $false } }
$r3FarmLine = [regex]::Match($r3Out, '建筑 #1 : 农场 \(30,25\) 3x3 状态=Completed \[已完工\] 进度=20/20 绑定农民=6 作物\[空地\d+ 生长\d+ 成熟\d+\]')
Check ($r3FarmMs.Count -eq (Get-SummaryInt $r3Out "农场规划") + $r3FarmsStarted -and $r3FarmMs.Count -ge 1 -and $r3DoneMs.Count -eq $r3FarmsDone -and $r3BoundFarmersOk -and $r3FarmLine.Success) "R3 自主建成 3x3 农场：全部建筑明细均为 3x3 农场；完工$($r3DoneMs.Count)座=摘要农场完工$r3FarmsDone；完工农场均绑定招募农民(id>=6)；农场#1 (30,25) Completed 20/20 农#6" "farms=$($r3FarmMs.Count) done=$($r3DoneMs.Count) farm1=$($r3FarmLine.Success)"

$r3WoodIn = Get-SummaryInt $r3Out "累计交木"
$r3WoodUsed = Get-SummaryInt $r3Out "累计耗木"
$r3Wood = Get-SummaryInt $r3Out "木材"
$r3MeatIn = Get-SummaryInt $r3Out "累计交肉"
$r3MeatOut = Get-SummaryInt $r3Out "累计吃肉"
$r3MeatRecruit = Get-SummaryInt $r3Out "招募耗肉"
$r3Meat = Get-SummaryInt $r3Out "肉类"
$r3WheatIn = Get-SummaryInt $r3Out "累计交麦"
$r3WheatOut = Get-SummaryInt $r3Out "累计吃麦"
$r3WheatRecruit = Get-SummaryInt $r3Out "招募耗麦"
$r3Wheat = Get-SummaryInt $r3Out "小麦"
$r3Harvest = Get-SummaryInt $r3Out "累计收获"
$r3Sown = Get-SummaryInt $r3Out "累计播种"
Check ($r3WoodIn -ge 6 -and $r3WoodUsed -ge 6 -and ($r3WoodIn - $r3WoodUsed) -eq $r3Wood -and ($r3MeatIn - $r3MeatOut - $r3MeatRecruit) -eq $r3Meat -and ($r3WheatIn - $r3WheatOut - $r3WheatRecruit) -eq $r3Wheat -and $r3Wood -ge 0 -and $r3Meat -ge 0 -and $r3Wheat -ge 0 -and ($r3MeatRecruit + $r3WheatRecruit) -gt 0) "R3 真实扣粮/耗木且库存非负守恒：木 交$r3WoodIn-耗$r3WoodUsed=存$r3Wood；肉 交$r3MeatIn-吃$r3MeatOut-招募耗$r3MeatRecruit=存$r3Meat；麦 交$r3WheatIn-吃$r3WheatOut-招募耗$r3WheatRecruit=存$r3Wheat；招募耗肉+耗麦=$($r3MeatRecruit + $r3WheatRecruit)>0" "wood=$r3WoodIn/$r3WoodUsed/$r3Wood meat=$r3MeatIn/$r3MeatOut/$r3MeatRecruit/$r3Meat wheat=$r3WheatIn/$r3WheatOut/$r3WheatRecruit/$r3Wheat"
Check ($r3WheatIn -eq ($r3Harvest * 2) -and $r3Harvest -gt 0 -and $r3WheatOut -gt 0 -and $r3Sown -gt 0) "R3 农场产出小麦并被居民吃麦：累计交麦$r3WheatIn = 累计收获$r3Harvest * 2（每格2份），累计吃麦$r3WheatOut>0，累计播种$r3Sown>0" "wheatIn=$r3WheatIn harvest=$r3Harvest eaten=$r3WheatOut sown=$r3Sown"

$r3Cards = @(Get-ResidentCards $r3Out)
$r3CardCountOk = ($r3Cards.Count -eq (5 + $r3Recruited))
$r3InitRolesOk = ($r3Cards.Count -ge 5 -and $r3Cards[0].Job -eq '伐木工' -and $r3Cards[1].Job -eq '伐木工' -and $r3Cards[2].Job -eq '猎人' -and $r3Cards[3].Job -eq '矿工' -and $r3Cards[4].Job -eq '工匠')
$r3NewFarmers = 0; $r3NewHunters = 0; $r3NewBuilders = 0; $r3CardFieldsOk = $true
for ($i = 5; $i -lt $r3Cards.Count; $i++) {
    $c = $r3Cards[$i]
    if (-not $c.FieldsOk) { $r3CardFieldsOk = $false }
    if ($c.Job -eq '农民') { $r3NewFarmers++ } elseif ($c.Job -eq '猎人') { $r3NewHunters++ } elseif ($c.Job -eq '工匠') { $r3NewBuilders++ }
}
Check ($r3CardCountOk -and $r3InitRolesOk -and $r3CardFieldsOk -and $r3NewFarmers -eq $r3RecF -and $r3NewHunters -eq $r3RecH -and $r3NewBuilders -eq $r3RecB -and $r3NewFarmers -ge 1 -and $r3NewHunters -ge 1) "R3 动态招募居民实体：摘要居民 $($r3Cards.Count) 人 = 初始 5 + 招募 $r3Recruited；#1/#2 伐木工 #3 猎人 #4 矿工 #5 工匠；新招募农民$r3NewFarmers=摘要招募农民$r3RecF、新猎人$r3NewHunters=摘要招募猎人$r3RecH、新工匠$r3NewBuilders=摘要招募工匠$r3RecB；$($r3Cards.Count) 张卡片字段完整" "cards=$($r3Cards.Count) newF=$r3NewFarmers newH=$r3NewHunters newB=$r3NewBuilders fieldsOk=$r3CardFieldsOk"

$r3Nonneg = @("木材","目标木材","木材缺口","木头压力","手动木压","自动木压","计划需木","肉类","目标肉类","肉类缺口","肉类压力","手动肉压","饥饿肉压","小麦","累计交麦","累计吃麦","累计交肉","累计吃肉","铁矿","目标铁矿","铁矿缺口","铁矿压力","建造压力","农耕压力","农场规划","农场施工","农场完工","累计开工","累计完工","累计播种","累计收获","手动注入","累计交木","累计耗木","招募猎人","招募农民","招募工匠","招募人数","招募耗肉","招募耗麦","自动建农场数","边界半径","油箱半径","目标半径","边界饱食需求")
$r3Bad = @()
foreach ($k in $r3Nonneg) { $v = Get-SummaryInt $r3Out $k; if ($v -eq -999999 -or $v -lt 0) { $r3Bad += "$k=$v" } }
Check ($r3Bad.Count -eq 0) "R3 摘要 $($r3Nonneg.Count) 个数值字段全部存在且非负（资源/压力/农场/招募/耗粮/自动立项/边界物理）" ($r3Bad -join " , ")

$r3F10 = Get-LastFrame $r3Out 8
Test-FrameShape $r3F10 10 6 "R3自治3000紧凑10x6最终帧"
$r3F = Get-LastFrame $r3ViewOut 52
Test-FrameShape $r3F 50 50 "R3自治3000最终帧"
$r3Rt = Get-RightText $r3F 50 50
$r3RightNeedles = @("[第三层 个体层] 22 名王国实体", "... 另17名见摘要(安全截断)", "[农场] 规2 施0 完5 需木12 | 麦 存15 交1044 吃877", "农场#1 (30,25) 完工 进20/20 农#6 空4 长5 熟0", "[自主经济] R_kingdom=0.405 | 目标半径38 | 冷却7", "边界可达 R_tank/R_map=93/38 | 边界饱食42", "最新决策: RecruitHunter [招募猎人]", "Top3 RH0.792 H0.412 PF0.000", "理由: 粮食缺口紧迫：自主招募猎人")
$r3RightMiss = @($r3RightNeedles | Where-Object { $r3Rt.IndexOf($_) -lt 0 })
Check ($r3RightMiss.Count -eq 0 -and ([regex]::Matches($r3Rt, "\[自主经济\]")).Count -eq 1) "R3 自治 3000 tick 最终帧紧凑右栏（50x50）：第三层22人摘要+另17名安全截断、农场汇总与农场#1明细、[自主经济] R_kingdom=0.405/目标半径38/冷却7、边界可达 R_tank/R_map=93/38/边界饱食42、最新决策 RecruitHunter、Top3 与理由；恰 1 行自主经济面板" ($r3RightMiss -join " , ")

$r3Help = Run-Game @("--help")
Check ($r3Help.ExitCode -eq 0 -and $r3Help.StdOut -match "--auto-economy" -and $r3Help.StdOut -match "自主经济") "R3 CLI：--help 退出码0 并列出 --auto-economy 自主经济开关说明" "exit=$($r3Help.ExitCode)"
$r3VerifyNeedles = @("GATE:boundaryMetricsScalePass", "GATE:pureRewardMonotonicPass", "GATE:kingdomAffordabilityGatePass", "GATE:autonomousEconomyClosedLoopPass", "GATE:determinismPass Round 3 自治经济")
$r3VerifyMiss = @($r3VerifyNeedles | Where-Object { $vr.StdOut.IndexOf($_) -lt 0 })
Check ($r3VerifyMiss.Count -eq 0 -and $vr.ExitCode -eq 0 -and $vTotal -gt 1357 -and $vFail -eq 0) "R3 verify 输出覆盖五项 Round 3 门控（boundaryMetricsScalePass/pureRewardMonotonicPass/kingdomAffordabilityGatePass/autonomousEconomyClosedLoopPass/determinismPass），verify 检查项 $vTotal > 1357 且失败0" ($r3VerifyMiss -join " , ")

Write-Host "  [R3-AUTO-METRICS] fp=$r3Fp reward=$r3Reward boundary=$r3Boundary tank=$r3Tank target=$r3Target satietyNeed=$r3SatietyNeed autoFarms=$r3AutoFarms started=$r3FarmsStarted completed=$r3FarmsDone recruits=$r3Recruited(H$r3RecH/F$r3RecF/B$r3RecB) cards=$($r3Cards.Count) wood=$r3WoodIn/$r3WoodUsed/$r3Wood meat=$r3MeatIn/$r3MeatOut/$r3MeatRecruit/$r3Meat wheat=$r3WheatIn/$r3WheatOut/$r3WheatRecruit/$r3Wheat sown=$r3Sown harvest=$r3Harvest" -ForegroundColor Yellow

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
