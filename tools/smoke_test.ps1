# ============================================================================
# tools/smoke_test.ps1 —— TANK KINGDOM v3 端到端回归（PowerShell 5.1）
# 覆盖：verify 门控 / 确定性(0.5x,1x,10x,turbo) / 严格全图与右栏 / 三资源 E2E
#       (伐木-猎人-矿工-协作-停工) / 基线 / 边界与重开 / --help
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
$script:outFile = Join-Path $tmp "stdout.txt"
$script:errFile = Join-Path $tmp "stderr.txt"

function Write-Section([string]$Title) { Write-Host "`n=== $Title ===" -ForegroundColor Cyan }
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
    if (Test-Path $script:outFile) { Remove-Item -Force $script:outFile }
    if (Test-Path $script:errFile) { Remove-Item -Force $script:errFile }
    $sp = @{ FilePath = $ExePath; NoNewWindow = $true; Wait = $true; PassThru = $true; RedirectStandardOutput = $script:outFile; RedirectStandardError = $script:errFile }
    if ($Arguments -and $Arguments.Count -gt 0) { $sp.ArgumentList = $Arguments }
    $p = Start-Process @sp
    $stdout = ""
    $stderr = ""
    if (Test-Path $script:outFile) { $stdout = [System.IO.File]::ReadAllText($script:outFile, [System.Text.Encoding]::UTF8) }
    if (Test-Path $script:errFile) { $stderr = [System.IO.File]::ReadAllText($script:errFile, [System.Text.Encoding]::UTF8) }
    $lines = @($stdout -split "`r?`n")
    while ($lines.Count -gt 0 -and $lines[$lines.Count - 1] -eq "") { $lines = $lines[0..($lines.Count - 2)] }
    return [pscustomobject]@{ ExitCode = $p.ExitCode; StdOut = $stdout; StdErr = $stderr; Lines = $lines }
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
    $all = @($Text -split "`r?`n")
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
    Check ($Frame.Count -eq $wantLines) "$Label : 帧高 $wantLines 行（${ViewH}地图+上下框）" "got=$($Frame.Count)"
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
function Test-HomeIdle([string]$Text, [string]$Label) {
    $rs = [regex]::Matches($Text, "(?m)^居民 #\d+\s+:\s+.*$")
    Check ($rs.Count -eq 4) "$Label : 摘要列出 4 名王国实体" "got=$($rs.Count)"
    $allIdle = $true; $distinct = @{}; $insideOk = $true; $hunterOk = $false; $othersAtk0 = $true
    foreach ($m in $rs) {
        $line = $m.Value
        if ($line -notmatch "状态=Idle") { $allIdle = $false }
        if ($line -notmatch "手持=Standby" -or $line -notmatch "beta=1\.000" -or $line -notmatch "背负=None 0/") { $allIdle = $false }
        if ($line -notmatch "据点内-已同步") { $insideOk = $false }
        $cm = [regex]::Match($line, "\((\d+),(\d+)\)")
        if (!$cm.Success) { $insideOk = $false; continue }
        $x = [int]$cm.Groups[1].Value; $y = [int]$cm.Groups[2].Value
        if ($x -lt 20 -or $x -gt 29 -or $y -lt 20 -or $y -gt 29) { $insideOk = $false }
        $key = "$x,$y"; if ($distinct.ContainsKey($key)) { $distinct[$key]++ } else { $distinct[$key] = 1 }
        if ($line -match "猎人" -and $line -match "攻击=10") { $hunterOk = $true }
        if ($line -match "伐木工|矿工" -and $line -notmatch "攻击=0") { $othersAtk0 = $false }
    }
    Check $allIdle "$Label : 4 名实体全部 Idle/Standby/beta=1.000/无背负"
    Check ($insideOk -and $distinct.Count -eq 4) "$Label : 4 名实体均在 10x10 据点内不同格子" "distinct=$($distinct.Count)"
    Check ($hunterOk -and $othersAtk0) "$Label : 仅猎人攻击力10，伐木工/矿工攻击力0"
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

Write-Host "TANK KINGDOM v3 端到端回归" -ForegroundColor Cyan
Write-Host "游戏: $Exe`n自检: $Verify`n临时: $tmp" -ForegroundColor DarkGray

# ===========================================================================
Write-Section "1. 模块层自检（verify.exe 门控）"
# ===========================================================================
$vr = Invoke-GameRaw $Verify @()
$vTotal = -999; $vFail = -999
$vm = [regex]::Match($vr.StdOut, "检查项\s*(\d+)\s*个，失败\s*(\d+)\s*个")
if ($vm.Success) { $vTotal = [int]$vm.Groups[1].Value; $vFail = [int]$vm.Groups[2].Value }
Check ($vr.ExitCode -eq 0) "verify.exe 退出码 0" "exit=$($vr.ExitCode)"
Check ($vr.StdOut -match "全部通过") "verify.exe 输出 全部通过"
Check ($vTotal -ge 300) "verify.exe 断言项数达到 v3 规模（>=300）" "total=$vTotal"
Check ($vFail -eq 0) "verify.exe 失败 0 项" "fail=$vFail"
Check ($vr.StdOut -notmatch "(?m)^\s*FAIL\b") "verify.exe 输出没有 FAIL 行"
Check ($vr.StdOut -match "TargetClaimTable" -and $vr.StdOut -match "铁矿脉" -and $vr.StdOut -match "确定性") "verify.exe 覆盖认领表/铁矿脉/确定性三块 v3 断言"

# ===========================================================================
Write-Section "2. 确定性：0.5x / 1x / 10x / --turbo 同 tick 序列指纹逐位一致"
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
Check ($fp1 -ne "" -and $fp1 -eq $fp2 -and $fp1 -eq $fp3 -and $fp1 -eq $fp4 -and $fp1 -eq $fp5 -and $fp1 -eq $fp6) "0.5x(sleep)/1x(sleep)/0.5x(turbo)/1x(turbo)/10x(turbo)/默认严格降级 指纹逐位一致" "$fp1 $fp2 $fp3 $fp4 $fp5 $fp6"
Check ((Get-SummaryInt $r3.StdOut "经过 tick") -eq 30 -and (Get-SummaryInt $r5.StdOut "经过 tick") -eq 30) "0.5x 30帧 / 10x 3帧都恰好推进 30 tick"
$f10 = Get-LastFrame $r1.StdOut 8; $f05 = Get-LastFrame $r3.StdOut 8; $f10x = Get-LastFrame $r5.StdOut 8
Check ((($f10 -join "`n") -match "倍速 1x") -and (($f05 -join "`n") -match "倍速 0\.5x") -and (($f10x -join "`n") -match "倍速 10x")) "右栏倍速分别显示 1x / 0.5x / 10x"
$time05 = Measure-Command { $script:timing05 = Run-Game @("--seed","4242","--script",$demo,"--frames","20","--speed","0.5","--plain","--view","10x6") }
Check ($time05.TotalMilliseconds -ge 1200) "0.5x 非 turbo 真实帧间睡眠翻倍（20帧耗时明显 >1.2s）" "ms=$([int]$time05.TotalMilliseconds)"
# [ 从 1x 降到 0.5x
$down = "[" + ("." * 29)
$rd = Run-Game @("--seed","4242","--script",$down,"--frames","30","--speed","1","--turbo","--plain","--view","10x6")
Check ($rd.ExitCode -eq 0 -and ((Get-LastFrame $rd.StdOut 8) -join "`n") -match "倍速 0\.5x") "[ 从默认 1x 降到 0.5x，右栏显示 倍速 0.5x"
# --speed 小数解析与最近档位/夹取
$r06 = Run-Game @("--seed","1","--speed","0.6","--script",".","--frames","1","--turbo","--plain","--view","10x6")
$r999 = Run-Game @("--seed","1","--speed","999","--script",".","--frames","1","--turbo","--plain","--view","10x6")
Check ($r06.ExitCode -eq 0 -and ((Get-LastFrame $r06.StdOut 8) -join "`n") -match "倍速 0\.5x") "--speed 0.6 取最近档 0.5x"
Check ($r999.ExitCode -eq 0 -and ((Get-LastFrame $r999.StdOut 8) -join "`n") -match "倍速 500x") "--speed 999 夹到最高档 500x"
$rs = Run-Game @("--seed","999","--script",$demo,"--frames","30","--speed","1","--turbo","--plain","--view","10x6")
Check ($rs.ExitCode -eq 0 -and (Get-Fingerprint $rs.StdOut) -ne "" -and (Get-Fingerprint $rs.StdOut) -ne $fp1) "换种子 4242->999 -> 指纹不同"
$other = "1" + ("." * 14) + "3" + ("." * 15)
$ro = Run-Game @("--seed","4242","--script",$other,"--frames","30","--speed","1","--turbo","--plain","--view","10x6")
Check ($ro.ExitCode -eq 0 -and (Get-Fingerprint $ro.StdOut) -ne "" -and (Get-Fingerprint $ro.StdOut) -ne $fp1) "同一 tick 输入由催肉改成催铁 -> 指纹不同"

# ===========================================================================
Write-Section "3. 严格全图 158x52、右栏 v3 观测台、降级与 --view"
# ===========================================================================
$strict = Run-Game @("--seed","7","--script","q","--frames","3","--turbo","--plain")
Check ($strict.ExitCode -eq 0) "严格模式重定向终端过小：退出码 0"
# stdout = 提示块（7行，位于摘要之前） + 摘要；只检查帧部分
$strictFrameText = ($strict.StdOut -split "===== 这一局 =====")[0]
$hb = @($strictFrameText -split "`r?`n" | Where-Object { $_.Trim() -ne "" -and $_ -notmatch "^===== 新的一局 =====$" })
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
$leftFull = ($ff[1..50] | ForEach-Object { $_.Substring(0, 102) }) -join "`n"
Check ($leftFull -match "##" -and $leftFull -match "~~" -and $leftFull -match "\*\*") "左栏画出山体 ## / 河流 ~~ / 矿脉 **"
Check ($leftFull -match "B" -and $leftFull -match "T" -and $leftFull -match "C" -and $leftFull -match "S" -and $leftFull -match "k") "左栏画出据点 B 与四物种 T/C/S/k"
$needlesBase = @("TANK KINGDOM", "王国观测台", "Tick 1", "倍速 1x", "运行中", "种子 7", "指纹", "[王国库存]", "木材 库存 0 | 目标 0 | 缺口 0", "木压力 [", "肉类 库存 0 | 目标 0 | 缺口 0", "肉压力 [", "铁矿 库存 0 | 目标 0 | 缺口 0", "铁压力 [", "据点 中心(25,25) | 范围 10x10 | 等级 1", "[世界生态] 自然数/自然上限 | 铁矿脉", "Tree(T) 12/12", "Cow(C) 3/3", "Sheep(S) 4/4", "Chicken(k) 5/5", "铁矿脉 6 格 | 总储量 180 | 每次 3 铁矿", "[第一层 王国 -> 群体]", "[第二层 群体 -> 个体]", "[第三层 个体层] 4 名王国实体", "#1 伐木工 o Idle", "#2 伐木工 o Idle", "#3 猎人 o Idle", "#4 矿工 o Idle", "Standby [待命] beta=1.000", "[事件消息]", "[按键提示]", "主观测 #1:")
$miss = @($needlesBase | Where-Object { $rtFull.IndexOf($_) -lt 0 })
Check ($miss.Count -eq 0) "待命帧右栏 v3 关键信息齐全（三资源/10x10/生态/矿脉/三命令/4实体/消息/提示）" ($miss -join " , ")
$rightRows = @(); for ($i=1; $i -le 50; $i++) { $rightRows += $ff[$i].Substring(102) }
$nonEmptyRight = @($rightRows | Where-Object { $_.Trim() -ne "|" -and $_.Trim() -ne "" })
Check ($nonEmptyRight.Count -eq 50 -and $rightRows[49] -match "Q 退出") "右栏 50 行内容全部输出，最后一行含 Q 退出（无裁切）"
$badChars = @("→","←","β","×","·","（","）","±","≤","≥")
$badPresent = @($badChars | Where-Object { $rtFull.IndexOf($_) -ge 0 })
Check ($badPresent.Count -eq 0) "右栏对齐区无 Unicode 歧义宽度字符（箭头/beta/乘号/中点/全角括号）" ($badPresent -join " ")

# 活动帧 tick10：三资源全催，出现 Harvest/Hunt/Mine、Work、四项分解、Top3
$act = Run-Game @("--seed","7","--speed","10","--script",("123" + ("." * 10)),"--frames","1","--turbo","--plain","--view","50x50")
$af = Get-LastFrame $act.StdOut 52
$art = Get-RightText $af 50 50
Check ($act.ExitCode -eq 0 -and $af.Count -eq 52) "活动帧（10 tick）输出完整 52 行"
$needlesActive = @("木材 库存 0 | 目标 5 | 缺口 5", "肉类 库存 0 | 目标 6 | 缺口 6", "铁矿 库存 0 | 目标 9 | 缺口 9", "木材: 压力 100 | 缺口 5/5", "肉类: 压力 100 | 缺口 6/6", "铁矿: 压力 100 | 缺口 9/9", "Harvest [伐木] beta=1.000", "Hunt [狩猎] beta=1.000", "Mine [采矿] beta=1.000", "背负 木0/1", "背负 肉0/3", "背负 铁0/3", "Harvest [伐木] beta=1.000", "Hunt [狩猎] beta=1.000", "Mine [采矿] beta=1.000", "[据点内-已同步]", "主观测 #1:", "理由:", "四项 自身", "群体", "环境", "代价", "总分", "Top3 #1", "Top3 #2", "Top3 #3")
$missA = @($needlesActive | Where-Object { $art.IndexOf($_) -lt 0 })
Check ($missA.Count -eq 0) "活动帧右栏含三资源目标缺口/三职业激活命令/Work/四项分解/Top3" ($missA -join " , ")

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
Write-Section "4. 端到端 v3：催木材 -> 砍树背负 -> 回 10x10 交货降压 -> 全员归巢"
# ===========================================================================
$woodScript = "1" + ("." * 239)
$wood = Run-Game @("--seed","7","--frames","24","--speed","10","--turbo","--plain","--view","50x50","--trace","1","--script",$woodScript)
$wOut = $wood.StdOut
Check ($wood.ExitCode -eq 0) "伐木 E2E 240 tick：退出码 0"
Check ((Get-SummaryInt $wOut "木材") -ge 5 -and (Get-SummaryInt $wOut "目标木材") -eq 5 -and (Get-SummaryInt $wOut "木材缺口") -eq 0 -and (Get-SummaryInt $wOut "木头压力") -eq 0) "伐木：木材>=目标5，缺口0，木压力0"
Check ((Get-SummaryInt $wOut "肉类") -eq 0 -and (Get-SummaryInt $wOut "铁矿") -eq 0 -and (Get-SummaryInt $wOut "目标肉类") -eq 0 -and (Get-SummaryInt $wOut "目标铁矿") -eq 0) "只催木材：肉类/铁矿账本与目标保持 0"
Test-HomeIdle $wOut "伐木完成"
$wPress = Get-TracePressure $wood.StdErr 0
$wExpect = @(100,80,60,40,20,0)
$wHasAll = $true; foreach ($p in $wExpect) { if ($wPress -notcontains $p) { $wHasAll = $false } }
Check ($wHasAll) "伐木 trace 木压力按缺口比例逐档下降 100->80->60->40->20->0" ($wPress -join ",")
Check ((Get-TraceTicks $wood.StdErr) -eq 24 -and $wood.StdErr -match "residents=4" -and $wood.StdErr -match "Woodcutter") "--trace 1 在倍速10下每帧末输出一行到 stderr（24 帧 -> 24 行），含 4 实体/职业"
Check ($wOut -match "\[事件消息\] 交货入库") "真实动态事件消息：右栏显示 [事件消息] 交货入库"
Check ($wOut -match "交货入库 木\+\d+") "交货消息含木材入库数量"

# 肉类 E2E
$meatScript = "2" + ("." * 149)
$meat = Run-Game @("--seed","7","--frames","15","--speed","10","--turbo","--plain","--view","10x6","--trace","1","--script",$meatScript)
$mOut = $meat.StdOut
Check ($meat.ExitCode -eq 0) "狩猎 E2E 150 tick：退出码 0"
Check ((Get-SummaryInt $mOut "肉类") -ge 6 -and (Get-SummaryInt $mOut "目标肉类") -eq 6 -and (Get-SummaryInt $mOut "肉类缺口") -eq 0 -and (Get-SummaryInt $mOut "肉类压力") -eq 0) "狩猎：肉类>=目标6，缺口0，肉压力0"
Check ((Get-SummaryInt $mOut "木材") -eq 0 -and (Get-SummaryInt $mOut "铁矿") -eq 0) "只催肉类：木材/铁矿保持 0"
Test-HomeIdle $mOut "狩猎完成"
$mPress = Get-TracePressure $meat.StdErr 1
$mMid = @($mPress | Where-Object { $_ -gt 0 -and $_ -lt 100 })
Check (($mPress -contains 100) -and ($mPress[-1] -eq 0) -and $mMid.Count -ge 1) "狩猎 trace 肉压力从100降到0，并出现中间比例档" ($mPress -join ",")
Check ($mOut -match "猎人.*攻击=10" -and $mOut -match "伐木工.*攻击=0" -and $mOut -match "矿工.*攻击=0") "摘要只有猎人 attack=10，伐木工/矿工 attack=0"
Check (($meat.StdErr -match "Hunter") -and ($meat.StdErr -match "Meat")) "trace 出现猎人/肉背负"

# 铁矿 E2E
$ironScript = "3" + ("." * 299)
$iron = Run-Game @("--seed","7","--frames","30","--speed","10","--turbo","--plain","--view","10x6","--trace","1","--script",$ironScript)
$iOut = $iron.StdOut
$ironQty = Get-SummaryInt $iOut "铁矿"
$ironRes = -999; $ironTiles = -999
$im = [regex]::Match($iOut, "铁矿脉\s*:\s*(\d+)\s*格\s*\|\s*总储量\s*(\d+)")
if ($im.Success) { $ironTiles = [int]$im.Groups[1].Value; $ironRes = [int]$im.Groups[2].Value }
Check ($iron.ExitCode -eq 0) "采矿 E2E 300 tick：退出码 0"
Check ($ironQty -ge 9 -and (Get-SummaryInt $iOut "目标铁矿") -eq 9 -and (Get-SummaryInt $iOut "铁矿缺口") -eq 0 -and (Get-SummaryInt $iOut "铁矿压力") -eq 0) "采矿：铁矿>=目标9，缺口0，铁压力0"
Check ((Get-SummaryInt $iOut "木材") -eq 0 -and (Get-SummaryInt $iOut "肉类") -eq 0) "只催铁矿：木材/肉类保持 0"
Check ($ironTiles -eq 6 -and $ironRes -eq (180 - $ironQty)) "矿脉6格总储量=180-已交铁矿（实采与交货守恒）" "tiles=$ironTiles reserve=$ironRes qty=$ironQty"
Test-HomeIdle $iOut "采矿完成"
$iPress = Get-TracePressure $iron.StdErr 2
Check (($iPress -contains 100) -and ($iPress[-1] -eq 0) -and ($iPress -contains 66) -and ($iPress -contains 33)) "采矿 trace 铁压力 100->66->33->0（每趟3/批次9）" ($iPress -join ",")
Check ($iron.StdErr -match "Miner" -and $iron.StdErr -match "Iron") "trace 出现矿工/铁矿背负"

# 三资源协作
$allScript = "123" + ("." * 297)
$all = Run-Game @("--seed","7","--frames","30","--speed","10","--turbo","--plain","--view","10x6","--script",$allScript)
$aOut = $all.StdOut
Check ($all.ExitCode -eq 0) "三资源协作 300 tick：退出码 0"
Check ((Get-SummaryInt $aOut "木材") -ge 5 -and (Get-SummaryInt $aOut "肉类") -ge 6 -and (Get-SummaryInt $aOut "铁矿") -ge 9 -and (Get-SummaryInt $aOut "木材缺口") -eq 0 -and (Get-SummaryInt $aOut "肉类缺口") -eq 0 -and (Get-SummaryInt $aOut "铁矿缺口") -eq 0 -and (Get-SummaryInt $aOut "木头压力") -eq 0 -and (Get-SummaryInt $aOut "肉类压力") -eq 0 -and (Get-SummaryInt $aOut "铁矿压力") -eq 0) "协作：三资源达标/缺口0/三压力0"
Test-HomeIdle $aOut "三资源协作完成"
$aRes = [regex]::Match($aOut, "铁矿脉\s*:\s*(\d+)\s*格\s*\|\s*总储量\s*(\d+)")
Check ($aRes.Success -and [int]$aRes.Groups[2].Value -eq (180 - (Get-SummaryInt $aOut "铁矿"))) "协作：矿脉总储量与交铁守恒"

# ===========================================================================
Write-Section "5. 中途停工：0 全部停工、S 全部停工；野外旧令完成，晚到交货仍入账不反弹"
# ===========================================================================
$stop0 = Run-Game @("--seed","7","--frames","10","--speed","10","--turbo","--plain","--view","10x6","--script",("2" + ("." * 38) + "0" + ("." * 80)))
$s0 = $stop0.StdOut
Check ($stop0.ExitCode -eq 0) "按 0 停工 100 tick：退出码0"
$s0Target = Get-SummaryInt $s0 "目标肉类"; $s0Meat = Get-SummaryInt $s0 "肉类"
Check ($s0Target -ge 1 -and $s0Meat -gt $s0Target) "中途按0：肉目标=停工当时库存(>=1)，晚到在途肉仍入账且库存超过目标" "target=$s0Target meat=$s0Meat"
Check ((Get-SummaryInt $s0 "肉类缺口") -eq 0 -and (Get-SummaryInt $s0 "肉类压力") -eq 0 -and (Get-SummaryInt $s0 "木头压力") -eq 0 -and (Get-SummaryInt $s0 "铁矿压力") -eq 0) "按0停工：三压力恒0，晚到交货不反弹"
Check ((Get-SummaryInt $s0 "木材") -eq 0 -and (Get-SummaryInt $s0 "铁矿") -eq 0 -and (Get-SummaryInt $s0 "目标木材") -eq 0 -and (Get-SummaryInt $s0 "目标铁矿") -eq 0) "只催过肉：木/铁目标与库存保持0"
Test-HomeIdle $s0 "按0停工归巢"
$stopS = Run-Game @("--seed","7","--frames","20","--speed","10","--turbo","--plain","--view","10x6","--script",("123" + ("." * 86) + "S" + ("." * 110)))
$sS = $stopS.StdOut
Check ($stopS.ExitCode -eq 0) "按 S 全部停工 200 tick：退出码0"
$sw = Get-SummaryInt $sS "目标木材"; $sm = Get-SummaryInt $sS "目标肉类"; $si = Get-SummaryInt $sS "目标铁矿"
$wk = Get-SummaryInt $sS "木材"; $mk = Get-SummaryInt $sS "肉类"; $ik = Get-SummaryInt $sS "铁矿"
Check ($sw -eq 2 -and $sm -eq 3 -and $si -eq 0) "按S：三项目标降为当时库存 木2/肉3/铁0" "$sw/$sm/$si"
Check ($wk -gt $sw -and $mk -gt $sm -and $ik -gt $si) "按S后晚到的木/肉/铁在途交货全部正确入账" "stocks=$wk/$mk/$ik targets=$sw/$sm/$si"
Check ((Get-SummaryInt $sS "木材缺口") -eq 0 -and (Get-SummaryInt $sS "肉类缺口") -eq 0 -and (Get-SummaryInt $sS "铁矿缺口") -eq 0 -and (Get-SummaryInt $sS "木头压力") -eq 0 -and (Get-SummaryInt $sS "肉类压力") -eq 0 -and (Get-SummaryInt $sS "铁矿压力") -eq 0) "按S停工后三缺口/三压力全0"
Test-HomeIdle $sS "按S全部停工归巢"

# ===========================================================================
Write-Section "6. 不开工基线：300 tick 无命令，4 人据点待命，生态/矿脉满额静止账本"
# ===========================================================================
$baseRun = Run-Game @("--seed","7","--frames","30","--speed","10","--turbo","--plain","--view","10x6","--script",("." * 300))
$bOut = $baseRun.StdOut
Check ($baseRun.ExitCode -eq 0) "无命令 300 tick：退出码0"
Check ((Get-SummaryInt $bOut "木材") -eq 0 -and (Get-SummaryInt $bOut "肉类") -eq 0 -and (Get-SummaryInt $bOut "铁矿") -eq 0 -and (Get-SummaryInt $bOut "目标木材") -eq 0 -and (Get-SummaryInt $bOut "目标肉类") -eq 0 -and (Get-SummaryInt $bOut "目标铁矿") -eq 0 -and (Get-SummaryInt $bOut "手动注入") -eq 0) "无命令：三库存/三目标全0，手动注入0次"
Check ((Get-SummaryInt $bOut "木头压力") -eq 0 -and (Get-SummaryInt $bOut "肉类压力") -eq 0 -and (Get-SummaryInt $bOut "铁矿压力") -eq 0) "无命令：三压力全0"
Check ($bOut -match "生态 Tree : 12/12" -and $bOut -match "生态 Cow : 3/3" -and $bOut -match "生态 Sheep : 4/4" -and $bOut -match "生态 Chicken : 5/5" -and (Get-SummaryInt $bOut "剩余树") -eq 12) "无命令：四物种自然数保持满额 Tree12/Cow3/Sheep4/Chicken5"
Check ($bOut -match "铁矿脉\s*:\s*6 格 \| 总储量 180") "无命令：矿脉6格总储量180分毫未动"
Test-HomeIdle $bOut "无命令基线"
Check ($baseRun.StdErr -eq "") "未加 --trace 时 stderr 为空"

# ===========================================================================
Write-Section "7. 边界 / 重开 / --help"
# ===========================================================================
$tinyMap = Run-Game @("--seed","1","--width","5","--height","5","--trees","0","--script",".","--frames","1","--turbo","--plain")
Check ($tinyMap.ExitCode -eq 0 -and $tinyMap.StdOut -match "地图\s*:\s*5 x 5" -and $tinyMap.StdOut -match "Tree : 0/0") "5x5 极小球地图不崩（0 树）"
$walls = Run-Game @("--seed","1","--walls","60","--script",".","--frames","1","--turbo","--plain","--view","10x6")
Check ($walls.ExitCode -eq 0 -and $walls.StdOut -match "地图\s*:\s*50 x 50" -and $walls.StdOut -match "状态=Idle") "60% 高密度山体不崩，四实体正常"
$noTree = Run-Game @("--seed","1","--trees","0","--frames","15","--speed","10","--turbo","--plain","--view","10x6","--script",("1" + ("." * 149)))
$nt = $noTree.StdOut
Check ($noTree.ExitCode -eq 0 -and (Get-SummaryInt $nt "木材") -eq 0 -and (Get-SummaryInt $nt "目标木材") -eq 5 -and (Get-SummaryInt $nt "木材缺口") -eq 5 -and (Get-SummaryInt $nt "木头压力") -eq 100 -and $nt -match "剩余树\s*:\s*0") "0 棵树催木材不崩：目标5/缺口5/压力100，木材0且无人白跑"
$manyTrees = Run-Game @("--seed","1","--trees","999","--script",".","--frames","1","--turbo","--plain","--view","10x6")
Check ($manyTrees.ExitCode -eq 0 -and (Get-SummaryInt $manyTrees.StdOut "剩余树") -eq 999 -and $manyTrees.StdOut -match "Tree : 999/999") "要 999 棵树：全部合法落地，数量999不崩"
$maxSpeed = Run-Game @("--seed","1","--speed","999","--frames","1","--turbo","--plain","--view","10x6","--script",("." * 600))
Check ($maxSpeed.ExitCode -eq 0 -and (Get-SummaryInt $maxSpeed.StdOut "经过 tick") -eq 500 -and (((Get-LastFrame $maxSpeed.StdOut 8) -join "`n") -match "倍速 500x")) "--speed 999 夹到 500x：一帧500 tick，面板显示 倍速 500x"
$restart = Run-Game @("--seed","11","--script","r....q","--frames","12","--speed","1","--turbo","--plain","--view","10x6")
$markerCount = ([regex]::Matches($restart.StdOut, "===== 新的一局 =====")).Count
Check ($restart.ExitCode -eq 0 -and $markerCount -eq 2) "重开触发新一局标记（首次 + 重开 = 2）" "markers=$markerCount"
Check ((Get-SummaryInt $restart.StdOut "种子") -eq 1032213998) "重开后种子按 LCG 变化（11 -> 1032213998）"
$help = Run-Game @("--help")
Check ($help.ExitCode -eq 0 -and $help.StdOut -match "--speed" -and $help.StdOut -match "0\.5" -and $help.StdOut -match "--view" -and $help.StdOut -match "--seed" -and $help.StdOut -match "--turbo") "--help 列出 --seed/--view/--speed(含0.5)/--turbo"
Check ($help.StdOut -match "1/w" -and $help.StdOut -match "2 催肉类" -and $help.StdOut -match "3 催铁矿" -and $help.StdOut -match "0/S" -and $help.StdOut -match "0\.5x") "--help 列出 v3 按键 1/2/3/0/S 与 0.5x 档位"

# ===========================================================================
Write-Host "`n===== 端到端回归结果 =====" -ForegroundColor Cyan
$total = $script:pass + $script:fail
if ($script:fail -eq 0) {
    Write-Host "通过 $($script:pass) / $total 项，失败 0 项" -ForegroundColor Green
    Write-Host "全部通过" -ForegroundColor Green
    exit 0
} else {
    Write-Host "通过 $($script:pass) / $total 项，失败 $($script:fail) 项" -ForegroundColor Red
    exit 1
}
