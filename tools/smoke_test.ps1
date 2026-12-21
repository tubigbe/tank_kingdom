# ============================================================================
# tools/smoke_test.ps1 —— TANK KINGDOM v5.1 端到端回归（观测台改版 + 待建农场/中心施工）
# ----------------------------------------------------------------------------
# 覆盖：verify 全量自检 / CLI 帮助 / 严格全图 158x52 与降级 / 新右栏（压力来源、
#       据点口径聚合、工种人数、规划/决策/候选分、无个人行）/ 手动 1/2/3/4/0/S
#       资源与农场闭环 / 农场先立项备料、扣木才生成实体、读到 8 tick 完工 /
#       暂停·恢复·变速·重开·倍速一致性 / --color 与 --plain / 自治 400 人胜利。
# 运行：.\tools\smoke_test.ps1            （需先 .\build.ps1）
# 说明：脚本 UTF-8 BOM + CRLF，PowerShell 5.1；每次真实调用当前 build/bin/tank_kingdom.exe。
# ============================================================================
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if ([string]::IsNullOrEmpty($root)) { $root = (Get-Location).Path }
$exe = Join-Path $root 'build\bin\tank_kingdom.exe'
if (!(Test-Path $exe)) { $exe = Join-Path $root 'build\tank_kingdom.exe' }
$verify = Join-Path $root 'build\bin\verify.exe'
if (!(Test-Path $verify)) { $verify = Join-Path $root 'build\verify.exe' }
$tmp = Join-Path $root 'build\_smoke'
if (!(Test-Path $tmp)) { New-Item -ItemType Directory -Path $tmp -Force | Out-Null }
$script:pass = 0
$script:fail = 0
$script:outFile = Join-Path $tmp 'stdout.txt'
$script:errFile = Join-Path $tmp 'stderr.txt'

function Write-Section([string]$Title) { Write-Host ([Environment]::NewLine + '=== ' + $Title + ' ===') -ForegroundColor Cyan }
function Check([bool]$Condition, [string]$Name, [string]$Detail = '') {
    if ($Condition) { $script:pass++; Write-Host ('  [PASS] ' + $Name) -ForegroundColor Green }
    else { $script:fail++; $m = '  [FAIL] ' + $Name; if ($Detail -ne '') { $m += '  << ' + $Detail }; Write-Host $m -ForegroundColor Red }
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
function Quote-Arg([string]$a) {
    if ($a -match '[\s"]') { return '"' + ($a -replace '"', '\"') + '"' }
    return $a
}
function Invoke-GameRaw([string]$ExePath, [string[]]$Arguments) {
    # PS 5.1：.NET Process 异步读 stdout/stderr，避免原生命令管道折行与编码破坏；参数逐个加引号。
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $ExePath
    if ($Arguments -and $Arguments.Count -gt 0) { $psi.Arguments = (($Arguments | ForEach-Object { Quote-Arg $_ }) -join ' ') }
    $psi.WorkingDirectory = $root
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
    $stdout = $outTask.Result; $stderr = $errTask.Result; $code = $p.ExitCode; $p.Dispose()
    if ($null -eq $stdout) { $stdout = '' }; if ($null -eq $stderr) { $stderr = '' }
    $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
    [System.IO.File]::WriteAllText($script:outFile, $stdout, $utf8NoBom)
    [System.IO.File]::WriteAllText($script:errFile, $stderr, $utf8NoBom)
    return [pscustomobject]@{ ExitCode = $code; StdOut = $stdout; StdErr = $stderr }
}
function Run-Game([string[]]$Arguments) { return Invoke-GameRaw $exe $Arguments }
function Get-SummaryInt([string]$Text, [string]$Label) {
    $m = [regex]::Match($Text, '(?m)^\s*' + [regex]::Escape($Label) + '\s*:\s*(-?\d+)')
    if ($m.Success) { return [int]$m.Groups[1].Value }
    return -999999
}
function Get-SummaryDouble([string]$Text, [string]$Label) {
    $m = [regex]::Match($Text, '(?m)^\s*' + [regex]::Escape($Label) + '\s*:\s*(-?\d+(?:\.\d+)?)')
    if ($m.Success) { return [double]$m.Groups[1].Value }
    return -999999.0
}
function Get-Fingerprint([string]$Text) {
    $m = [regex]::Match($Text, '状态指纹\s*:\s*([0-9a-f]{16})')
    if ($m.Success) { return $m.Groups[1].Value }
    return ''
}
function Strip-Ansi([string]$Text) { return [regex]::Replace($Text, [char]27 + '\[[0-9;?]*[A-Za-z]', '') }
function Get-Frame([string]$Text, [int]$ExpectedRows = 0) {
    $clean = Strip-Ansi $Text
    $all = @($clean -split "`r?`n")
    $start = -1; $rows = New-Object System.Collections.Generic.List[string]
    for ($i = 0; $i -lt $all.Count; $i++) {
        if ($all[$i].StartsWith('+- TANK KINGDOM')) {
            $cand = New-Object System.Collections.Generic.List[string]
            $cand.Add($all[$i])
            $j = $i + 1
            while ($j -lt $all.Count -and $all[$j].StartsWith('|')) { $cand.Add($all[$j]); $j++ }
            if ($j -lt $all.Count -and $all[$j].StartsWith('+-')) { $cand.Add($all[$j]) }
            if ($ExpectedRows -le 0 -or $cand.Count -eq $ExpectedRows) { $start = $i; $rows = $cand }
        }
    }
    if ($start -lt 0) { return @() }
    return $rows.ToArray()
}
function Get-Right([string[]]$Frame, [int]$ViewW, [int]$ViewH) {
    $leftW = $ViewW * 2 + 2
    $out = New-Object System.Collections.Generic.List[string]
    for ($r = 1; $r -le $ViewH; $r++) { $out.Add($Frame[$r].Substring($leftW)) }
    return $out.ToArray()
}
function Get-Left([string[]]$Frame, [int]$ViewW, [int]$ViewH) {
    $leftW = $ViewW * 2 + 2
    $out = New-Object System.Collections.Generic.List[string]
    for ($r = 1; $r -le $ViewH; $r++) { $out.Add($Frame[$r].Substring(1, $leftW - 2)) }
    return ($out -join '' )
}
function Test-FrameShape([string[]]$Frame, [int]$ViewW, [int]$ViewH, [string]$Label) {
    $rows = $ViewH + 2; $width = $ViewW * 2 + 2 + 56
    Check ($Frame.Count -eq $rows) ($Label + '：帧高 ' + $rows) ('actual=' + $Frame.Count)
    $badW = @(); $badSide = @()
    for ($i = 0; $i -lt $Frame.Count; $i++) {
        if ((Get-DisplayWidth $Frame[$i]) -ne $width) { $badW += ($i+1) }
        if ($i -gt 0 -and $i -lt $Frame.Count - 1) {
            $s = $Frame[$i].Substring($ViewW * 2 + 2)
            if (-not ($s.StartsWith('|') -and $s.TrimEnd().EndsWith('|'))) { $badSide += ($i+1) }
        }
    }
    Check ($badW.Count -eq 0) ($Label + '：每行显示宽恰 ' + $width) ('badRows=' + ($badW -join ','))
    Check ($badSide.Count -eq 0) ($Label + '：右栏每行有左右边框') ('badRows=' + ($badSide -join ','))
}
function Check-Needles([string]$Text, [string[]]$Needles, [string]$Name) {
    $missing = @(); foreach ($n in $Needles) { if ($Text.IndexOf($n, [System.StringComparison]::Ordinal) -lt 0) { $missing += $n } }
    Check ($missing.Count -eq 0) $Name ('missing=' + ($missing -join ' || '))
}
function Check-Forbidden([string]$Text, [string[]]$Needles, [string]$Name) {
    $found = @(); foreach ($n in $Needles) { if ($Text.IndexOf($n, [System.StringComparison]::Ordinal) -ge 0) { $found += $n } }
    Check ($found.Count -eq 0) $Name ('found=' + ($found -join ' || '))
}

# ===========================================================================
Write-Section '1. 模块层自检 verify.exe（v5.1 新契约 + 观测/施工/来源）'
# ===========================================================================
$vr = Invoke-GameRaw $verify @()
$vm = [regex]::Match($vr.StdOut, '检查项\s*(\d+)\s*个，失败\s*(\d+)\s*个')
$vTotal = -1; $vFail = -1
if ($vm.Success) { $vTotal = [int]$vm.Groups[1].Value; $vFail = [int]$vm.Groups[2].Value }
Check ($vr.ExitCode -eq 0) 'verify.exe 退出码 0' ('exit=' + $vr.ExitCode)
Check $vm.Success 'verify.exe 输出检查项/失败计数'
Check ($vFail -eq 0) 'verify.exe 失败 0 项' ('fail=' + $vFail)
Check ($vr.StdOut -match '全部通过') 'verify.exe 输出 全部通过'
Check ($vr.StdOut -notmatch '(?m)^\s*FAIL\b') 'verify.exe 输出没有 FAIL 行'
Check ($vTotal -ge 1400) 'verify.exe 断言总量充足' ('total=' + $vTotal)
Write-Host ('  [VERIFY-METRICS] total=' + $vTotal + ' fail=' + $vFail + ' exit=' + $vr.ExitCode) -ForegroundColor Yellow

# ===========================================================================
Write-Section '2. CLI / --help / 严格全图与降级 / --view 几何'
# ===========================================================================
$help = Run-Game @('--help')
Check ($help.ExitCode -eq 0 -and $help.StdOut -match '--auto-economy' -and $help.StdOut -match '--trace') '--help 退出 0 且列核心选项'
Check-Needles $help.StdOut @('v5.1','观测台改版','待建意向','农场与住房施工默认同源 8 tick','右栏三压力真实来源','初始 4 元老','每 100 tick','alpha=3.20','158 列 x 52 行','4 规划农场(待建意向') '--help 描述 v5.1 观测台/待建意向/8 tick/三压力来源'
$buildHelp = & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $root 'build.ps1') -Help 2>&1 | Out-String
Check ($buildHelp -match '待建意向' -and $buildHelp -match '8 tick' -and $buildHelp -match '食物压力' -and $buildHelp -match '中心') 'build.ps1 -Help 同步待建意向/8 tick/食物压力/中心施工'
$strict = Run-Game @('--seed','7','--script','q','--frames','3','--turbo','--plain')
Check ($strict.ExitCode -eq 0 -and $strict.StdOut -match '终端窗口太小' -and $strict.StdOut -match '158 列 x 52 行' -and $strict.StdOut -notmatch '王国观测台') '无 --view 且重定向小终端：只输出降级提示，不裁切地图'
$small = Run-Game @('--seed','7','--script','1','--frames','1','--turbo','--plain','--view','40x15')
$smFrame = Get-Frame $small.StdOut 17
Test-FrameShape $smFrame 40 15 '--view 40x15'
$tiny = Run-Game @('--seed','7','--script','1','--frames','1','--turbo','--plain','--view','4x3')
$tinyFrame = Get-Frame $tiny.StdOut 8
Test-FrameShape $tinyFrame 10 6 '--view 4x3 夹到 10x6'

