<#
    smoke_test.ps1 —— 无人值守回归测试

    用法：
        .\build.ps1
        cmake --build build --target verify
        .\tools\smoke_test.ps1

    分两层：
      * 「模块层」由 build/bin/verify.exe 负责（100 项断言）
      * 「端到端层」由本脚本负责（整局跑通、确定性、版面、行为、边界）
    两层加起来才算「这个项目现在是好的」。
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

$fail = 0
function Check([string]$name, [bool]$ok, [string]$detail = "") {
    if ($ok) { Write-Host ("  [PASS] " + $name) -ForegroundColor Green }
    else     { Write-Host ("  [FAIL] " + $name + "  " + $detail) -ForegroundColor Red; $script:fail++ }
}

# 一段文本在终端里占几列。
# ⚠ 必须和 C++ 侧的 tk::terminal::displayWidth() 用同一套规则：
#   CJK / 全角算 2 列，其余（含 Unicode 歧义宽度的字符）算 1 列。
#   用 .Length 或字节数量宽度都会得出错误结论 —— 这个项目已经踩过一次。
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

function Run-Game([string[]]$gameArgs) {
    $out = Join-Path $tmp "out.txt"
    & $Exe @gameArgs 2>&1 | Out-File -Encoding utf8 $out
    return (Get-Content $out)
}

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
# 脚本：按 1 催木材，跑一段，再按 2 停工，跑一段
$demoScript = ("1" + "." * 60 + "2" + "." * 40 + "q")
$demoArgs = @("--seed", "4242", "--script", $demoScript, "--frames", "110", "--turbo", "--plain")
$fp1 = Get-Fingerprint $demoArgs
$fp2 = Get-Fingerprint $demoArgs
$fp3 = Get-Fingerprint $demoArgs
Write-Host "        指纹 = $fp1"
Check "连跑三次指纹一致" ($fp1 -eq $fp2 -and $fp2 -eq $fp3) "$fp1 / $fp2 / $fp3"

# 关掉 turbo（真实 sleep）也要一样 —— 证明逻辑与现实时间解耦
$fpSlow = Get-Fingerprint @("--seed", "4242", "--script", $demoScript, "--frames", "110", "--plain")
Check "turbo 与非 turbo 指纹一致（逻辑与帧率解耦）" ($fp1 -eq $fpSlow) "$fp1 vs $fpSlow"

# ★ 倍速不影响结果 —— 这条是新架构下最值得盯的性质，而且它踩过一次。
#
#   脚本模式的输入是 **tick 级** 的（一个 tick 消费一个字符），
#   所以"同样的 tick 数"要用不同的帧数来表达：
#       1x  : 110 帧 × 1 tick  = 110 tick
#       10x :  11 帧 × 10 tick = 110 tick
#   两者消费的脚本字符数也一样（都是 110 个），所以输入时间线完全相同。
$fpFast = Get-Fingerprint @("--seed", "4242", "--script", $demoScript, "--frames", "11", "--speed", "10", "--turbo", "--plain")
Check "倍速 1x 与 10x 指纹一致（倍速不改变世界）" ($fp1 -eq $fpFast) "$fp1 vs $fpFast"

$fpOther = Get-Fingerprint @("--seed", "999", "--script", $demoScript, "--frames", "110", "--turbo", "--plain")
Check "换种子 ⇒ 换指纹" ($fp1 -ne $fpOther) "$fp1 vs $fpOther"

$fpShort = Get-Fingerprint @("--seed", "4242", "--script", "1", "--frames", "20", "--turbo", "--plain")
Check "换输入 ⇒ 换指纹" ($fp1 -ne $fpShort)

Check "指纹格式为 16 位十六进制" ($fp1 -match '^[0-9a-f]{16}$') $fp1

