# ============================================================================
# tools/smoke_test.ps1 —— TANK KINGDOM v4 Stage 2 Round 1 端到端回归（PowerShell 5.1）
# 覆盖：verify 门控（精确加权往返饱食门控 + 动态注意力 B2 + 无承诺期）/ 确定性(0.5x,1x,10x,turbo + v4 长程动态)
#       / 严格全图与右栏 v4 / 三资源手动催单(v4 饥饿自治叠加) / 按 0 与 S 停工(v4 真实语义)
#       / 平静基线 240 tick / 反馈闭环 E2E(seed7 600 tick 无输入) / 边界与重开 / --help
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
        $card = [pscustomobject]@{ Index = $idx; Job = ""; X = -1; Y = -1; Attack = -1; State = ""; Carry = ""; Held = ""; Beta = ""; Inside = $false; Satiety = -1; Hp = -1; Weak = $false; FieldsOk = $false }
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
        $v4 = [regex]::Match($line, '饱食=(\d+)/100\s+血量=(\d+)/100\s+虚弱=(是|否)\s*$')
        if ($v4.Success) {
            $card.Satiety = [int]$v4.Groups[1].Value
            $card.Hp = [int]$v4.Groups[2].Value
            $card.Weak = ($v4.Groups[3].Value -eq '是')
            $card.FieldsOk = $true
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
            $mm = [regex]::Match($t, '^manualMeat=(\d+)\s+hungerMeat=(\d+)\s+hungry=(\d+)\s+weak=(\d+)\s+meatIn=(\d+)\s+meatOut=(\d+)')
            if ($mm.Success) {
                $meta = [pscustomobject]@{ ManualMeat = [int]$mm.Groups[1].Value; HungerMeat = [int]$mm.Groups[2].Value; Hungry = [int]$mm.Groups[3].Value; Weak = [int]$mm.Groups[4].Value; MeatIn = [int]$mm.Groups[5].Value; MeatOut = [int]$mm.Groups[6].Value }
                continue
            }
            $mm = [regex]::Match($t, '^#(\d+)\s+sat=(\d+)\s+hp=(\d+)\s+weak=(\d+)\s+eatCd=(\d+)\s+starveCd=(\d+)')
            if ($mm.Success) {
                $idx = [int]$mm.Groups[1].Value
                $cond[$idx - 1] = [pscustomobject]@{ Sat = [int]$mm.Groups[2].Value; Hp = [int]$mm.Groups[3].Value; Weak = [int]$mm.Groups[4].Value; EatCd = [int]$mm.Groups[5].Value; StarveCd = [int]$mm.Groups[6].Value }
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
        })
    }
    return $rows.ToArray()
}
function Test-TraceInvariants([object[]]$Rows, [string]$Label) {
    $ok = ($Rows.Count -gt 0)
    $why = "rows=$($Rows.Count)"
    $prevIn = -1; $prevOut = -1
    if ($ok) {
        foreach ($r in $Rows) {
            $expCombined = [Math]::Min(100, $r.ManualMeat + $r.HungerMeat)
            if ($r.Press[1] -ne $expCombined) { $ok = $false; $why = "tick=$($r.Tick) combined=$($r.Press[1]) exp=$expCombined"; break }
            if ($r.ManualMeat -lt 0 -or $r.ManualMeat -gt 100 -or $r.HungerMeat -lt 0 -or $r.HungerMeat -gt 100) { $ok = $false; $why = "tick=$($r.Tick) manual=$($r.ManualMeat) hunger=$($r.HungerMeat) 越界"; break }
            if ($r.Meat -ne ($r.MeatIn - $r.MeatOut) -or $r.Meat -lt 0) { $ok = $false; $why = "tick=$($r.Tick) meat=$($r.Meat) in=$($r.MeatIn) out=$($r.MeatOut)"; break }
            if ($r.MeatIn -lt $prevIn -or $r.MeatOut -lt $prevOut) { $ok = $false; $why = "tick=$($r.Tick) 累计交/吃倒退"; break }
            if ($r.Wood -lt 0 -or $r.Iron -lt 0 -or $r.Meat -lt 0) { $ok = $false; $why = "tick=$($r.Tick) 库存为负"; break }
            $prevIn = $r.MeatIn; $prevOut = $r.MeatOut
        }
    }
    Check $ok "$Label : 全 trace 每 tick combined=min(100,manual+hunger)、肉库存=累计交肉-累计吃肉>=0、累计单调" $why
}
function Test-V4Ledger([string]$Text, [string]$Label) {
    $wood = Get-SummaryInt $Text '木材'; $targetWood = Get-SummaryInt $Text '目标木材'; $gapWood = Get-SummaryInt $Text '木材缺口'; $woodPressure = Get-SummaryInt $Text '木头压力'
    $meat = Get-SummaryInt $Text '肉类'; $targetMeat = Get-SummaryInt $Text '目标肉类'; $gapMeat = Get-SummaryInt $Text '肉类缺口'; $meatPressure = Get-SummaryInt $Text '肉类压力'
    $manual = Get-SummaryInt $Text '手动肉压'; $hunger = Get-SummaryInt $Text '饥饿肉压'; $reportedHungry = Get-SummaryInt $Text '上报饥饿'; $reportedWeak = Get-SummaryInt $Text '上报虚弱'
    $meatIn = Get-SummaryInt $Text '累计交肉'; $meatOut = Get-SummaryInt $Text '累计吃肉'
    $iron = Get-SummaryInt $Text '铁矿'; $targetIron = Get-SummaryInt $Text '目标铁矿'; $gapIron = Get-SummaryInt $Text '铁矿缺口'; $ironPressure = Get-SummaryInt $Text '铁矿压力'
    $vals = @($wood, $targetWood, $gapWood, $woodPressure, $meat, $targetMeat, $gapMeat, $meatPressure, $manual, $hunger, $reportedHungry, $reportedWeak, $meatIn, $meatOut, $iron, $targetIron, $gapIron, $ironPressure)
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
            if ($c.Job -eq '猎人') {
                if ($c.Weak) { $cardsOk = $false; $cardWhy = "hunter #$($c.Index) 免疫虚弱但 weak=true"; break }
            } else {
                if ($c.Weak -ne ($c.Satiety -eq 0)) { $cardsOk = $false; $cardWhy = "resident #$($c.Index) sat=$($c.Satiety) weak=$($c.Weak)"; break }
            }
        }
    }
    Check $cardsOk "$Label : 摘要 4 名居民均带 饱食/血量/虚弱 新字段且取值合法（猎人免疫虚弱，其余虚弱=是 当且仅当 饱食=0）" $cardWhy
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
            if ($c.Weak -or $c.Hp -ne 100 -or $c.Satiety -lt 0 -or $c.Satiety -gt 100) { $vital = $false }
            if ($ExpectSat -ge 0 -and $c.Satiety -ne $ExpectSat) { $vital = $false }
            if ($i -gt 0) { $satText += "/" }
            $satText += [string]$c.Satiety
        }
    }
    $unique = $countOk -and ($distinct.Count -eq 4)
    Check ($countOk -and $idleInside) "$Label : 4 名实体全部状态=Idle、[据点内-已同步]、坐标在 10x10 据点内" "cards=$($cards.Count)"
    Check ($unique -and $attacks) "$Label : 4 名实体占 4 个不同格子；仅猎人攻击力10，伐木工/矿工攻击力0" "distinct=$($distinct.Count)"
    Check $standby "$Label : 全员手持 Standby [待命] beta=1.000、无背负"
    if ($ExpectSat -ge 0) { Check $vital "$Label : 全员血量=100/100、虚弱=否、饱食均为 $ExpectSat/100" "sat=$satText" }
    else { Check $vital "$Label : 全员血量=100/100、虚弱=否、饱食在 0..100" "sat=$satText" }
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