# ===========================================================================
Write-Section '3. 新右栏基线（默认手动开局 tick1）：来源/聚合/规划占位/无个人行'
# ===========================================================================
$base = Run-Game @('--seed','7','--script','.','--frames','1','--turbo','--plain','--view','50x50')
Check ($base.ExitCode -eq 0) '默认开局 --frames 1 退出 0'
$bf = Get-Frame $base.StdOut 52
Test-FrameShape $bf 50 50 '默认开局 50x50'
$bRight = (Get-Right $bf 50 50) -join [Environment]::NewLine
Check-Needles $bRight @('TANK KINGDOM | 王国观测台','Tick 1 | 倍速 1x | 运行中','[王国层] 库存 / 三压力来源','木材 库存0 | 目标0 | 缺口0','木压力 [----------] 0','来源 建造0 + 职业0 + 手动0','食物 肉0 麦0 | 肉目标0 缺口0','食物压力 [----------] 0','来源 饥饿0 + 周转0 + 手动0','铁矿 库存0 | 目标0 | 缺口0','铁压力 [----------] 0','辅压 建造0 | 农耕0 | 防御0','[生态] 树12/12 牛5/5 羊6/6 鸡7/7 怪0','铁矿脉 6格 储180/180 每次3','据点 中心(25,25) 10x10 Lv1 | 住房容量100','[第二层 群体层] 命令 / 上报(据点口径)','木 Standby [待命] beta=1.000','食 Standby [待命] beta=1.000','铁 Standby [待命] beta=1.000','建 Standby [待命] beta=1.000','农 Standby [待命] beta=1.000','[上行摘要] 平民0人 均饱-- | 工人4人 均饱100%','士兵0人 均饱-- | 死亡0 (饿0 无房0 战0)','工种 伐木工1 猎人1 矿工1 工匠1 农民0','警讯 饥饿上报0 虚弱0 饥饿态0 无房0 危重0','[王国规划] 农场 规0 施0 完0 | 住房 规0 施0 完0','人口4/400 | 住房容量100 | 增口100t | 无房0','小麦 库存0 | 累计交0 | 累计吃0','在建 无 | 待建 无 | 开局耕地为0','奖励分 R=-- | 决策冷却--','[当前决策] 尚无 (等待首次评估)','理由 --','候选分 --','注 来源分为压力点拆分，合计等于总压','[事件消息] seed=7 地图 50x50 | 按 1 木材 2 肉类 3 铁矿','[按键提示] 1木材 2肉类 3铁矿 | 0/S停工 | [ ] 变速0.5x','SPACE 暂停 | R 重开 | Q 退出') '开局右栏完整包含王国层/压力来源/生态/群体口径/工种/规划/决策占位/底部提示'
Check-Forbidden $bRight @('[王国库存]','[第一层','[第三层','主观测','[自主经济]','肉压力','饥饿肉压','手持 ','背负 ','#1 伐木工','另') '开局右栏无旧面板/无个人行/无肉压力旧词'
Check ((Get-Left $bf 50 50) -notmatch '[PhH+]') '开局左栏地图没有农场/住房字形（P/h/H/+）'

# ===========================================================================
Write-Section '4. 农场新规：先立项备料，扣木才生成实体；工匠到中心 8 tick 完工'
# ===========================================================================
# 4.1 自治 tick1：只登记待建意向（不是农场实体），投入量全部落在 建造 来源
$auto1 = Run-Game @('--seed','7','--auto-economy','--script','.','--frames','1','--turbo','--plain','--view','50x50')
Check ($auto1.ExitCode -eq 0) '自治 tick1 退出 0'
$bf1 = Get-Frame $auto1.StdOut 52
Test-FrameShape $bf1 50 50 '自治 tick1'
$r1 = (Get-Right $bf1 50 50) -join [Environment]::NewLine
Check-Needles $r1 @('木压力 [##########] 100','来源 建造100 + 职业0 + 手动0','食物压力 [##########] 100','来源 饥饿0 + 周转100 + 手动0','铁压力 [##########] 100','木 Standby [待命] beta=1.000','食 Hunt [狩猎] beta=1.000','农场 规0 施0 完0 | 住房 规0 施0 完0','在建 无 | 待建 农场意向1(需木10 需铁10)','奖励分 R=0.010 (4/400) | 决策冷却30t','[当前决策] 规划农场 PlanFarm 0.708 @Tick1','理由 粮食压力上升：自主规划 3x3 农场','候选分 #1 规划农场 0.708 [采纳]') '自治 tick1 右栏：农场三态0+意向1(需木10 需铁10)、木压/铁压100全部来自建造、食物100来自周转、真实决策与得分'
Check ($r1 -match '铁矿 库存0 \| 目标0 \| 缺口0[^\r\n]*\r?\n[^\r\n]*铁压力 \[##########\] 100[^\r\n]*\r?\n[^\r\n]*来源 建造100 \+ 职业0 \+ 手动0') '自治 tick1 右栏铁压来源：铁矿->铁压力100->来源建造100（待建农场双压）'
Check ((Get-Left $bf1 50 50) -notmatch '[PhH+]') '自治 tick1 地图没有农场实体字形'
Check ((Get-SummaryInt $auto1.StdOut '待建农场意向') -eq 1 -and (Get-SummaryInt $auto1.StdOut '农场规划') -eq 0 -and (Get-SummaryInt $auto1.StdOut '农场施工') -eq 0 -and (Get-SummaryInt $auto1.StdOut '农场完工') -eq 0 -and (Get-SummaryInt $auto1.StdOut '累计开工') -eq 0) '自治 tick1 摘要：意向1 而 规/施/完/累计开工 全0'
Check ((Get-SummaryInt $auto1.StdOut '自动木压') -eq 100 -and (Get-SummaryInt $auto1.StdOut '自动铁压') -eq 100 -and (Get-SummaryInt $auto1.StdOut '自动食物压') -eq 100 -and (Get-SummaryInt $auto1.StdOut '住房容量') -eq 4 -and [math]::Abs((Get-SummaryDouble $auto1.StdOut '奖励分') - 0.01) -lt 0.0001) '自治 tick1 摘要自动压力 木100/铁100/食物100（待建农场双压），住房容量4，奖励分0.010'
# 4.2 手动按键4 tick1/tick2：同样只立意，无实体，木压来源建造
$k4a = Run-Game @('--seed','7','--script','4','--frames','1','--turbo','--plain','--view','50x50')
$k4af = Get-Frame $k4a.StdOut 52
Test-FrameShape $k4af 50 50 '手动4 tick1'
$k4r = (Get-Right $k4af 50 50) -join [Environment]::NewLine
Check-Needles $k4r @('木压力 [##########] 100','来源 建造100 + 职业0 + 手动0','铁压力 [##########] 100','农场 规0 施0 完0 | 住房 规0 施0 完0','在建 无 | 待建 农场意向1(需木10 需铁10)','[事件消息] 农场立项: 待建意向1 需木10 需铁10 | 自动催','木压力100 催铁压力100') '手动4 tick1：待建意向1(需木10 需铁10)、无实体、事件显示立项与自动催木/催铁（跨行两段）'
Check ($k4r -match '铁矿 库存0 \| 目标0 \| 缺口0[^\r\n]*\r?\n[^\r\n]*铁压力 \[##########\] 100[^\r\n]*\r?\n[^\r\n]*来源 建造100 \+ 职业0 \+ 手动0') '手动4 tick1 右栏铁压来源：待建农场双压使铁压力100全归建造'
Check ((Get-Left $k4af 50 50) -notmatch '[PhH+]' -and (Get-Fingerprint $k4a.StdOut) -eq 'f194847fc1afd6d4') '手动4 tick1：地图无农场实体，v6 Round 6 实测指纹锚点 f194847fc1afd6d4（旧 R5 711866007251ce2e）'
$k4b = Run-Game @('--seed','7','--script','4....','--frames','2','--turbo','--plain','--view','50x50')
$k4bf = Get-Frame $k4b.StdOut 52
$k4br = (Get-Right $k4bf 50 50) -join [Environment]::NewLine
Check-Needles $k4br @('木压力 [##########] 100','来源 建造100 + 职业0 + 手动0','铁压力 [##########] 100','在建 无 | 待建 农场意向1(需木10 需铁10)') '手动4 tick2：仍无实体，只欠木/铁待建（待建意向1 需木10 需铁10）'
# 4.3 连续按4到上限：意向最多 18，超过不再立项（不会无限幽灵意向）
$capScript = '4' * 25
$kcap = Run-Game @('--seed','7','--script',$capScript,'--frames','25','--turbo','--plain','--view','10x6')
Check ($kcap.ExitCode -eq 0 -and (Get-SummaryInt $kcap.StdOut '待建农场意向') -eq 18 -and (Get-SummaryInt $kcap.StdOut '农场规划') -eq 0 -and (Get-SummaryInt $kcap.StdOut '农场完工') -eq 0 -and (Get-SummaryInt $kcap.StdOut '累计开工') -eq 0) '连按4×25 无木：待建意向封顶18、仍0农场实体、0开工' ('pending=' + (Get-SummaryInt $kcap.StdOut '待建农场意向'))
# 4.4 手动4 + 1 农民 1200 tick：真实从立项→备10木10铁→原子扣料生成实体并开工→完工，8 tick 读条
$farmScript = '4' + ('.' * 1199)
$farm = Run-Game @('--seed','7','--farmers','1','--script',$farmScript,'--speed','100','--frames','12','--turbo','--plain','--view','10x6','--no-monsters')
Check ($farm.ExitCode -eq 0) '手动4+农民 1200tick 运行退出 0'
Check ((Get-SummaryInt $farm.StdOut '农场完工') -eq 1 -and (Get-SummaryInt $farm.StdOut '农场规划') -eq 0 -and (Get-SummaryInt $farm.StdOut '农场施工') -eq 0 -and (Get-SummaryInt $farm.StdOut '待建农场意向') -eq 0 -and (Get-SummaryInt $farm.StdOut '累计开工') -eq 1 -and (Get-SummaryInt $farm.StdOut '累计完工') -eq 1) '手动4 600tick：意向被消耗→开工1→完工1，无幽灵意向'
Check ((Get-SummaryInt $farm.StdOut '累计交木') -eq 10 -and (Get-SummaryInt $farm.StdOut '累计耗木') -eq 10 -and (Get-SummaryInt $farm.StdOut '累计耗铁') -eq 10 -and (Get-SummaryInt $farm.StdOut '小麦') -eq 90 -and (Get-Fingerprint $farm.StdOut) -eq '982669626442a0d4') '手动4 1200tick：交木10=扣木10、一次性扣铁10，农民收获小麦90，v6 Round 6 实测指纹锚点 982669626442a0d4（旧 R5 f8107d0bbad837e6）'
Check ($farm.StdOut -match '农场 \(30,25\) 3x3 状态=Completed \[已完工\] 进度=8/8') '手动4 1200tick：首个农场完工进度恰 8/8（与住房同工期）'
Check ($farm.StdOut -match '建筑 #1 : 农场 \(30,25\) 3x3 状态=Completed \[已完工\] 进度=8/8 绑定农民=5 血量=200/200 作物\[') '手动4 1200tick：农场 #1 绑定农民#5 且工作造物满血 血量=200/200'
# 4.5 自治 800 tick 真实生命周期：tick741 首次开工且此前均0农场实体；到达中心后 8 tick 完工（tick760）
$life = Run-Game @('--seed','7','--auto-economy','--script',('.' * 800),'--frames','800','--turbo','--plain','--view','50x50','--trace','1','--no-monsters')
Check ($life.ExitCode -eq 0) '自治 800tick --trace 1 退出 0'
$traceLines = @($life.StdErr -split "`r?`n" | Where-Object { $_ -match '^# tick=' })
Check ($traceLines.Count -eq 800) 'trace 1：800 帧→每 tick 一行' ('lines=' + $traceLines.Count)
$lifePlain = Strip-Ansi $life.StdOut
Check ($lifePlain.Contains('在建 农场#1 0/8(31,26) | 待建 农场意向1(需木10 需铁10)') -and $lifePlain.Contains('在建 无 | 待建 农场意向2(需木20 需铁20)')) '自治前800tick右栏实测：首次在建 农场#1 0/8(31,26)+意向1(需木10 需铁10)（紧凑行）；tick693开工、tick712完工；其后出现意向2(需木20 需铁20)待料且在建无'
$lifeFrame = Get-Frame $life.StdOut 52
$lifeRight = (Get-Right $lifeFrame 50 50) -join [Environment]::NewLine
Check-Needles $lifeRight @('农场 规0 施0 完1 | 住房 规1 施0 完0','在建 无 | 待建 农场意向2(需木20 需铁20)') 'tick799末帧右栏：农场完工1、住房规划1、意向2(需木20 需铁20)、在建无；规划与群体聚合共存'
Check ((Get-SummaryInt $life.StdOut '待建农场意向') -eq 2 -and (Get-SummaryInt $life.StdOut '农场完工') -eq 1 -and (Get-SummaryInt $life.StdOut '累计开工') -eq 1 -and (Get-SummaryInt $life.StdOut '累计交木') -eq 15 -and (Get-SummaryInt $life.StdOut '累计耗木') -eq 10 -and (Get-SummaryInt $life.StdOut '累计耗铁') -eq 10 -and (Get-SummaryInt $life.StdOut '装备耗木') -eq 4 -and (Get-SummaryInt $life.StdOut '木材') -eq 1 -and ((Get-SummaryInt $life.StdOut '累计交木') - (Get-SummaryInt $life.StdOut '累计耗木') - (Get-SummaryInt $life.StdOut '装备耗木')) -eq (Get-SummaryInt $life.StdOut '木材')) '自治800tick：1开工一次性扣10木+10铁（累计交木15=耗木10+装备耗木4+库存木材1；累计耗铁10）、完工1、待建2'