Write-Host "`n=== 3. 版面：按**显示宽度**必须严格等宽 ===" -ForegroundColor Cyan
$lines = Run-Game @("--seed", "42", "--trees", "8", "--script", ("1" + "." * 40), "--frames", "45", "--turbo", "--plain")
$borders = $lines | Select-String -Pattern '^\+- TANK KINGDOM'
Check "渲染出了画面" ($borders.Count -ge 1)
if ($borders.Count -ge 1) {
    $start = ($borders | Select-Object -First 1).LineNumber - 1
    $frame = $lines[$start..($start + 26)]
    Check "帧高 = 视口 15 + 12" ($frame.Count -eq 27) "实际 $($frame.Count)"

    # ⚠ 用显示宽度量，不是 .Length。
    #   .Length 量的是字符数，中文算 1 —— 那样量的话，
    #   "按字节补空格"这类错位会被漏掉（本项目真的漏过一次）。
    $widths = $frame[0..24] | ForEach-Object { Get-DisplayWidth $_ } | Select-Object -Unique
    Check "方框 25 行显示宽度相等（实际 $($widths -join ',')）" ($widths.Count -eq 1)
    Check "面板里有三层" ((($frame -join "") -match '王国') -and (($frame -join "") -match '群体') -and (($frame -join "") -match '个体决策'))
}

Write-Host "`n=== 4. 行为：注入需求 → 王国自己派人去干活 ===" -ForegroundColor Cyan
$lines = Run-Game @("--seed", "7", "--trees", "6", "--walls", "0",
                    "--script", ("1" + "." * 400 + "q"), "--frames", "410", "--turbo", "--plain")
$t = $lines -join "`n"
$wood = [int](($t | Select-String -Pattern '木材\s*:\s*(\d+)').Matches[0].Groups[1].Value)
$trees = [int](($t | Select-String -Pattern '剩余树\s*:\s*(\d+)').Matches[0].Groups[1].Value)
Check "注入伐木后确实产出了木材（木材 $wood）" ($wood -gt 0)
Check "树被砍掉了（剩 $trees / 6）" ($trees -lt 6)
Check "木材数 + 剩余树数 == 最初的 6" (($wood + $trees) -eq 6) "实际 $wood + $trees"

# 不注入：它不该自己跑去砍树
$lines = Run-Game @("--seed", "7", "--trees", "6", "--walls", "0",
                    "--script", ("." * 300 + "q"), "--frames", "310", "--turbo", "--plain")
$t2 = $lines -join "`n"
$wood2 = [int](($t2 | Select-String -Pattern '木材\s*:\s*(\d+)').Matches[0].Groups[1].Value)
Check "不注入需求 → 一棵树都不砍（这就是 β 独占时的行为）" ($wood2 -eq 0) "木材 = $wood2"

Write-Host "`n=== 5. 三层都在画面里留下痕迹 ===" -ForegroundColor Cyan
$lines = Run-Game @("--seed", "5", "--trees", "4", "--walls", "0",
                    "--script", ("1" + "." * 30), "--frames", "35", "--turbo", "--plain")
$start = ($lines | Select-String -Pattern '^\+- TANK KINGDOM' | Select-Object -Last 1).LineNumber - 1
$frame = $lines[$start..($start + 26)]
$panel = $frame[19..23] -join "`n"
Write-Host $panel
Check "第一层：王国发出了木头压力" ($panel -match '木头压力\s*=\s*100')
Check "第二层：群体翻译成了伐木命令" ($panel -match 'Harvest')
Check "第三层：个体给出了分数与理由" (($panel -match '个体决策') -and ($panel -match '0\.\d{3}'))
Check "面板有四项分解（自身/群体/环境/代价）" `
      (($panel -match '自身') -and ($panel -match '群体') -and ($panel -match '环境') -and ($panel -match '代价'))
Check "有候选排行" ($panel -match '#1')

Write-Host "`n=== 6. 重开会换种子 ===" -ForegroundColor Cyan
$lines = Run-Game @("--seed", "11", "--script", "r....q", "--frames", "12", "--turbo", "--plain")
$newGames = ($lines | Select-String -Pattern "新的一局").Count
Check "重开触发了新一局的标记" ($newGames -ge 2)
$seedLine = $lines | Select-String -Pattern "种子\s*:" | Select-Object -Last 1
Check "重开后种子变了（$($seedLine.Line.Trim())）" ($seedLine.Line -notmatch ": 11$")