Write-Host "TANK KINGDOM v4 Stage 2 端到端回归" -ForegroundColor Cyan
Write-Host ("游戏: " + $Exe + [Environment]::NewLine + "自检: " + $Verify + [Environment]::NewLine + "临时: " + $tmp) -ForegroundColor DarkGray

# ===========================================================================
Write-Section "1. 模块层自检（verify.exe v4 门控）"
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
$v4Keywords = @("v4 Stage 2", "饥饿肉压", "虚弱", "饱食", "吃生肉", "闭环", "指纹", "无按键自发闭环", "全字段指纹", "上报", "叠加", "饥饿阈值边界80/81", "BrightRed(91)", "猎人特质", "动态注意力 B2", "精确加权往返饱食门控", "饱食不足以完成往返", "healFloor=0.25", "无承诺期", "c1ad3b3e3576c953", "35a17a30d91dcc55")
$vMiss = @($v4Keywords | Where-Object { $vr.StdOut.IndexOf($_) -lt 0 })
Check ($vMiss.Count -eq 0 -and $vr.StdOut -match "TANK KINGDOM 自检 v4 Stage 2") "verify.exe 输出覆盖 v4 Stage 2 Round 1 关键断言（含动态注意力 B2/精确往返门控/无承诺期/新基线指纹 c1ad3b3e3576c953 与 35a17a30d91dcc55）" ($vMiss -join " , ")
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