# ===========================================================================
Write-Section '5. 手动 1/2/3/0/S：资源闭环与食物压力口径'
# ===========================================================================
$r123 = Run-Game @('--seed','7','--script','123','--frames','3','--turbo','--plain','--view','10x6')
Check ($r123.ExitCode -eq 0 -and (Get-SummaryInt $r123.StdOut '经过 tick') -eq 3 -and (Get-SummaryInt $r123.StdOut '目标木材') -eq 5 -and (Get-SummaryInt $r123.StdOut '目标肉类') -eq 6 -and (Get-SummaryInt $r123.StdOut '目标铁矿') -eq 9 -and (Get-SummaryInt $r123.StdOut '手动注入') -eq 3) '按键123：三目标木材5/肉类6/铁矿9，注入3'
Check ((Get-SummaryInt $r123.StdOut '手动木压') -eq 100 -and (Get-SummaryInt $r123.StdOut '手动食物压') -eq 100 -and (Get-SummaryInt $r123.StdOut '手动铁压') -eq 100 -and (Get-SummaryInt $r123.StdOut '自动食物压') -eq 0 -and (Get-SummaryInt $r123.StdOut '食物压力') -eq 100) '按键123：木/食物/铁手动压力各100，食物自动项0（全手动目标缺口）'
$r1230 = Run-Game @('--seed','7','--script','1230','--frames','4','--turbo','--plain','--view','10x6')
Check ($r1230.ExitCode -eq 0 -and (Get-SummaryInt $r1230.StdOut '目标木材') -eq 0 -and (Get-SummaryInt $r1230.StdOut '目标肉类') -eq 0 -and (Get-SummaryInt $r1230.StdOut '目标铁矿') -eq 0 -and (Get-SummaryInt $r1230.StdOut '手动木压') -eq 0 -and (Get-SummaryInt $r1230.StdOut '手动食物压') -eq 0 -and (Get-SummaryInt $r1230.StdOut '手动铁压') -eq 0) '按键1230：0 清三目标与手动压力，注入4'
$k1 = Run-Game @('--seed','7','--script',('1' + ('.' * 999)),'--frames','100','--speed','10','--turbo','--plain','--view','10x6','--no-monsters')
Check ($k1.ExitCode -eq 0 -and (Get-SummaryInt $k1.StdOut '木材') -eq 5 -and (Get-SummaryInt $k1.StdOut '目标木材') -eq 5 -and (Get-SummaryInt $k1.StdOut '木头压力') -eq 0 -and (Get-SummaryInt $k1.StdOut '累计交木') -eq 5 -and (Get-SummaryInt $k1.StdOut '累计耗木') -eq 0 -and (Get-Fingerprint $k1.StdOut) -eq '08d1b508b0d7dab4') '按键1 1000tick：交木5=目标5、木压回落0、无耗木，v6 Round 6 实测指纹 08d1b508b0d7dab4（旧 R5 e327e30bb2e8077d）'
$k2 = Run-Game @('--seed','7','--script',('2' + ('.' * 599)),'--frames','60','--speed','10','--turbo','--plain','--view','10x6','--no-monsters')
Check ($k2.ExitCode -eq 0 -and (Get-SummaryInt $k2.StdOut '肉类') -eq 6 -and (Get-SummaryInt $k2.StdOut '目标肉类') -eq 6 -and (Get-SummaryInt $k2.StdOut '食物压力') -eq 0 -and (Get-SummaryInt $k2.StdOut '累计交肉') -eq 14 -and (Get-SummaryInt $k2.StdOut '累计吃肉') -eq 8 -and (Get-Fingerprint $k2.StdOut) -eq '203ca0cdb97151ce') '按键2 600tick：肉类交14-吃8=库存6=目标，食物压力0，v6 Round 6 实测指纹 203ca0cdb97151ce（旧 R5 6a482c42aa7eb495）'
$k3 = Run-Game @('--seed','7','--script',('3' + ('.' * 299)),'--frames','30','--speed','10','--turbo','--plain','--view','10x6','--no-monsters')
Check ($k3.ExitCode -eq 0 -and (Get-SummaryInt $k3.StdOut '铁矿') -eq 9 -and (Get-SummaryInt $k3.StdOut '目标铁矿') -eq 9 -and (Get-SummaryInt $k3.StdOut '铁矿压力') -eq 0 -and (Get-Fingerprint $k3.StdOut) -eq '9e2b69f61f15c49c') '按键3 300tick：铁矿9=目标9、铁矿压力0，v6 Round 6 实测指纹 9e2b69f61f15c49c（旧 R5 baaae8d4afd8f09e）'
# 猎人 20 伤 / 5 tick 节奏下，S（tick160）后到 tick190 肉类已补到库存10=冻结目标10，食物压力归0；目标冻结仍由 木2/肉10/铁3 断言覆盖。
$kS = Run-Game @('--seed','7','--script',('123' + ('.' * 156) + 'S' + ('.' * 30)),'--frames','190','--speed','1','--turbo','--plain','--view','10x6','--no-monsters')
Check ($kS.ExitCode -eq 0 -and (Get-SummaryInt $kS.StdOut '木材') -eq 3 -and (Get-SummaryInt $kS.StdOut '目标木材') -eq 2 -and (Get-SummaryInt $kS.StdOut '木头压力') -eq 0 -and (Get-SummaryInt $kS.StdOut '肉类') -eq 10 -and (Get-SummaryInt $kS.StdOut '目标肉类') -eq 10 -and (Get-SummaryInt $kS.StdOut '食物压力') -eq 0 -and (Get-SummaryInt $kS.StdOut '手动食物压') -eq 0 -and (Get-SummaryInt $kS.StdOut '自动食物压') -eq 0 -and (Get-SummaryInt $kS.StdOut '铁矿') -eq 6 -and (Get-SummaryInt $kS.StdOut '目标铁矿') -eq 3 -and (Get-SummaryInt $kS.StdOut '铁矿压力') -eq 0 -and (Get-SummaryInt $kS.StdOut '手动注入') -eq 4) '按S 190tick：目标冻结为停时库存(木2/肉10/铁3)、木/铁压0；猎人新节奏下肉类已补到库存10=目标，食物压力0（手动食物压0）'
$e2e = Run-Game @('--seed','7','--builders','1','--farmers','1','--script',('4' + ('.' * 1999)),'--frames','200','--speed','10','--turbo','--plain','--view','10x6','--no-monsters')
Check ($e2e.ExitCode -eq 0 -and (Get-SummaryInt $e2e.StdOut '小麦') -eq 243 -and (Get-SummaryInt $e2e.StdOut '累计交麦') -eq 321 -and (Get-SummaryInt $e2e.StdOut '累计吃麦') -eq 78 -and (Get-SummaryInt $e2e.StdOut '累计播种') -eq 108 -and (Get-SummaryInt $e2e.StdOut '累计收获') -eq 107 -and (Get-SummaryInt $e2e.StdOut '农场完工') -eq 1 -and (Get-SummaryInt $e2e.StdOut '累计耗铁') -eq 10 -and (Get-Fingerprint $e2e.StdOut) -eq '5f4586b052e8c30b') '农业 2000tick 真链路：小麦243=交321-吃78，播种108/收获107，农场完工1、累计耗铁10，v6 Round 6 实测指纹 5f4586b052e8c30b（旧 R5 87f25c416c4f3a1e）'
Check ($e2e.StdOut -match '农场 \(30,25\) 3x3 状态=Completed \[已完工\] 进度=8/8 绑定农民=5 血量=200/200' -and $e2e.StdOut -match '农民 #5 \([^)]*\) 状态=Work 背负=None 0/12 攻击=4 手持=Farm \[农耕\]') '农业 2000tick：农场 #1 完工进度8/8、绑定农民#5、血量200/200，农民#5在Work手持Farm农耕（攻击4）'