Write-Host "`n=== 7. 参数边界 ===" -ForegroundColor Cyan
$t = (Run-Game @("--seed", "1", "--width", "5", "--height", "5", "--trees", "0",
                 "--script", "q", "--frames", "3", "--turbo", "--plain")) -join "`n"
Check "5x5 极小球地图不崩" ($t -match "地图\s*:\s*5 x 5")

$t = (Run-Game @("--seed", "1", "--walls", "60", "--script", "q", "--frames", "3", "--turbo", "--plain")) -join "`n"
Check "60% 高密度墙不崩" ($t -match "种子\s*:")

$t = (Run-Game @("--seed", "1", "--trees", "0", "--script", ("1" + "." * 60 + "q"), "--frames", "70", "--turbo", "--plain")) -join "`n"
Check "一棵树都没有时不崩（候选不可行这条路）" ($t -match "木材\s*:\s*0")

$t = (Run-Game @("--seed", "1", "--trees", "999", "--script", "q", "--frames", "3", "--turbo", "--plain")) -join "`n"
Check "要 999 棵树也不会崩（放不下就少给）" ($t -match "剩余树\s*:")

$t = (Run-Game @("--seed", "1", "--view", "4x3", "--script", "q", "--frames", "3", "--turbo", "--plain")) -join "`n"
Check "--view 4x3 被夹到最小视口" ($t -match "种子\s*:")

$t = (Run-Game @("--seed", "1", "--speed", "999999", "--script", "q", "--frames", "3", "--turbo", "--plain")) -join "`n"
Check "--speed 超大值被夹到档位（不会假装卡死）" ($t -match "种子\s*:")

Write-Host "`n=== 8. --trace 与 --help ===" -ForegroundColor Cyan
# trace 走 stderr、画面走 stdout —— 分别重定向到两个文件来验证这个分离。
# （PowerShell 5.1 会把原生命令的 stderr 当成 ErrorRecord，配合
#   $ErrorActionPreference='Stop' 会直接中断，所以这里不能用 2>&1 混流。）
$traceErrPath = Join-Path $tmp "trace.err.txt"
$traceOutPath = Join-Path $tmp "trace.out.txt"

$savedEap = $ErrorActionPreference
$ErrorActionPreference = "Continue"
& $Exe --seed 7 --script ("1" + "." * 30) --frames 35 --turbo --plain --trace 10 2>$traceErrPath |
    Out-File -Encoding utf8 $traceOutPath
$ErrorActionPreference = $savedEap

$traceLines = Get-Content $traceErrPath | Select-String -Pattern '^# tick=\d+\s+hash=[0-9a-f]{16}'
Check "--trace 每 10 tick 打一行带指纹的跟踪" ($traceLines.Count -ge 2) "实际 $($traceLines.Count) 行"
Check "--trace 写在 stderr，画面没被污染" `
      ((Get-Content $traceOutPath | Select-String -Pattern '^\+- TANK KINGDOM').Count -ge 1)

$help = & $Exe --help 2>&1
Check "--help 正常输出" (($help -join "`n") -match "TANK KINGDOM")
Check "--help 列出了 --trees 与 --speed" ((($help -join "`n") -match "--trees") -and (($help -join "`n") -match "--speed"))

Write-Host ""
if ($fail -eq 0) {
    Write-Host "全部通过" -ForegroundColor Green
    exit 0
} else {
    Write-Host "$fail 项失败" -ForegroundColor Red
    exit 1
}