# v4 长程动态确定性：seed7 无输入 600 tick（tick300 饥饿上报触发、交肉/吃肉 13/13；Round 1 新指纹基线）
$noInput600 = "." * 600
$long05 = Run-Game @("--seed","7","--script",$noInput600,"--frames","600","--speed","0.5","--turbo","--plain","--view","10x6")
$long1 = Run-Game @("--seed","7","--script",$noInput600,"--frames","600","--speed","1","--turbo","--plain","--view","10x6")
$long10 = Run-Game @("--seed","7","--script",$noInput600,"--frames","60","--speed","10","--turbo","--plain","--view","10x6")
$long10sleep = Run-Game @("--seed","7","--script",$noInput600,"--frames","60","--speed","10","--plain","--view","10x6")
$lf05 = Get-Fingerprint $long05.StdOut; $lf1 = Get-Fingerprint $long1.StdOut; $lf10 = Get-Fingerprint $long10.StdOut; $lf10s = Get-Fingerprint $long10sleep.StdOut
$longExpected = "c1ad3b3e3576c953"
Check ($long05.ExitCode -eq 0 -and $long1.ExitCode -eq 0 -and $long10.ExitCode -eq 0 -and $long10sleep.ExitCode -eq 0) "v4 长程动态 600 tick 四种运行退出码均为 0"
Check ($lf05 -eq $longExpected -and $lf1 -eq $longExpected -and $lf10 -eq $longExpected -and $lf10s -eq $longExpected) "v4 长程动态 seed7 600 tick 无输入：0.5x(turbo,600帧)/1x(turbo,600帧)/10x(turbo,60帧)/10x(带 sleep,60帧) 指纹均为 $longExpected" "$lf05 $lf1 $lf10 $lf10s"
Check ((Get-SummaryInt $long05.StdOut "经过 tick") -eq 600 -and (Get-SummaryInt $long1.StdOut "经过 tick") -eq 600 -and (Get-SummaryInt $long10.StdOut "经过 tick") -eq 600 -and (Get-SummaryInt $long10sleep.StdOut "经过 tick") -eq 600) "长程动态四种倍速/帧数换算都恰好推进 600 tick"
Check ((Get-SummaryInt $long1.StdOut "累计交肉") -eq 13 -and (Get-SummaryInt $long1.StdOut "累计吃肉") -eq 13 -and (Get-SummaryInt $long1.StdOut "上报饥饿") -eq 3 -and (Get-SummaryInt $long1.StdOut "饥饿肉压") -eq 100 -and (Get-SummaryInt $long1.StdOut "手动肉压") -eq 0) "长程动态 600 tick 终态为自治闭环状态（交/吃13、饥饿肉压100、手动0、上报饥饿3）"