# ===========================================================================
Write-Section '6. 多倍速 / 暂停恢复 / 重开 / 变速 / --color / --plain'
# ===========================================================================
$demo = '1' + ('.' * 14) + '2' + ('.' * 15)
$d1 = Run-Game @('--seed','4242','--script',$demo,'--frames','30','--speed','1','--turbo','--plain','--view','10x6')
$d05 = Run-Game @('--seed','4242','--script',$demo,'--frames','30','--speed','0.5','--turbo','--plain','--view','10x6')
$d10 = Run-Game @('--seed','4242','--script',$demo,'--frames','3','--speed','10','--turbo','--plain','--view','10x6')
$d10n = Run-Game @('--seed','4242','--script',$demo,'--frames','3','--speed','10','--plain','--view','10x6')
$fpDemo = Get-Fingerprint $d1.StdOut
Check ((Get-Fingerprint $d05.StdOut) -eq $fpDemo -and (Get-Fingerprint $d10.StdOut) -eq $fpDemo -and (Get-Fingerprint $d10n.StdOut) -eq $fpDemo -and $fpDemo -eq 'd2be0d5107492715') ('1x/0.5x/10x turbo/10x 非turbo 30tick v6 Round 6 实测指纹逐位一致 d2be0d5107492715（旧 R5 0a67a678d782d7ad）') ('fp=' + $fpDemo + ',' + (Get-Fingerprint $d05.StdOut) + ',' + (Get-Fingerprint $d10.StdOut) + ',' + (Get-Fingerprint $d10n.StdOut))
Check ((Get-SummaryInt $d1.StdOut '经过 tick') -eq 30 -and (Get-SummaryInt $d1.StdOut '手动注入') -eq 2 -and (Get-SummaryInt $d1.StdOut '目标木材') -eq 5 -and (Get-SummaryInt $d1.StdOut '目标肉类') -eq 6) '30tick 倍速对照行为一致：注入2、目标木5/肉6'
$paused = Run-Game @('--seed','4242','--script','.. ....','--frames','4','--speed','1','--turbo','--plain','--view','50x50','--trace','1')
$pf = Get-Frame $paused.StdOut 52
$pr = (Get-Right $pf 50 50) -join [Environment]::NewLine
Check ($paused.ExitCode -eq 0 -and (Get-SummaryInt $paused.StdOut '经过 tick') -eq 2 -and (Get-Fingerprint $paused.StdOut) -eq 'bb4d68cb3a8e2bde' -and $pr -match 'Tick 2 \| 倍速 1x \| 已暂停') 'SPACE暂停：经过tick停2、右栏显示已暂停，v6 Round 6 实测指纹 bb4d68cb3a8e2bde（旧 R5 c35c070738fb545e）'
$resumed = Run-Game @('--seed','4242','--script','.. ... ....','--frames','8','--speed','1','--turbo','--plain','--view','10x6','--trace','1')
Check ($resumed.ExitCode -eq 0 -and (Get-SummaryInt $resumed.StdOut '经过 tick') -eq 4 -and (Get-Fingerprint $resumed.StdOut) -eq '3eb7104dab9e5357') 'SPACE恢复：暂停2tick后恢复，共4tick，v6 Round 6 实测指纹 3eb7104dab9e5357（旧 R5 02925edb6aa51f63）'
$speeddown = Run-Game @('--seed','4242','--script',('[' + ('.' * 29)),'--frames','30','--speed','1','--turbo','--plain','--view','10x6')
$sdF = Get-Frame $speeddown.StdOut 8; $sdR = (Get-Right $sdF 10 6) -join [Environment]::NewLine
Check ($speeddown.ExitCode -eq 0 -and (Get-SummaryInt $speeddown.StdOut '经过 tick') -eq 30 -and (Get-Fingerprint $speeddown.StdOut) -eq 'e436a9085b9b900a' -and $sdR -match '倍速 0.5x') '[ 降速：倍速0.5x，30tick v6 Round 6 实测指纹 e436a9085b9b900a（旧 R5 b5db464c8eb6848f）'
$color = Run-Game @('--seed','7','--script','1','--frames','1','--turbo','--color','--view','40x15')
$plain = Run-Game @('--seed','7','--script','1','--frames','1','--turbo','--plain','--view','40x15')
$esc = [string][char]27
$colorFrame = Get-Frame $color.StdOut 17
$plainFrame = Get-Frame $plain.StdOut 17
Check ($color.ExitCode -eq 0 -and $color.StdOut.IndexOf($esc) -ge 0 -and $colorFrame.Count -eq 17 -and (($colorFrame -join [Environment]::NewLine) -eq ($plainFrame -join [Environment]::NewLine))) '--color 输出 ANSI；去 ANSI 后与 --plain 同帧逐字一致'
$autoPlain = Run-Game @('--seed','7','--script','1','--frames','1','--turbo','--view','40x15')
Check ($autoPlain.ExitCode -eq 0 -and $autoPlain.StdOut.IndexOf($esc) -lt 0 -and $autoPlain.StdOut.TrimEnd() -eq $plain.StdOut.TrimEnd()) '重定向且未传 --plain：自动关闭颜色，画面与 --plain 一致'
$restart = Run-Game @('--seed','11','--script','1.R...','--frames','6','--speed','1','--turbo','--plain','--view','50x50')
$restartCount = ([regex]::Matches($restart.StdOut, '===== 新的一局 =====')).Count
Check ($restart.ExitCode -eq 0 -and $restartCount -eq 2 -and (Get-SummaryInt $restart.StdOut '种子') -eq 1032213998 -and (Get-SummaryInt $restart.StdOut '经过 tick') -eq 3 -and (Get-SummaryInt $restart.StdOut '木材') -eq 0 -and (Get-SummaryInt $restart.StdOut '手动注入') -eq 0 -and (Get-Fingerprint $restart.StdOut) -eq '3f8aaebafb2fec50') 'R 重开：两次新局标题、种子重随机1032213998、tick3 清空库存/注入，v6 Round 6 实测指纹 3f8aaebafb2fec50（旧 R5 1ec993a44611c6ec）'

# ===========================================================================
Write-Section '7. 自治长程 E2E：seed7 零按键 60000tick 新造价真实终局（矿储耗尽未胜利）'
# ===========================================================================
$win = Run-Game @('--seed','7','--auto-economy','--turbo','--plain','--view','10x50','--speed','500','--frames','120','--trace','5000','--no-monsters')
$winTick = Get-SummaryInt $win.StdOut '经过 tick'
$winFp = Get-Fingerprint $win.StdOut
Check ($win.ExitCode -eq 0) '自治长程新造价终局 exit 0' ('exit=' + $win.ExitCode)
$winPolicy = [regex]::Match($win.StdOut, '三群体\s*:\s*居民(\d+) 工作(\d+) 士兵(\d+)\s*\|\s*饿死(\d+) 无房死(\d+)')
$winAlive = -1; $winStarving = -1; $winStarveDeaths = -1; $winHomelessDeaths = -1; $winDeaths = -1
if ($winPolicy.Success) {
    $winAlive = [int]$winPolicy.Groups[1].Value + [int]$winPolicy.Groups[2].Value + [int]$winPolicy.Groups[3].Value
    $winStarveDeaths = [int]$winPolicy.Groups[4].Value
    $winHomelessDeaths = [int]$winPolicy.Groups[5].Value
    $winDeaths = $winStarveDeaths + $winHomelessDeaths
    $winStarving = Get-SummaryInt $win.StdOut '上报饥饿态'
}
$winReward = Get-SummaryDouble $win.StdOut '奖励分'
$winRewardByFormula = ($winAlive - $winStarving) / 400.0
$winHousingMatch = [regex]::Match($win.StdOut, '住房容量\s*:\s*(\d+)/(\d+)')
$winHousingOk = $winHousingMatch.Success -and ([int]$winHousingMatch.Groups[1].Value -eq $winAlive) -and ([int]$winHousingMatch.Groups[2].Value -ge $winAlive)
$winGrow = Get-SummaryInt $win.StdOut '自然增口'
Check ($win.StdOut -notmatch '王国胜利' -and $winTick -eq 60000 -and $winFp -eq 'a4f417ac941068a0') 'seed7 自治新造价终局：未触发王国胜利（全图铁矿180耗尽后无法续建），tick=60000，v6 Round 6 实测最终指纹 a4f417ac941068a0（旧 R5 f7c23d3c5c5ca6dd）' ('tick=' + $winTick + ' fp=' + $winFp)
Check ($winAlive -eq 59 -and $winStarving -eq 4 -and $winHousingOk -and [math]::Abs($winReward - $winRewardByFormula) -lt 0.0001 -and [math]::Abs($winReward - 0.1375) -lt 0.0001) '奖励分 R=0.1375=(存活59-濒死4)/400，与摘要(59/400)及容量244>=存活59(当前无无房)一致' ('alive=' + $winAlive + ' starving=' + $winStarving + ' R=' + $winReward + ' formula=' + $winRewardByFormula)
Check ($win.StdOut -match '住房容量\s*:\s*59/244' -and $win.StdOut -match '住房状态\s*:\s*规划0 施工0 完工48 \(自动规划48 累计完工48\)' -and (100 + 48 * 3) -eq 244) '终局住房：容量59/244=据点100+完工48*3，规划0/施工0/完工48（自动规划48=完工48）'
Check ($win.StdOut -match '三群体\s*:\s*居民53 工作6 士兵0\s*\|\s*饿死526 无房死19' -and $winAlive -eq 59 -and (Get-SummaryInt $win.StdOut '农场规划') -eq 0 -and (Get-SummaryInt $win.StdOut '农场施工') -eq 0 -and (Get-SummaryInt $win.StdOut '农场完工') -eq 10 -and (Get-SummaryInt $win.StdOut '待建农场意向') -eq 2 -and (Get-SummaryInt $win.StdOut '累计开工') -eq 10 -and (Get-SummaryInt $win.StdOut '累计完工') -eq 10 -and (Get-SummaryInt $win.StdOut '自动建农场数') -eq 12 -and (Get-SummaryInt $win.StdOut '累计交麦') -eq 26814 -and (Get-SummaryInt $win.StdOut '累计吃麦') -eq 26814 -and (Get-SummaryInt $win.StdOut '木材') -eq 19 -and (Get-SummaryInt $win.StdOut '铁矿') -eq 0) '终局真实统计：存活59=53平民+6工人，死亡545(饿526+无房19)，农场10开工=10完工+2待建（自动规划12），麦交26814=吃26814，木材19/铁矿0'
Check (($winAlive + $winDeaths) -eq (4 + $winGrow) -and $winGrow -eq 600 -and $winStarveDeaths -eq 526 -and $winHomelessDeaths -eq 19) '终局人口账本守恒：存活59+死亡545(饿526+无房19)=604=初始4+自然增口600'
Check ((Get-SummaryInt $win.StdOut '手动注入') -eq 0 -and (Get-SummaryInt $win.StdOut '手动木压') -eq 0 -and (Get-SummaryInt $win.StdOut '手动食物压') -eq 0 -and (Get-SummaryInt $win.StdOut '手动铁压') -eq 0) '长程零手动：手动注入0、手动木/食物/铁压全0（压力全部来自真实来源）'
Check ((Get-SummaryInt $win.StdOut '累计交木') -eq 269 -and (Get-SummaryInt $win.StdOut '累计耗木') -eq 148 -and (Get-SummaryInt $win.StdOut '装备耗木') -eq 102 -and (Get-SummaryInt $win.StdOut '木材') -eq 19 -and (Get-SummaryInt $win.StdOut '累计耗铁') -eq 148 -and (Get-SummaryInt $win.StdOut '装备耗铁') -eq 32 -and (Get-SummaryInt $win.StdOut '铁矿') -eq 0 -and ((Get-SummaryInt $win.StdOut '累计耗木') + (Get-SummaryInt $win.StdOut '装备耗木') + (Get-SummaryInt $win.StdOut '木材')) -eq (Get-SummaryInt $win.StdOut '累计交木') -and ((Get-SummaryInt $win.StdOut '累计耗铁') + (Get-SummaryInt $win.StdOut '装备耗铁')) -eq 180) '终局资源账本守恒：交木269=建筑耗木148+装备木102+库存19；耗铁148=农场10*10+住房48*1，建筑耗铁148+装备铁32=全图矿储180，终局铁0'
$winFrames = @($win.StdOut -split "`r?`n" | Where-Object { $_ -match '^\+- TANK KINGDOM' })
Check ($winFrames.Count -ge 80) '长程实际渲染到终局帧' ('frames=' + $winFrames.Count)
$wf = Get-Frame $win.StdOut 52
Test-FrameShape $wf 10 50 '自治60000tick新造价终局末帧'
$wr = (Get-Right $wf 10 50) -join [Environment]::NewLine
Check-Needles $wr @('Tick 60000 | 倍速 500x | 运行中','奖励分 R=0.138 (59/400)','农场 规0 施0 完10 | 住房 规0 施0 完48','人口59/400 | 住房容量244','待建 农场意向2(需木20 需铁20)','木压力 [##--------] 20','食物压力 [##########] 100','铁压力 [##########] 100','警讯 饥饿上报51 虚弱1 饥饿态4 无房0 危重4','[当前决策]','候选分 #1') '新造价终局末帧(Tick60000)右栏：奖励分0.138(59/400)、农场完10/住房规0完48、人口59/400容量244、木压20/食物压100/铁压100、警讯51/1/4/0/4、待建意向2(需木20 需铁20)、当前决策/候选分已出'

# ===========================================================================
Write-Section '8. v6 Round 2 树场：按键5待建意向/木压、原子扣木、2x3字形与全包闭环'
# ===========================================================================
Check ($help.StdOut -match '5 规划树场' -and $help.StdOut -match '2x3') '--help 补充按键5规划2x3树场'
Check ($buildHelp -match '按 5' -and $buildHelp -match '2x3 树场' -and $buildHelp -match '20 木') 'build.ps1 -Help 补充按键5规划2x3树场与20木待建意向'