# ===========================================================================
Write-Section "3. 严格全图 158x52、右栏 v4 观测台、降级与 --view"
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

# v4 Stage 2 Round 1 连续催木帧：seed7 连续催木 600 tick，非免疫伐木工受精确往返饱食门控保护不再野外饿弱；猎人免疫也不虚弱
$wood600 = Run-Game @("--seed","7","--script",("111111" + ("." * 594)),"--frames","60","--speed","10","--turbo","--plain","--view","50x50")
$wf = Get-LastFrame $wood600.StdOut 52
Check ($wood600.ExitCode -eq 0 -and $wf.Count -eq 52) "连续催木 tick600 门控帧：退出码0，52 行"
Test-FrameShape $wf 50 50 "tick600门控帧"
$rtWood600 = Get-RightText $wf 50 50
$nWood600 = @("Tick 600 | 倍速 10x | 运行中", "肉类: 压力 100 (手0+饿100) | 缺口 0/6", "#1 伐木工 o Idle (29,23)", "#2 伐木工 R Return (29,11) 背负 木1/1", "#3 猎人 R Return (20,38) 背负 肉1/3")
$mWood600 = @($nWood600 | Where-Object { $rtWood600.IndexOf($_) -lt 0 })
Check ($mWood600.Count -eq 0) "tick600 门控实测帧：右栏两路肉压完整；#1 已回据点 Idle、#2 Return 背木1/1、#3 猎人 Return 背肉1/3，均无 [虚弱]" ($mWood600 -join " , ")
Check (([regex]::Matches($rtWood600, "\[虚弱\]")).Count -eq 0) "tick600 连续催木：右栏 [虚弱] 标记 0 处（非免疫伐木工不饿弱，猎人免疫绝不虚弱）"
Check ($wood600.StdOut -match "居民 #1 .*伐木工 #1 .*状态=Idle .*饱食=22/100 血量=100/100 虚弱=否" -and $wood600.StdOut -match "居民 #2 .*伐木工 #2 .*状态=Return 背负=Wood 1/1 .*饱食=10/100 血量=100/100 虚弱=否" -and $wood600.StdOut -match "居民 #3 .*猎人 #3 .*饱食=0/100 血量=100/100 虚弱=否" -and $wood600.StdOut -match "上报虚弱\s*:\s*0") "tick600 摘要：非免疫伐木工 #1/#2 饱食22/10、血量100、虚弱=否（不再野外饿弱）；猎人 sat0 但免疫虚弱、血100；上报虚弱0"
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
Write-Section "4. 端到端 v4 手动催单：木/肉/铁/三资源协作（真实饥饿自治叠加与吃生肉）"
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
Check ($wOut -match "吃生肉1块" -and $wOut -match "入虚弱0 扣血0") "v4 紧凑事件消息同时报告同 tick 吃生肉/虚弱/扣血（吃生肉1块 … 入虚弱0 扣血0）"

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
Write-Section "6. 不开工基线：240 tick 无命令，4 人 Idle 在据点内 sat84，生态/矿脉/账本满额静止"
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
Check ($help.StdOut -match "v4 Stage 2" -and $help.StdOut -match "alpha=1\.5" -and $help.StdOut -match "alphaGroupSuppression=0\.60" -and $help.StdOut -match "无承诺期" -and $help.StdOut -match "动态注意力 B2" -and $help.StdOut -match "精确加权往返饱食门控" -and $help.StdOut -match "免疫饥饿虚弱" -and $help.StdOut -match "吃生肉" -and $help.StdOut -match "158 列 x 52 行") "--help 标题与说明更新为 v4 Stage 2 Round 1（alpha=1.5/alphaGroupSuppression=0.60/无承诺期/动态注意力B2/精确门控/猎人豁免/158x52）"