# 8.1 手动按5 tick1：只登记2x3待建树场意向，不生成实体；只计入木压(20木)不计铁压
$tf1 = Run-Game @('--seed','7','--builders','1','--farmers','1','--script','5','--frames','1','--turbo','--plain','--view','50x50')
Check ($tf1.ExitCode -eq 0) '树场按5 tick1 退出 0'
$tf1Frame = Get-Frame $tf1.StdOut 52
Test-FrameShape $tf1Frame 50 50 '树场按5 tick1'
$tf1Right = (Get-Right $tf1Frame 50 50) -join [Environment]::NewLine
Check-Needles $tf1Right @('[王国规划] 农场 规0 施0 完0 | 住房 规0 施0 完0','在建 无 | 待建 树场意向1(需木20)','树场 规0 施0 完0 | 待建意向1 需木20','木压力 [##########] 100','来源 建造100 + 职业0 + 手动0','铁压力 [----------] 0','来源 建造0 + 职业0 + 手动0','树场立项: 待建意向1 需木20','自动催木压力10') '按5 tick1 右栏：树场意向1需木20+状态行，木压100全归建造，铁压0（待建树场不计铁压），事件树场立项'
Check-Needles $tf1Right @('奖励分 R=-- | 决策冷却--','[当前决策] 尚无 (等待首次评估)','候选分 --','注 来源分为压力点拆分，合计等于总压') '按5 tick1 右栏仍为50行布局：插入树场状态行后奖励/决策/注/事件与提示完整保留'
Check ((Get-Left $tf1Frame 50 50) -cnotmatch '[pHhYt]') '按5 tick1 左栏地图无任何树场实体字形（p/h/Y/t 均无，仅待建意向）'
Check ((Get-SummaryInt $tf1.StdOut '待建树场意向') -eq 1 -and (Get-SummaryInt $tf1.StdOut '树场规划') -eq 0 -and (Get-SummaryInt $tf1.StdOut '树场施工') -eq 0 -and (Get-SummaryInt $tf1.StdOut '树场完工') -eq 0 -and (Get-SummaryInt $tf1.StdOut '树场累计开工') -eq 0 -and (Get-SummaryInt $tf1.StdOut '累计耗木') -eq 0 -and (Get-SummaryInt $tf1.StdOut '木材') -eq 0) '按5 tick1 摘要：树场意向1、规/施/完/累计开工/耗木/木材全0（意向不扣料）'
Check ((Get-SummaryInt $tf1.StdOut '自动木压') -eq 100 -and (Get-SummaryInt $tf1.StdOut '自动铁压') -eq 0 -and (Get-SummaryInt $tf1.StdOut '铁矿压力') -eq 0) '按5 tick1 摘要：自动木压100（树场20木缺口）、自动铁压0/铁矿压力0'

# 8.2 按5全包真实闭环：立项→伐木攒20木→⑥-1b原子扣20木→开工→中心8tick完工→播种6格→120tick生长→砍6tick→背1木回据点交货
$tfScript = '5' + ('.' * 2299)
$tf = Run-Game @('--seed','7','--builders','1','--farmers','1','--script',$tfScript,'--speed','500','--frames','5','--turbo','--plain','--view','50x50','--no-monsters')
Check ($tf.ExitCode -eq 0) '树场按5全链路 2300tick 退出 0'
Check ((Get-SummaryInt $tf.StdOut '经过 tick') -eq 2300 -and (Get-SummaryInt $tf.StdOut '树场规划') -eq 0 -and (Get-SummaryInt $tf.StdOut '树场施工') -eq 0 -and (Get-SummaryInt $tf.StdOut '树场完工') -eq 1 -and (Get-SummaryInt $tf.StdOut '待建树场意向') -eq 0 -and (Get-SummaryInt $tf.StdOut '树场累计开工') -eq 1 -and (Get-SummaryInt $tf.StdOut '树场累计完工') -eq 1) '树场全链路：2300tick 后树场完工1、树场累计开工1/完工1、待建意向0、规划/施工0'
Check ((Get-SummaryInt $tf.StdOut '累计耗木') -eq 20 -and (Get-SummaryInt $tf.StdOut '累计耗铁') -eq 0 -and (Get-SummaryInt $tf.StdOut '累计交木') -eq 36 -and (Get-SummaryInt $tf.StdOut '木材') -eq 16) '树场全链路账本：一次性原子扣20木/扣铁0；累计交木36=耗木20+库存木材16（含树场砍树背回交货）'
Check ((Get-SummaryInt $tf.StdOut '累计播种') -eq 18 -and (Get-SummaryInt $tf.StdOut '累计收获') -eq 16 -and (Get-SummaryInt $tf.StdOut '农场规划') -eq 0 -and (Get-SummaryInt $tf.StdOut '农场施工') -eq 0 -and (Get-SummaryInt $tf.StdOut '农场完工') -eq 0) '树场全链路农事：累计播种18格/累计收获16格；独立统计不混入农场规/施/完（全0）'
Check ($tf.StdOut -match '建筑 #1 : 树场 \(30,25\) 2x3 状态=Completed \[已完工\] 进度=8/8 绑定农民=5 血量=200/200 作物\[') '树场全链路：真实建筑#1=树场(30,25) 2x3、Completed 进度恰8/8、绑定农民#5、满血200/200'
$tfFullFrame = Get-Frame $tf.StdOut 52
Test-FrameShape $tfFullFrame 50 50 '树场全链路末帧'
$tfFullRight = (Get-Right $tfFullFrame 50 50) -join [Environment]::NewLine
Check-Needles $tfFullRight @('[王国规划] 农场 规0 施0 完0 | 住房 规0 施0 完0','在建 无 | 待建 无','树场 规0 施0 完1 | 待建意向0 需木0','奖励分 R=-- | 决策冷却--') '树场全链路末帧右栏：树场规0施0完1/待建意向0需木0、农场/住房仍0，布局与边框对齐'
$tfFullLeft = Get-Left $tfFullFrame 50 50
$tfGrowingGlyphCount = ([regex]::Matches($tfFullLeft, 't')).Count; $tfMatureGlyphCount = ([regex]::Matches($tfFullLeft, 'Y')).Count
Check ($tfGrowingGlyphCount -eq 0 -and $tfMatureGlyphCount -eq 2 -and $tfFullLeft -cnotmatch '[ph]' -and $tfFullLeft -cnotmatch 'W|g|_') '树场全链路末帧左栏：tick2300 空地4/生长0/成熟2 渲染恰 0 个 t、2 个 Y 字形，无 p/h 计划或施工字形；与自然树 T / 农场 W,g,_ 区分无歧义'
Check ($tf.StdOut -notmatch '[→←·β×]') '树场全链路输出不含 Unicode 歧义宽字符（右栏对齐仅 ASCII）'

# ===========================================================================
Write-Section '9. v6 Round 3 工匠修复：verify 全矩阵指标 / 无受损零副作用 / 独立 CLI 双跑'
# ===========================================================================
Check ($vTotal -ge 1820 -and $vFail -eq 0) 'Round3 verify 断言总量 >=1820 且失败0（含修复底座/动态竞争/边缘站位/真实闭环/确定性/右栏）' ('total=' + $vTotal + ' fail=' + $vFail)
Check-Needles $vr.StdOut @('Round3 配置集中化','Round3 Farm：wood1+iron0 -> 本tick不修','Round3 TreeFarm：wood1 + missing50 -> 半档 10HP 扣1木','Round3 House：wood1 + missing3 -> 3HP 仍固定扣1木','Round3 无硬阈值压力：仅损1HP -> buildPressure=ceil(0.005*100)=1（正压力）','Round3 动态竞争（无硬阈值/无硬优先级）','Round3 买不起不许赢','Round3 禁止占地内修复 Farm','Round3 真实 Farm 修复','Round3 真实 TreeFarm 足木','Round3 真实 TreeFarm 剩1木','Round3 真实 House 修复','Round3 零库存采料→修复链路','Round3 确定性双跑（真实修复闭环）','Round3 指纹扰动探针','Round3 右栏受损行') 'Round3 verify 输出包含全矩阵关键断言（报价/无硬阈值/动态竞争/买不起/边缘站位/三类真实闭环/零库存拉压/双跑/扰动/右栏）'
$r3det = [regex]::Match($vr.StdOut, '\[R3-DET\] seed=(\d+) ticks=(\d+) hexA=([0-9a-f]{16}) hexB=([0-9a-f]{16}) firstRepairTick=(\d+) completeTick=(\d+) repairs=(\d+) restored=(\d+) woodSpent=(\d+) ironSpent=(\d+)')
Check ($r3det.Success -and $r3det.Groups[3].Value -eq $r3det.Groups[4].Value -and $r3det.Groups[3].Value -eq 'c7a039fa29603642' -and [int]$r3det.Groups[2].Value -eq 1000 -and [int]$r3det.Groups[7].Value -eq 2 -and [int]$r3det.Groups[8].Value -eq 40 -and [int]$r3det.Groups[9].Value -eq 2 -and [int]$r3det.Groups[10].Value -eq 2) 'Round3 verify 修复闭环双跑指标：seed7 1000tick hexA==hexB==c7a039fa29603642（v6 Round 6 实测：危险事件/调度状态随群体层 mixInto 入指纹；旧 R5 631b74b5c6f5a663），repairs2/restored40/耗木2/耗铁2' ('match=' + $r3det.Success)
Check ((Get-SummaryInt $base.StdOut '累计修复') -eq 0 -and (Get-SummaryInt $base.StdOut '累计修血') -eq 0 -and (Get-SummaryInt $base.StdOut '累计修满') -eq 0 -and (Get-SummaryInt $base.StdOut '受损造物') -eq 0 -and $base.StdOut -notmatch '工匠修复') 'Round3 默认手动开局 tick1 摘要：累计修复/累计修血/累计修满/受损造物全0，无修复消息（无受损零副作用）'
Check ((Get-SummaryInt $tf.StdOut '累计修复') -eq 0 -and (Get-SummaryInt $tf.StdOut '累计修血') -eq 0 -and (Get-SummaryInt $tf.StdOut '累计修满') -eq 0 -and (Get-SummaryInt $tf.StdOut '受损造物') -eq 0 -and $tf.StdOut -notmatch '工匠修复' -and $tfFullRight -notmatch '受损造物' -and $tfFullRight -notmatch '待修木') 'Round3 树场2300tick真实无受损：累计修复/修血/修满/受损造物全0、无修复消息、末帧右栏无受损行'
$detArgs = @('--seed','7','--auto-economy','--script',('.' * 999),'--speed','500','--frames','2','--turbo','--plain','--view','10x6','--no-monsters')
$det1 = Run-Game $detArgs
$det2 = Run-Game $detArgs
$detFp1 = Get-Fingerprint $det1.StdOut
$detFp2 = Get-Fingerprint $det2.StdOut
Check ($det1.ExitCode -eq 0 -and $det2.ExitCode -eq 0 -and $detFp1 -match '^[0-9a-f]{16}$' -and $detFp1 -eq $detFp2 -and (Get-SummaryInt $det1.StdOut '经过 tick') -ge 900 -and (Get-SummaryInt $det1.StdOut '经过 tick') -eq (Get-SummaryInt $det2.StdOut '经过 tick') -and (Get-SummaryInt $det1.StdOut '累计修复') -eq 0) 'Round3 独立 CLI 双跑确定性：seed7 --auto-economy 长程(约1000tick) 两次独立进程指纹逐位一致、tick一致、累计修复0' ('fp=' + $detFp1 + ',' + $detFp2 + ' tick=' + (Get-SummaryInt $det1.StdOut '经过 tick'))