# ===========================================================================
Write-Section "8. v4 核心反馈闭环 E2E：seed7 600 tick 无任何按键/手动注入（全 '.' 脚本）"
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
Check ((Get-SummaryInt $eOut "上报饥饿") -eq 3 -and (Get-SummaryInt $eOut "上报虚弱") -eq 0 -and $eFinal.Weak -eq 0 -and $eFinal.Sat[0].Weak -eq 0 -and $eFinal.Sat[1].Weak -eq 0 -and $eFinal.Sat[2].Weak -eq 0 -and $eFinal.Sat[3].Weak -eq 0) "E2E[终态] 上报饥饿3、上报虚弱0；tick600 四居民 weak元数据均0（#3 猎人空腹20且免疫，其余在巢补给后饱食健康，门控/B2 下无人虚弱）" "hungry=$($eFinal.Hungry) reportedWeak=$(Get-SummaryInt $eOut '上报虚弱')"
$eCards = @(Get-ResidentCards $eOut)
$eCardsOk = ($eCards.Count -eq 4)
if ($eCardsOk) {
    $eCardsOk = ($eCards[0].Satiety -eq 95 -and $eCards[1].Satiety -eq 80 -and $eCards[2].Satiety -eq 20 -and $eCards[3].Satiety -eq 70) -and ($eCards[0].Hp -eq 100 -and $eCards[1].Hp -eq 100 -and $eCards[2].Hp -eq 100 -and $eCards[3].Hp -eq 100) -and (-not $eCards[0].Weak -and -not $eCards[1].Weak -and -not $eCards[2].Weak -and -not $eCards[3].Weak) -and ($eCards[2].Job -eq '猎人' -and $eCards[2].State -eq 'Return' -and $eCards[2].Carry -eq 'Meat' -and $eCards[2].Inside -eq $false) -and ($eCards[0].State -eq 'Idle' -and $eCards[1].State -eq 'Idle' -and $eCards[3].State -eq 'Idle')
}
Check $eCardsOk "E2E[终态] 居民摘要：猎人#3 野外 Return 背肉2/3 饱食20/血量100健康；#1/#2/#4 在巢 Idle；饱食 95/80/20/70、血量均100、虚弱均否" "cards=$(($eCards | ForEach-Object { "#$($_.Index) $($_.State) ($($_.X),$($_.Y)) $($_.Carry) sat$($_.Satiety) hp$($_.Hp) weak$($_.Weak)" }) -join ' | ')"
Check ($eRows[599].Res[2].State -eq 'Return' -and $eRows[599].Res[2].Carry -eq 'Meat' -and $eRows[599].Res[2].CarryN -eq 2 -and $eRows[599].Res[2].CarryCap -eq 3 -and $eRows[599].Sat[2].Sat -eq 20 -and $eRows[599].Sat[2].Hp -eq 100) "E2E[终态] trace 末行猎人 #3：Return 背 Meat 2/3、sat20/hp100/weak0；与摘要一致" "t600 #3 $($eFinal.Res[2].State) ($($eFinal.Res[2].X),$($eFinal.Res[2].Y)) $($eFinal.Res[2].Carry) $($eFinal.Res[2].CarryN)/$($eFinal.Res[2].CarryCap) sat=$($eFinal.Sat[2].Sat) hp=$($eFinal.Sat[2].Hp)"
$eFinalExpected = "c1ad3b3e3576c953"
Check ($finalFp -eq $eFinalExpected -and $finalFp -eq $eFinal.Hash -and $finalFp -eq $lf1) "E2E[终态] 最终状态指纹=$finalFp（实测 seed7 无输入600tick = $eFinalExpected，与长程确定性一致）" "summary=$finalFp trace=$($eFinal.Hash) long=$lf1"
Test-V4Ledger $eOut "闭环E2E600终态"