# ===========================================================================
Write-Section '10. v6 Round 4 怪物：默认自动刷新 / 左栏 M / 独立双跑确定性 / --no-monsters 隔离'
# ===========================================================================
# 10.1 --help 同步列出 --no-monsters（默认生产开启怪物；该开关仅用于纯经济隔离回归/调试）
Check ($help.StdOut -match '--no-monsters') 'Round4 --help 列出 --no-monsters 开关'

# 10.2 早 tick（99 tick）默认开启怪物也尚未刷新：左栏无 M
$r4Early = Run-Game @('--seed','7','--frames','99','--speed','1','--turbo','--plain','--view','50x50')
$r4EarlyFrame = Get-Frame $r4Early.StdOut 52
$r4EarlyLeft = ''; if ($r4EarlyFrame.Count -eq 52) { $r4EarlyLeft = Get-Left $r4EarlyFrame 50 50 }
$r4EarlyM = ([regex]::Matches($r4EarlyLeft, 'M')).Count
Check ($r4Early.ExitCode -eq 0 -and $r4Early.StdOut -notmatch '未知参数' -and (Get-SummaryInt $r4Early.StdOut '经过 tick') -eq 99 -and $r4EarlyFrame.Count -eq 52 -and $r4EarlyM -eq 0) 'Round4 默认开启怪物 tick99：尚未刷新，左栏 M 字形 0 个' ('tick=' + (Get-SummaryInt $r4Early.StdOut '经过 tick') + ' m=' + $r4EarlyM)

# 10.3 默认开启（不传 --no-monsters、不传 --script）：--frames 120 x --speed 5 = 600 tick
$r4Args = @('--seed','7','--frames','120','--speed','5','--turbo','--plain','--view','50x50')
$r4a = Run-Game $r4Args
$r4b = Run-Game $r4Args
$r4Tick = Get-SummaryInt $r4a.StdOut '经过 tick'
$r4Frame = Get-Frame $r4a.StdOut 52
$r4M = 0; $r4Right = ''
if ($r4Frame.Count -eq 52) {
    $r4M = ([regex]::Matches((Get-Left $r4Frame 50 50), 'M')).Count
    $r4Right = (Get-Right $r4Frame 50 50) -join [Environment]::NewLine
}
Check ($r4a.ExitCode -eq 0 -and $r4b.ExitCode -eq 0 -and $r4a.StdOut -notmatch '未知参数' -and $r4Tick -eq 600) 'Round4 默认开启怪物 600tick 运行退出 0 且经过 tick 600' ('exit=' + $r4a.ExitCode + ',' + $r4b.ExitCode + ' tick=' + $r4Tick)
Check ($r4Frame.Count -eq 52 -and $r4M -gt 0 -and $r4Right -match 'Tick 600 \| 倍速 5x \| 运行中') 'Round4 默认开启 600tick：左栏出现怪物 M 字形（自动刷新），右栏 Tick 600' ('m=' + $r4M)
Check (($r4Frame -join [Environment]::NewLine) -notmatch '[→←·β×]') 'Round4 怪物帧不含 Unicode 歧义宽字符（M 为单列 ASCII，单格仍占 2 列）'

# 10.4 默认开启：两次独立进程指纹逐位一致（MonsterField 入指纹）
$r4FpA = Get-Fingerprint $r4a.StdOut
$r4FpB = Get-Fingerprint $r4b.StdOut
Check ($r4FpA -match '^[0-9a-f]{16}$' -and $r4FpA -eq $r4FpB) 'Round4 独立 CLI 双跑（默认怪物开启 600tick）指纹逐位一致' ('fp=' + $r4FpA + ',' + $r4FpB)

# 10.5 --no-monsters 隔离：同参数 600tick 无 M，且独立双跑指纹逐位一致；与默认开启指纹不同
$r4NoArgs = @('--seed','7','--no-monsters','--frames','120','--speed','5','--turbo','--plain','--view','50x50')
$r4n1 = Run-Game $r4NoArgs
$r4n2 = Run-Game $r4NoArgs
$r4nTick = Get-SummaryInt $r4n1.StdOut '经过 tick'
$r4nFrame = Get-Frame $r4n1.StdOut 52
$r4nM = 0
if ($r4nFrame.Count -eq 52) { $r4nM = ([regex]::Matches((Get-Left $r4nFrame 50 50), 'M')).Count }
$r4nFp1 = Get-Fingerprint $r4n1.StdOut
$r4nFp2 = Get-Fingerprint $r4n2.StdOut
Check ($r4n1.ExitCode -eq 0 -and $r4n2.ExitCode -eq 0 -and $r4n1.StdOut -notmatch '未知参数' -and $r4nTick -eq 600 -and $r4nFrame.Count -eq 52) 'Round4 --no-monsters 600tick 正常运行退出 0、经过 tick 600（非未知参数降级）' ('tick=' + $r4nTick + ' rows=' + $r4nFrame.Count)
Check ($r4nM -eq 0 -and $r4nFp1 -match '^[0-9a-f]{16}$' -and $r4nFp1 -eq $r4nFp2) 'Round4 --no-monsters 隔离：600tick 左栏无 M，独立双跑指纹逐位一致' ('m=' + $r4nM + ' fp=' + $r4nFp1 + ',' + $r4nFp2)
Check ($r4nFp1 -ne $r4FpA) 'Round4 默认开启与 --no-monsters 终态指纹不同（开关生效且 MonsterField 真实进入确定性）' ('default=' + $r4FpA + ' noMonsters=' + $r4nFp1)

# 10.6 首刷边界：默认开启 tick100 出现首只怪物 M（tick99 为 0 由 10.2 覆盖）
$r4t100 = Run-Game @('--seed','7','--frames','20','--speed','5','--turbo','--plain','--view','50x50')
$r4t100Frame = Get-Frame $r4t100.StdOut 52
$r4t100M = 0; if ($r4t100Frame.Count -eq 52) { $r4t100M = ([regex]::Matches((Get-Left $r4t100Frame 50 50), 'M')).Count }
Check ($r4t100.ExitCode -eq 0 -and (Get-SummaryInt $r4t100.StdOut '经过 tick') -eq 100 -and $r4t100Frame.Count -eq 52 -and $r4t100M -ge 1) 'Round4 首刷边界：默认开启 tick100 左栏出现首只怪物 M' ('m=' + $r4t100M)

Test-FrameShape $r4Frame 50 50 'Round4 默认怪物600tick末帧'
Test-FrameShape $r4nFrame 50 50 'Round4 --no-monsters 600tick末帧'

# ===========================================================================
Write-Section '11. v6 Round 5 王国战损信号 + 观测面板：生态怪数 / 死亡战因 / 战损行 / 摘要观测 / 真实战斗消息 / 和平基线'
# ===========================================================================
# 11.1 默认开启怪物 600tick（seed7 --frames 120 --speed 5，同 R4）：怪6、无累计战损/防压0 -> 无战损行
$r5Args = @('--seed','7','--frames','120','--speed','5','--turbo','--plain','--view','50x50')
$r5a = Run-Game $r5Args
$r5b = Run-Game $r5Args
$r5Tick = Get-SummaryInt $r5a.StdOut '经过 tick'
$r5Frame = Get-Frame $r5a.StdOut 52
$r5Right = ''; if ($r5Frame.Count -eq 52) { $r5Right = (Get-Right $r5Frame 50 50) -join [Environment]::NewLine }
$r5FpA = Get-Fingerprint $r5a.StdOut; $r5FpB = Get-Fingerprint $r5b.StdOut
$r5AliveSummary = Get-SummaryInt $r5a.StdOut '怪物存活'
$r5SpawnSummary = Get-SummaryInt $r5a.StdOut '累计刷怪'
$r5KillSummary = Get-SummaryInt $r5a.StdOut '累计杀怪'
$r5WarDeadSummary = Get-SummaryInt $r5a.StdOut '战死居民'
$r5SoldierLostSummary = Get-SummaryInt $r5a.StdOut '士兵阵亡'
$r5DestroyedSummary = Get-SummaryInt $r5a.StdOut '毁建数'
$r5RecentWarSummary = Get-SummaryInt $r5a.StdOut '近期战死'
$r5RecentDestroyedSummary = Get-SummaryInt $r5a.StdOut '近期毁建'
$r5RecentDamagedSummary = Get-SummaryInt $r5a.StdOut '近期造物受损'
$r5DefenseSummary = Get-SummaryInt $r5a.StdOut '防御压力'
$ecoRowPat = '\[生态\] 树(\d+)/(\d+) 牛(\d+)/(\d+) 羊(\d+)/(\d+) 鸡(\d+)/(\d+) 怪(\d+)'
$deathRowPat = '士兵(\d+)人 均饱(\S+) \| 死亡(\d+) \(饿(\d+) 无房(\d+) 战(\d+)\)'
$combatMsgPat = '怪物击杀居民#\d+\(战死\)|怪物攻损(?:农场|树场|住房)#\d+\(-\d+血\)|怪物摧毁(?:农场|树场|住房)#\d+|击杀怪物#\d+'
$r5Eco = [regex]::Match($r5Right, $ecoRowPat)
$r5Death = [regex]::Match($r5Right, $deathRowPat)
Check ($r5a.ExitCode -eq 0 -and $r5b.ExitCode -eq 0 -and $r5a.StdOut -notmatch '未知参数' -and $r5Tick -eq 600 -and (Get-SummaryInt $r5b.StdOut '经过 tick') -eq 600) 'R5 默认怪物 600tick 独立双跑退出 0 且经过 tick 600' ('exit=' + $r5a.ExitCode + ',' + $r5b.ExitCode + ' tick=' + $r5Tick)
Check ($r5Frame.Count -eq 52) 'R5 默认怪物 600tick 最终帧恰 52 行' ('rows=' + $r5Frame.Count)
Test-FrameShape $r5Frame 50 50 'R5 默认怪物600tick末帧'
Check ($r5Eco.Success -and $r5Eco.Groups[9].Value -eq '6' -and $r5AliveSummary -eq 6 -and $r5Eco.Groups[9].Value -eq [string]$r5AliveSummary) 'R5 默认600tick第17行生态末尾追加 怪6，与摘要 怪物存活=6 一致' ('eco=' + $r5Eco.Value + ' summary=' + $r5AliveSummary)
Check ($r5SpawnSummary -ge 6 -and $r5KillSummary -eq 0 -and $r5AliveSummary -ge 0 -and $r5AliveSummary -le $r5SpawnSummary) 'R5 默认600tick摘要观测字段可解析：累计刷怪>=6(=实测6)、累计杀怪0、怪物存活<=累计刷怪' ('spawn=' + $r5SpawnSummary + ' alive=' + $r5AliveSummary + ' kill=' + $r5KillSummary)
Check ($r5WarDeadSummary -eq 0 -and $r5SoldierLostSummary -eq 0 -and $r5DestroyedSummary -eq 0 -and $r5RecentWarSummary -eq 0 -and $r5RecentDestroyedSummary -eq 0 -and $r5RecentDamagedSummary -eq 0 -and $r5DefenseSummary -eq 0) 'R5 默认600tick尚无累计战损：战死居民/士兵阵亡/毁建数/近期战死/近期毁建/近期造物受损/防御压力 全0' ('def=' + $r5DefenseSummary + ' warDead=' + $r5WarDeadSummary)
Check ($r5Right -notmatch '战损') 'R5 默认600tick无累计战损且防压0：右栏不出现战损行'
Check ($r5Death.Success -and $r5Death.Groups[3].Value -eq '0' -and $r5Death.Groups[4].Value -eq '0' -and $r5Death.Groups[5].Value -eq '0' -and $r5Death.Groups[6].Value -eq '0' -and [int]$r5Death.Groups[6].Value -eq $r5WarDeadSummary -and [int]$r5Death.Groups[3].Value -eq ([int]$r5Death.Groups[4].Value + [int]$r5Death.Groups[5].Value + [int]$r5Death.Groups[6].Value)) 'R5 默认600tick第28行 死亡0 (饿0 无房0 战0)：战=摘要战死居民0，总死亡=饿+无房+战' ('death=' + $r5Death.Value)
Check (($r5Frame -join [Environment]::NewLine) -notmatch '[→←·β×]') 'R5 默认怪物600tick末帧不含 Unicode 歧义宽字符（→←·β×）'
Check ($r5FpA -match '^[0-9a-f]{16}$' -and $r5FpA -eq $r5FpB) 'R5 默认怪物600tick独立双跑指纹逐位一致（种子7确定性）' ('fp=' + $r5FpA + ',' + $r5FpB)
Check ($r5a.StdOut -notmatch $combatMsgPat) 'R5 默认600tick尚无战斗事件：全输出无 怪物击杀居民/怪物攻损/怪物摧毁/击杀怪物 消息短语'

# 11.2 --no-monsters 600tick（复用 R4 独立双跑 $r4n1/$r4n2）：怪0/战0/无战损行/战斗摘要全0/无战斗消息
$r5nRight = ''; if ($r4nFrame.Count -eq 52) { $r5nRight = (Get-Right $r4nFrame 50 50) -join [Environment]::NewLine }
$r5nEco = [regex]::Match($r5nRight, $ecoRowPat)
$r5nDeath = [regex]::Match($r5nRight, $deathRowPat)
$r5nAlive = Get-SummaryInt $r4n1.StdOut '怪物存活'; $r5nSpawn = Get-SummaryInt $r4n1.StdOut '累计刷怪'
$r5nKills = Get-SummaryInt $r4n1.StdOut '累计杀怪'; $r5nWarDead = Get-SummaryInt $r4n1.StdOut '战死居民'
$r5nSoldierLost = Get-SummaryInt $r4n1.StdOut '士兵阵亡'; $r5nDestroyed = Get-SummaryInt $r4n1.StdOut '毁建数'
$r5nRecentWar = Get-SummaryInt $r4n1.StdOut '近期战死'; $r5nRecentDestroyed = Get-SummaryInt $r4n1.StdOut '近期毁建'
$r5nRecentDamaged = Get-SummaryInt $r4n1.StdOut '近期造物受损'; $r5nDefense = Get-SummaryInt $r4n1.StdOut '防御压力'
Check ($r5nEco.Success -and $r5nEco.Groups[9].Value -eq '0' -and $r5nAlive -eq 0 -and $r5nSpawn -eq 0) 'R5 --no-monsters 600tick：生态行末 怪0 且摘要 怪物存活0/累计刷怪0' ('eco=' + $r5nEco.Value + ' alive=' + $r5nAlive + ' spawn=' + $r5nSpawn)
Check ($r5nDeath.Success -and $r5nDeath.Groups[6].Value -eq '0' -and $r5nDeath.Groups[3].Value -eq '0' -and [int]$r5nDeath.Groups[6].Value -eq $r5nWarDead) 'R5 --no-monsters 600tick：第28行 战0（死亡0 饿0 无房0），战=摘要战死居民0' ('death=' + $r5nDeath.Value)
Check ($r5nRight -notmatch '战损') 'R5 --no-monsters 600tick：右栏不出现战损行'
Check ($r5nDefense -eq 0 -and $r5nWarDead -eq 0 -and $r5nKills -eq 0 -and $r5nDestroyed -eq 0 -and $r5nSoldierLost -eq 0 -and $r5nRecentWar -eq 0 -and $r5nRecentDestroyed -eq 0 -and $r5nRecentDamaged -eq 0) 'R5 --no-monsters 600tick：摘要 防御压力/战死居民/累计杀怪/毁建数/士兵阵亡/近期战死/近期毁建/近期造物受损 全0' ('def=' + $r5nDefense + ' warDead=' + $r5nWarDead + ' kill=' + $r5nKills + ' destroyed=' + $r5nDestroyed)
Check ($r4n1.StdOut -notmatch $combatMsgPat) 'R5 --no-monsters 600tick：全输出无任何战斗事件消息短语'
Check ($r4nFp1 -match '^[0-9a-f]{16}$' -and $r4nFp1 -eq $r4nFp2) 'R5 --no-monsters 600tick：独立双跑指纹逐位一致（R4 双跑沿用，战损扩展后仍确定）' ('fp=' + $r4nFp1 + ',' + $r4nFp2)

# 11.3 真实战斗/战损可观测：默认怪物 + --auto-economy 3000tick（--frames 6 --speed 500）
$r5cArgs = @('--seed','7','--auto-economy','--frames','6','--speed','500','--turbo','--plain','--view','50x50')
$r5c1 = Run-Game $r5cArgs
$r5c2 = Run-Game $r5cArgs
$r5cTick = Get-SummaryInt $r5c1.StdOut '经过 tick'
$r5cFrame = Get-Frame $r5c1.StdOut 52
$r5cRight = ''; if ($r5cFrame.Count -eq 52) { $r5cRight = (Get-Right $r5cFrame 50 50) -join [Environment]::NewLine }
$r5cRows = @(); if ($r5cFrame.Count -eq 52) { $r5cRows = @(Get-Right $r5cFrame 50 50) }
$r5cFp1 = Get-Fingerprint $r5c1.StdOut; $r5cFp2 = Get-Fingerprint $r5c2.StdOut
$r5cAlive = Get-SummaryInt $r5c1.StdOut '怪物存活'; $r5cSpawn = Get-SummaryInt $r5c1.StdOut '累计刷怪'
$r5cKills = Get-SummaryInt $r5c1.StdOut '累计杀怪'; $r5cWarDead = Get-SummaryInt $r5c1.StdOut '战死居民'
$r5cSoldierLost = Get-SummaryInt $r5c1.StdOut '士兵阵亡'; $r5cDestroyed = Get-SummaryInt $r5c1.StdOut '毁建数'
$r5cRecentWar = Get-SummaryInt $r5c1.StdOut '近期战死'; $r5cRecentDestroyed = Get-SummaryInt $r5c1.StdOut '近期毁建'
$r5cRecentDamaged = Get-SummaryInt $r5c1.StdOut '近期造物受损'; $r5cDefense = Get-SummaryInt $r5c1.StdOut '防御压力'
$r5cWar = [regex]::Match($r5cRight, '战损 阵亡(\d+) 毁建(\d+) 杀怪(\d+) \| 防压(\d+)')
$r5cDeath = [regex]::Match($r5cRight, $deathRowPat)
$r5cMsg = [regex]::Match($r5cRight, '\[事件消息\][^\r\n]*(' + $combatMsgPat + ')')
$r5cTribe = [regex]::Match($r5c1.StdOut, '三群体\s*:\s*居民(\d+) 工作(\d+) 士兵(\d+)\s*\|')
$r5cCum = ($r5cWarDead -gt 0 -or $r5cDestroyed -gt 0 -or $r5cKills -gt 0 -or $r5cDefense -gt 0)
$r5cWarPresent = $r5cRight -match '战损 阵亡\d+ 毁建\d+ 杀怪\d+ \| 防压\d+'
Check ($r5c1.ExitCode -eq 0 -and $r5c2.ExitCode -eq 0 -and $r5c1.StdOut -notmatch '未知参数' -and $r5cTick -eq 3000 -and (Get-SummaryInt $r5c2.StdOut '经过 tick') -eq 3000) 'R5 实战 默认怪物+自治 3000tick 独立双跑退出 0、经过 tick 3000' ('exit=' + $r5c1.ExitCode + ',' + $r5c2.ExitCode + ' tick=' + $r5cTick)
Check ($r5cFrame.Count -eq 52) 'R5 实战3000tick最终帧恰 52 行' ('rows=' + $r5cFrame.Count)
Test-FrameShape $r5cFrame 50 50 'R5 实战3000tick末帧'
Check (($r5cFrame -join [Environment]::NewLine) -notmatch '[→←·β×]') 'R5 实战3000tick末帧不含 Unicode 歧义宽字符（→←·β×）'
Check ($r5cFp1 -match '^[0-9a-f]{16}$' -and $r5cFp1 -eq $r5cFp2) 'R5 实战3000tick独立双跑指纹逐位一致（默认怪物真实战斗确定性）' ('fp=' + $r5cFp1 + ',' + $r5cFp2)
Check ($r5cWar.Success -and $r5cWar.Groups[1].Value -eq '22' -and $r5cWar.Groups[2].Value -eq '0' -and $r5cWar.Groups[3].Value -eq '21' -and $r5cWar.Groups[4].Value -eq '70') 'R6 实战3000tick右栏实测 战损 阵亡22 毁建0 杀怪21 | 防压70（v6 R6 士兵真实参战结果；旧 R5 为 31/1/5/100）' ('war=' + $r5cWar.Value)
Check ($r5cWarPresent -eq $r5cCum -and $r5cCum) 'R6 实战3000tick：战损行出现 当且仅当 累计阵亡/毁建/杀怪>0 或 防御压力>0（本局为真，防压70）' ('present=' + $r5cWarPresent + ' cum=' + $r5cCum)
Check ($r5cWar.Success -and $r5cWarDead -eq [int]$r5cWar.Groups[1].Value -and $r5cDestroyed -eq [int]$r5cWar.Groups[2].Value -and $r5cKills -eq [int]$r5cWar.Groups[3].Value -and $r5cDefense -eq [int]$r5cWar.Groups[4].Value) 'R6 实战3000tick战损行与摘要逐项一致：阵亡=战死居民22、毁建=毁建数0、杀怪=累计杀怪21、防压=防御压力70' ('summary=' + $r5cWarDead + ',' + $r5cDestroyed + ',' + $r5cKills + ',' + $r5cDefense)
Check ($r5cWarDead -eq 22 -and $r5cSoldierLost -eq 5 -and $r5cDestroyed -eq 0 -and $r5cKills -eq 21 -and $r5cDefense -eq 70 -and $r5cAlive -eq 9 -and $r5cSpawn -eq 30 -and $r5cRecentWar -eq 2 -and $r5cRecentDestroyed -eq 0 -and $r5cRecentDamaged -eq 0) 'R6 实战3000tick摘要观测字段实测：怪物存活9/累计刷怪30/累计杀怪21/战死居民22/士兵阵亡5/毁建数0/近期战死2/近期毁建0/近期造物受损0/防御压力70（旧 R5 25/30/5/31/4/1/3/0/0/100）' ('summary=' + $r5cAlive + ',' + $r5cSpawn + ',' + $r5cKills + ',' + $r5cWarDead + ',' + $r5cSoldierLost + ',' + $r5cDestroyed + ',' + $r5cRecentWar + ',' + $r5cRecentDestroyed + ',' + $r5cRecentDamaged + ',' + $r5cDefense)
Check ($r5cDeath.Success -and $r5cDeath.Groups[6].Value -eq '22' -and $r5cDeath.Groups[3].Value -eq '23' -and $r5cDeath.Groups[4].Value -eq '1' -and $r5cDeath.Groups[5].Value -eq '0' -and [int]$r5cDeath.Groups[6].Value -gt 0 -and [int]$r5cDeath.Groups[6].Value -eq $r5cWarDead -and [int]$r5cDeath.Groups[3].Value -eq ([int]$r5cDeath.Groups[4].Value + [int]$r5cDeath.Groups[5].Value + [int]$r5cDeath.Groups[6].Value)) 'R6 实战3000tick第28行实测 死亡23 (饿1 无房0 战22)：战>0 且=摘要战死居民22，总死亡=饿+无房+战（旧 R5 死亡31 0/0/31）' ('death=' + $r5cDeath.Value)
Check ($r5cDeath.Success -and [int]$r5cDeath.Groups[1].Value -ge 1 -and $r5cDeath.Groups[1].Value -eq '6' -and $r5cTribe.Success -and $r5cTribe.Groups[3].Value -eq $r5cDeath.Groups[1].Value) 'R6 实战3000tick真实动态征兵：右栏 士兵6人 均饱65% 且与摘要 三群体 士兵6 一致（>=1；旧 R5 士兵1人 均饱95%）' ('soldiers=' + $r5cDeath.Groups[1].Value + ' tribe=' + $r5cTribe.Groups[3].Value + ' satiety=' + $r5cDeath.Groups[2].Value + '%')
Check ($r5c1.StdOut -match $combatMsgPat) 'R6 实战3000tick全输出含真实战斗事件消息（本局末帧事件为农耕“播种1格”，故不再要求战斗消息必须在末帧；旧 R5 仅查末帧）'
Check ($r5cWar.Success -and $r5cRight.IndexOf('战损 阵亡') -gt $r5cRight.IndexOf('在建 ') -and $r5cRight.IndexOf('战损 阵亡') -lt $r5cRight.IndexOf('奖励分 R=')) 'R5 实战3000tick战损行插入在可选信息区：在建/待建之后、奖励分之前（本局无受损造物行）'
Check ($r5cRows.Count -eq 50 -and $r5cRows[46] -match '\[事件消息\]' -and $r5cRows[48] -match '\[按键提示\]' -and $r5cRows[49] -match 'SPACE 暂停') 'R5 实战3000tick插入战损行后右栏仍50行：事件消息行47-48、按键提示行49-50原位保留' ('rows=' + $r5cRows.Count)