# ===========================================================================
Write-Section "9. v4 Stage 2 Round 1 专测：1000 tick 猎人免疫持续供肉 + 连续催木600 tick 精确往返门控保护非免疫伐木工不饿弱"
# ===========================================================================
$s2Long = Run-Game @("--seed","7","--frames","100","--speed","10","--turbo","--plain","--view","10x6","--script",("." * 1000))
$s2Out = $s2Long.StdOut
Check ($s2Long.ExitCode -eq 0 -and (Get-Fingerprint $s2Out) -eq "35a17a30d91dcc55") "Round 1 1000 tick 确定性：退出码0，指纹=35a17a30d91dcc55" (Get-Fingerprint $s2Out)
Test-V4Ledger $s2Out "Stage2长跑1000"
Check ((Get-SummaryInt $s2Out "累计交肉") -eq 29 -and (Get-SummaryInt $s2Out "累计吃肉") -eq 29 -and (Get-SummaryInt $s2Out "上报虚弱") -eq 0) "Stage 2 1000 tick：猎人不饿弱持续供给，交29=吃29，全员0虚弱"
Check ($s2Out -match "居民 #3 .*猎人 #3 .*饱食=0/100 血量=100/100 虚弱=否") "Stage 2 1000 tick：猎人 sat=0 但免疫虚弱、血量恒 100/100"
Check ($wood600.StdOut -match "居民 #1 .*伐木工 #1 .*状态=Idle .*饱食=22/100 血量=100/100 虚弱=否" -and $wood600.StdOut -match "居民 #2 .*伐木工 #2 .*状态=Return 背负=Wood 1/1 .*饱食=10/100 血量=100/100 虚弱=否" -and $wood600.StdOut -match "上报虚弱\s*:\s*0") "Round 1 精确门控实测：连续催木600 tick，非免疫伐木工 #1/#2 仍健康（饱食22/10、血量100、虚弱否、上报虚弱0），不再野外白白饿弱冻结"
Write-Host ([Environment]::NewLine + "  [E2E-METRICS] triggeredTick=$firstPressTick peakMeatPressure=$peak firstDeliveryTick=$($firstIn.Tick) firstEatTick=$($ev302.Tick) dropTick=$($dropRow.Tick) dropFrom=$($dropPrev.Press[1]) dropTo=$($dropRow.Press[1]) delivered=$finalIn eaten=$finalOut finalManual=$($eFinal.ManualMeat) finalHunger=$($eFinal.HungerMeat) finalCombined=$($eFinal.Press[1]) finalHungryReports=$($eFinal.Hungry) finalFingerprint=$finalFp") -ForegroundColor Yellow
Write-Host "  [STOP-METRICS] stop0(40): t40 manual=$($s0Stop.ManualMeat) press=$($s0Stop.Press -join '/'); late t47 stock=$($s0Late.Meat) in=$($s0Late.MeatIn) manual=$($s0Late.ManualMeat); rebound t$($s0Rise.Tick) manual=$($s0Rise.ManualMeat) final t100 manual=$((Get-SummaryInt $s0Out '手动肉压')) combined=$((Get-SummaryInt $s0Out '肉类压力')); stopS(160): t159 manual=$($sPre.ManualMeat) hunger=$($sPre.HungerMeat) press=$($sPre.Press -join '/'); t160 manual=$($sStop.ManualMeat) hunger=$($sStop.HungerMeat) press=$($sStop.Press -join '/'); rebound t$($sMeatRise.Tick) manual=$($sMeatRise.ManualMeat) hunger=$($sMeatRise.HungerMeat); peak t$($sMeatPeak.Tick) manual=$($sMeatPeak.ManualMeat) hunger=$($sMeatPeak.HungerMeat) stock=$($sMeatPeak.Meat) in/out=$($sMeatPeak.MeatIn)/$($sMeatPeak.MeatOut); final t200 manual=$((Get-SummaryInt $sSOut '手动肉压')) hunger=$((Get-SummaryInt $sSOut '饥饿肉压')) combined=$((Get-SummaryInt $sSOut '肉类压力'))" -ForegroundColor Yellow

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