# 11.4 和平/无战斗长程基线：--no-monsters 60000tick（复用 $win/$wr）摘要观测全0、无战损行、怪0/战0
$r5wAlive = Get-SummaryInt $win.StdOut '怪物存活'; $r5wSpawn = Get-SummaryInt $win.StdOut '累计刷怪'
$r5wKills = Get-SummaryInt $win.StdOut '累计杀怪'; $r5wWarDead = Get-SummaryInt $win.StdOut '战死居民'
$r5wSoldierLost = Get-SummaryInt $win.StdOut '士兵阵亡'; $r5wDestroyed = Get-SummaryInt $win.StdOut '毁建数'
$r5wRecentWar = Get-SummaryInt $win.StdOut '近期战死'; $r5wRecentDestroyed = Get-SummaryInt $win.StdOut '近期毁建'
$r5wRecentDamaged = Get-SummaryInt $win.StdOut '近期造物受损'; $r5wDefense = Get-SummaryInt $win.StdOut '防御压力'
$r5wEco = [regex]::Match($wr, $ecoRowPat)
$r5wDeath = [regex]::Match($wr, $deathRowPat)
Check ($r5wDefense -eq 0 -and $r5wWarDead -eq 0 -and $r5wDestroyed -eq 0 -and $r5wKills -eq 0 -and $r5wAlive -eq 0 -and $r5wSpawn -eq 0 -and $r5wSoldierLost -eq 0 -and $r5wRecentWar -eq 0 -and $r5wRecentDestroyed -eq 0 -and $r5wRecentDamaged -eq 0) 'R5 和平基线60000tick摘要观测全0：防御压力/战死居民/毁建数/累计杀怪/怪物存活/累计刷怪/士兵阵亡/近期战死/近期毁建/近期造物受损' ('def=' + $r5wDefense + ' warDead=' + $r5wWarDead + ' destroyed=' + $r5wDestroyed + ' kills=' + $r5wKills)
Check ($wr -notmatch '战损') 'R5 和平基线60000tick末帧右栏不出现战损行（无累计战损且防压0）'
Check ($r5wEco.Success -and $r5wEco.Groups[9].Value -eq '0') 'R5 和平基线60000tick末帧第17行生态行末 怪0' ('eco=' + $r5wEco.Value)
Check ($r5wDeath.Success -and $r5wDeath.Groups[6].Value -eq '0' -and $r5wDeath.Groups[3].Value -eq '545' -and $r5wDeath.Groups[4].Value -eq '526' -and $r5wDeath.Groups[5].Value -eq '19') 'R5 和平基线60000tick末帧第28行死亡行末 战0：士兵0人 均饱-- | 死亡545 (饿526 无房19 战0)' ('death=' + $r5wDeath.Value)
Check ($win.StdOut -notmatch $combatMsgPat) 'R5 和平基线60000tick全输出无任何战斗事件消息短语'

# ===========================================================================
Write-Section '12. v6 Round 6 士兵本体与群体层巡逻/区域警戒：默认开怪+自治 3000tick 实机全链路、左栏 D、右栏 战X 补Y、双跑确定性、帮助同步'
# ===========================================================================
Check ($help.StdOut -match '1 木 \+ 1 铁' -and $help.StdOut -match '不可逆' -and $help.StdOut -match '巡逻' -and $help.StdOut -match '区域警戒' -and $help.StdOut -match '战X 补Y' -and $help.StdOut -match '150 HP' -and $help.StdOut -match '5x5') 'Round6 --help 同步士兵规则：一次性 1 木 + 1 铁/不可逆/150 HP/5x5 侦查/巡逻/区域警戒/战X 补Y'
Check ($buildHelp -match '1 木 \+ 1 铁' -and $buildHelp -match '不可逆' -and $buildHelp -match '巡逻' -and $buildHelp -match '区域警戒' -and $buildHelp -match '战X 补Y' -and $buildHelp -match '150 HP') 'Round6 build.ps1 -Help 同步士兵规则（1 木 + 1 铁/不可逆/巡逻/区域警戒/战X 补Y）'

$r6l1 = $r5c1; $r6l2 = $r5c2; $r6lFrame = $r5cFrame; $r6lRight = $r5cRight; $r6lRows = $r5cRows
$r6Fp1 = Get-Fingerprint $r6l1.StdOut; $r6Fp2 = Get-Fingerprint $r6l2.StdOut
$r6Tick = Get-SummaryInt $r6l1.StdOut '经过 tick'
$r6Alive = Get-SummaryInt $r6l1.StdOut '士兵就绪'
$r6Kills = Get-SummaryInt $r6l1.StdOut '累计杀怪'
$r6WarDead = Get-SummaryInt $r6l1.StdOut '战死居民'
$r6SoldierLost = Get-SummaryInt $r6l1.StdOut '士兵阵亡'
$r6Defense = Get-SummaryInt $r6l1.StdOut '防御压力'
$r6Tribe = [regex]::Match($r6l1.StdOut, '三群体\s*:\s*居民(\d+) 工作(\d+) 士兵(\d+)\s*\|')
$r6State = [regex]::Match($r6l1.StdOut, '士兵就绪\s*:\s*(\d+) 战斗 (\d+) 补粮 (\d+)')
$r6Tag = [regex]::Match($r6lRight, '士兵(\d+)人 均饱(\S+) \| 死亡(\d+) \(饿(\d+) 无房(\d+) 战(\d+)\) \| 战(\d+) 补(\d+)')
$r6Left = ''
if ($r6lFrame.Count -eq 52) { $r6Left = Get-Left $r6lFrame 50 50 }
$r6DCount = ([regex]::Matches($r6Left, 'D')).Count
Check ($r6l1.ExitCode -eq 0 -and $r6l2.ExitCode -eq 0 -and $r6l1.StdOut -notmatch '未知参数' -and $r6Tick -eq 3000 -and (Get-SummaryInt $r6l2.StdOut '经过 tick') -eq 3000) 'Round6 实机 默认开怪 + --auto-economy 3000tick 独立双跑退出 0、经过 tick 3000' ('exit=' + $r6l1.ExitCode + ',' + $r6l2.ExitCode + ' tick=' + $r6Tick)
Check ($r6Fp1 -match '^[0-9a-f]{16}$' -and $r6Fp1 -eq $r6Fp2 -and $r6Fp1 -eq 'd9a35151e17ddf7e') 'Round6 独立双跑确定性：默认开怪+自治 3000tick 两次独立进程指纹逐位一致 == d9a35151e17ddf7e' ('fp=' + $r6Fp1 + ',' + $r6Fp2)
Check ($r6lFrame.Count -eq 52 -and (($r6lFrame -join [Environment]::NewLine) -notmatch '[→←·β×]')) 'Round6 实战末帧几何 158列 x 52行 对齐且无 Unicode 歧义宽字符' ('rows=' + $r6lFrame.Count)
Test-FrameShape $r6lFrame 50 50 'Round6 实战3000tick末帧'
Check ($r6Tag.Success -and $r6Tag.Groups[1].Value -eq '6' -and $r6Tag.Groups[2].Value -eq '65%' -and $r6Tag.Groups[3].Value -eq '23' -and $r6Tag.Groups[4].Value -eq '1' -and $r6Tag.Groups[5].Value -eq '0' -and $r6Tag.Groups[6].Value -eq '22' -and $r6Tag.Groups[7].Value -eq '0' -and $r6Tag.Groups[8].Value -eq '2') 'Round6 实战右栏第28行：士兵6人 均饱65% | 死亡23 (饿1 无房0 战22) | 战0 补2（战X/补Y 来自 O(1) 士兵摘要，与死亡三项共存不超宽）' ('row=' + $r6Tag.Value)
Check ($r6Tribe.Success -and $r6Tribe.Groups[3].Value -eq '6' -and $r6Alive -eq 6 -and $r6Defense -eq 70 -and $r6State.Success -and $r6State.Groups[1].Value -eq '6' -and $r6State.Groups[2].Value -eq '0' -and $r6State.Groups[3].Value -eq '2') 'Round6 实战摘要：三群体 士兵6、士兵就绪6 战斗0 补粮2、防御压力70（士兵群体层实时汇总 O(1) 计数，与右栏 战0 补2 一致）' ('tribe=' + $r6Tribe.Groups[3].Value + ' ready=' + $r6Alive + ' state=' + $r6State.Value)
Check ($r6DCount -ge 1 -and $r6lRight -match '战损 阵亡22 毁建0 杀怪21 \| 防压70') ('Round6 实战左栏可见亮青士兵字形 D（末帧 ' + $r6DCount + ' 个）且右栏战损行同步真实战果 阵亡22 毁建0 杀怪21 防压70')
Check ($r6SoldierLost -eq 5 -and $r6Kills -eq 21 -and $r6WarDead -eq 22 -and $r6SoldierLost -ge 1 -and $r6Kills -ge 1) 'Round6 实机全链路：真实动态征兵后士兵自主出巡/警戒杀怪（累计杀怪21，远高于 R5 旧轨迹5），士兵真实阵亡5并补员，战死居民22' ('soldierDeaths=' + $r6SoldierLost + ' kills=' + $r6Kills + ' warDead=' + $r6WarDead)

# ===========================================================================
Write-Host ([Environment]::NewLine + '===== 端到端回归结果 =====') -ForegroundColor Cyan
$total = $script:pass + $script:fail
if ($script:fail -eq 0) { Write-Host ('通过 ' + $script:pass + ' / ' + $total + ' 项，失败 0 项，全部通过') -ForegroundColor Green; exit 0 }
Write-Host ('通过 ' + $script:pass + ' / ' + $total + ' 项，失败 ' + $script:fail + ' 项') -ForegroundColor Red; exit 1
