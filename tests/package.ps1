<#
  End-to-end test of a packaged Cadence (the unzipped release folder) with a small test game.
  Runs on any PC, also without a graphics card (Windows then renders in software), so timing limits are loose:
  this checks that things work and keep working, tests\integration.ps1 checks precision.

    powershell -ExecutionPolicy Bypass -File tests\package.ps1 -Package <folder> [-Tools build\x64-release\bin] -Part start

  Parts: start (the app itself), limit (every limiter type), life (crashes, restarts, anti-cheat rule), soak (leaks).
  Uses the developer instance of the app, so an installed Cadence and its settings are left alone.
#>
param(
    [Parameter(Mandatory)][string]$Package,
    [string]$Tools = 'build\x64-release\bin',
    [ValidateSet('start', 'limit', 'life', 'soak')][string]$Part = 'start',
    [string]$Out = '',
    [double]$Minutes = 5
)
$ErrorActionPreference = 'Stop'
$Package = (Resolve-Path $Package).Path
$Tools = (Resolve-Path $Tools).Path
if (-not $Out) { $Out = Join-Path $env:TEMP "cadence-pkg-$Part-$PID" }
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
$work = Join-Path $env:TEMP "cadence-games-$Part-$PID"
New-Item -ItemType Directory -Force $work | Out-Null
$ctl = Join-Path $Package 'cadencectl.exe'
$appdata = Join-Path $env:APPDATA 'Cadence'
New-Item -ItemType Directory -Force $appdata | Out-Null
$ini = Join-Path $appdata 'cadence-dev.ini'
$profilesIni = Join-Path $appdata 'profiles-dev.ini'
$log = Join-Path $appdata 'cadence-dev.log'
$script:rows = @()
Add-Type -Namespace CadenceTest -Name Win -MemberDefinition @'
[DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern IntPtr FindWindow(string cls, string title);
[DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
'@
$script:started = New-Object System.Collections.ArrayList
$light = @('--windowed', '--gpu-iters', '0', '--size', '320', '200', '--cpu-ms', '1', '--jitter-ms', '1', '--spike-ms', '1')

function Check([string]$name, [bool]$ok, [string]$detail = '') {
    $script:rows += [pscustomobject]@{ ok = $ok; name = $name; detail = $detail }
    Write-Host ("{0}  {1}  {2}" -f $(if ($ok) { ' ok ' } else { 'FAIL' }), $name, $detail) -ForegroundColor $(if ($ok) { 'Green' } else { 'Red' })
}
function Start-Tracked([string]$exe, [string[]]$argv) {
    $p = Start-Process -FilePath $exe -ArgumentList $argv -PassThru
    $null = $p.Handle  # keeps the exit code readable
    [void]$script:started.Add($p)
    $p
}
function Stop-Tracked { foreach ($p in $script:started) { if (-not $p.HasExited) { try { $p.Kill(); [void]$p.WaitForExit(5000) } catch {} } }; $script:started.Clear() }
function New-Game([string]$name, [string]$dir = $work, [string]$source = 'paceprobe.exe') {
    New-Item -ItemType Directory -Force $dir | Out-Null
    $exe = Join-Path $dir "$name.exe"
    Copy-Item (Join-Path $Tools $source) $exe -Force
    $exe
}
function Start-Game([string]$exe, [string[]]$extra = @()) { $g = Start-Tracked $exe ($light + $extra); Start-Sleep -Milliseconds 1500; $g }
function Ctl([string[]]$argv) {
    $ErrorActionPreference = 'Continue'  # a message on stderr is no script error
    $o = & $ctl @argv 2>$null
    $script:code = $LASTEXITCODE
    $o -join "`n"
}
function Get-Num([string]$text, [string]$pattern) { if ($text -match $pattern) { [double]::Parse($Matches[1], [cultureinfo]::InvariantCulture) } else { -1 } }
function Get-Fps([int]$id, [int]$seconds = 3) { Get-Num (Ctl @('record', '--seconds', "$seconds", '--pid', "$id")) 'avg ([\d.]+) fps' }

function Reset-Settings([string]$profiles = '', [string]$extra = '') {
    [IO.File]::WriteAllText($ini, "close_to_tray=0`n$extra")
    if ($profiles) { [IO.File]::WriteAllText($profilesIni, $profiles) } elseif (Test-Path $profilesIni) { Remove-Item $profilesIni }
}
function Start-App([string]$exe = (Join-Path $Package 'cadence.exe')) {
    $p = Start-Tracked $exe @('--dev-instance')
    for ($i = 0; $i -lt 60 -and -not $p.HasExited; $i++) {
        Start-Sleep -Milliseconds 250
        $p.Refresh()
        if ($p.MainWindowHandle -ne 0 -and (Test-Path $log) -and (Get-Content $log -Raw) -match 'fonts loaded') { break }
    }
    Start-Sleep -Milliseconds 1500
    $p.Refresh()
    $p
}
function Test-App($p) { $p.Refresh(); -not $p.HasExited -and $p.MainWindowHandle -ne 0 -and $p.Responding }
function Stop-App($p) {
    # The normal way: close the main window (not the overlay's). Returns the exit code, or 'hung'.
    $h = [CadenceTest.Win]::FindWindow('Cadence2AppDev', $null)
    [void][CadenceTest.Win]::PostMessage($h, 0x10, [IntPtr]::Zero, [IntPtr]::Zero)
    if (-not $p.WaitForExit(8000)) { Stop-Hard $p; return 'hung' }
    $p.ExitCode
}
function Stop-Hard($p) { try { $p.Kill() } catch {}; [void]$p.WaitForExit(5000) }
function Save-Shot($p, [string]$name) {
    if (-not $env:CI) { return }  # never photograph a private desktop
    try {
        Add-Type -AssemblyName System.Drawing, System.Windows.Forms
        $b = [Windows.Forms.Screen]::PrimaryScreen.Bounds
        $bmp = New-Object Drawing.Bitmap $b.Width, $b.Height
        $g = [Drawing.Graphics]::FromImage($bmp)
        $g.CopyFromScreen(0, 0, 0, 0, $bmp.Size)
        $bmp.Save((Join-Path $Out "$name.png"))
        $g.Dispose(); $bmp.Dispose()
    } catch { Write-Host "  no screenshot: $($_.Exception.Message)" }
}
function Save-Log([string]$name) { if (Test-Path $log) { Copy-Item $log (Join-Path $Out "$name.log") -Force } }

# ---------------------------------------------------------------- parts
function Test-Start {
    $want = 'cadence.exe', 'cadence-classic.exe', 'cadencectl.exe', 'cadence64.dll', 'cadence32.dll', 'cadence-inject32.exe', 'LICENSE.txt', 'THIRD-PARTY-NOTICES.txt', 'TESTERS.md'
    $missing = @($want | Where-Object { -not (Test-Path (Join-Path $Package $_)) })
    Check 'all files are in the package' ($missing.Count -eq 0) ($missing -join ', ')

    Reset-Settings
    $a = Start-App
    Check 'first run: opens without any settings' (Test-App $a)
    Save-Shot $a 'first-run'
    $b = Start-Tracked (Join-Path $Package 'cadence.exe') @('--dev-instance')
    $quit = $b.WaitForExit(8000)
    Check 'second launch hands over to the first' ($quit -and (Test-App $a)) $(if ($quit) { "exit $($b.ExitCode)" } else { 'still running' })
    Save-Log 'first-run'
    $c = Stop-App $a
    Check 'closes cleanly' ($c -eq 0) "exit $c"
    Check 'log has no freeze' (-not ((Get-Content $log -Raw) -match 'NOT RESPONDING'))
    Check 'settings were saved' ((Get-Content $ini -Raw) -match 'selected=')

    foreach ($v in @(@('light-advanced', "theme=1`nadvanced=1"), @('dark-overlay', "theme=2`noverlay=2`noverlay_graph=1"))) {
        Reset-Settings '' $v[1]
        $a = Start-App
        Check "view $($v[0])" (Test-App $a)
        Save-Shot $a $v[0]
        $c = Stop-App $a
        Check "view $($v[0]) closes" ($c -eq 0) "exit $c"
    }

    $rnd = New-Object Random 7
    $junk = New-Object byte[] 20000
    $rnd.NextBytes($junk)
    [IO.File]::WriteAllBytes($ini, $junk)
    [IO.File]::WriteAllBytes($profilesIni, $junk)
    $a = Start-App
    Check 'opens with destroyed settings files' (Test-App $a)
    Stop-Hard $a
    Reset-Settings "[game]`nexe=`nfps=nan`n[game]`nexe=x.exe`nfps=-5`nheadroom_fps=1e308`nguard_us=inf`n" 'simple_size_wide=9999x9999'
    $a = Start-App
    Check 'opens with nonsense values' (Test-App $a)
    Stop-Hard $a

    # "Spiele & <Cyrillic> <Chinese> <a-umlaut>", written as codes so this file stays plain ASCII.
    $odd = Join-Path $work ('Spiele & ' + -join [char[]](0x0438, 0x0433, 0x0440, 0x044B, 0x20, 0x6E38, 0x620F, 0x20, 0xE4))
    New-Item -ItemType Directory -Force $odd | Out-Null
    Copy-Item (Join-Path $Package '*') $odd -Recurse -Force
    Reset-Settings
    $a = Start-App (Join-Path $odd 'cadence.exe')
    Check 'runs from a folder with foreign letters' (Test-App $a)
    $c = Stop-App $a
    $game = New-Game 'pacetest_u' $odd
    $g = Start-Game $game
    $null = & (Join-Path $odd 'cadencectl.exe') attach --mode precision --fps 60 --pid $g.Id
    $f = Get-Fps $g.Id
    Check 'limits a game in that folder' ([math]::Abs($f - 60) -lt 0.6) "$f FPS"
    Stop-Tracked

    $k = Start-Tracked (Join-Path $Package 'cadence-classic.exe') @()
    Start-Sleep 4
    $k.Refresh()
    Check 'Cadence Classic opens' (-not $k.HasExited -and $k.Responding)
    Save-Shot $k 'classic'
}

function Test-Limit {
    $cases = @(
        @('uncapped', 0, @('--mode', 'off'), @()),
        @('front edge', 60, @('--mode', 'precision', '--placement', 'front', '--fps', '60'), @()),
        @('predictive', 60, @('--mode', 'precision', '--placement', 'predictive', '--fps', '60'), @()),
        @('back edge', 60, @('--mode', 'precision', '--placement', 'back', '--fps', '60'), @()),
        @('decimal rate', 47.95, @('--mode', 'precision', '--fps', '47.95'), @()),
        @('timer wait', 60, @('--mode', 'precision', '--wait', 'timer', '--fps', '60'), @()),
        @('low rate', 24, @('--mode', 'precision', '--fps', '24'), @()),
        @('VRR optimized', -1, @('--mode', 'vrr', '--headroom', 'auto'), @()),
        @('Reflex without NVIDIA', 60, @('--mode', 'reflex', '--fps', '60'), @()),
        @('frame generation 2x', 60, @('--mode', 'framegen', '--fg', '2', '--fps', '60'), @('--fakegen', '2')),
        @('refresh-aligned', -1, @('--mode', 'refresh', '--fps', '30'), @()),
        @('less flicker', -2, @('--mode', 'precision', '--steady', '--fps', '60'), @('--cpu-ms', '22')),
        @('Direct3D 12', 60, @('--mode', 'precision', '--fps', '60'), @('--d3d12'))
    )
    foreach ($bits in 64, 32) {
        $game = New-Game "pacetest_c$bits" $work $(if ($bits -eq 64) { 'paceprobe.exe' } else { 'paceprobe32.exe' })
        foreach ($c in $cases) {
            if ($bits -eq 32 -and $c[0] -notin 'front edge', 'predictive', 'back edge', 'Reflex without NVIDIA', 'Direct3D 12') { continue }
            $g = Start-Game $game $c[3]
            $null = Ctl (@('attach', '--pid', "$($g.Id)") + $c[2])
            $attached = $script:code
            Start-Sleep -Milliseconds 1500
            $rec = Ctl @('record', '--seconds', '4', '--pid', "$($g.Id)")
            $st = Ctl @('status', '--pid', "$($g.Id)")
            $f = Get-Num $rec 'avg ([\d.]+) fps'; $w = Get-Num $rec 'within \+-0\.25 ms ([\d.]+)%'; $ap = Get-Num $st 'applied ([\d.]+)'
            $ok = $attached -eq 0 -and -not $g.HasExited -and $(switch ($c[1]) {
                    0 { $f -gt 62 }                                   # nothing holds it back
                    -1 { $f -gt 20 -and $ap -gt 0 -and $f -lt $ap * 1.02 }  # follows this display, or runs below it
                    -2 { $ap -gt 30 -and $ap -lt 47 }                 # needs 23 ms per frame: the cap must come down
                    default { [math]::Abs($f - $c[1]) -lt $c[1] * 0.01 }
                })
            Check "$bits-bit $($c[0])" $ok ("{0:0.00} FPS, cap {1:0.00}, {2:0.0} % within 0.25 ms" -f $f, $ap, $w)
            if (-not $ok) { Write-Host $rec; Write-Host $st }
            Stop-Tracked
        }
    }
}

function Test-Life {
    # Changing settings many times while the game runs.
    $game = New-Game 'pacetest_l'
    $g = Start-Game $game
    $null = Ctl @('attach', '--mode', 'precision', '--fps', '60', '--pid', "$($g.Id)")
    $modes = 'off', 'precision', 'vrr', 'reflex', 'framegen', 'refresh'
    for ($i = 0; $i -lt 60; $i++) { $null = Ctl @('set', '--mode', $modes[$i % 6], '--fps', "$(20 + $i * 3)", '--pid', "$($g.Id)") }
    $null = Ctl @('set', '--mode', 'precision', '--fps', '50', '--pid', "$($g.Id)")
    Start-Sleep 1
    $f = Get-Fps $g.Id
    Check '60 quick setting changes' ([math]::Abs($f - 50) -lt 0.5) "$f FPS, target 50"
    for ($i = 0; $i -lt 5; $i++) { $null = Ctl @('attach', '--mode', 'precision', '--fps', '40', '--pid', "$($g.Id)") }
    $n = @($g.Modules | Where-Object { $_.ModuleName -match '^cadence' }).Count
    $f = Get-Fps $g.Id
    Check 'attaching again does not stack limiters' ($n -eq 1 -and [math]::Abs($f - 40) -lt 0.4) "$n copy, $f FPS"
    foreach ($bad in 'nan', '-10', '0', '1e30') { $null = Ctl @('set', '--mode', 'precision', "--fps", $bad, '--pid', "$($g.Id)"); Start-Sleep -Milliseconds 300 }
    $null = Ctl @('set', '--mode', 'precision', '--fps', '60', '--pid', "$($g.Id)")
    Start-Sleep 1
    $f = Get-Fps $g.Id
    Check 'survives nonsense frame rates' (-not $g.HasExited -and [math]::Abs($f - 60) -lt 0.6) "$f FPS"
    Stop-Tracked

    # The app with "Auto" on: finds the game, survives its end, and the game survives the app's.
    Reset-Settings "[game]`nexe=pacetest_l.exe`nname=Test`nauto_attach=1`nmode=precision`nplacement=predictive`nfps=60`n"
    $a = Start-App
    $g = Start-Game $game
    for ($i = 0; $i -lt 40; $i++) { Start-Sleep -Milliseconds 500; $null = Ctl @('status', '--pid', "$($g.Id)"); if ($script:code -eq 0) { break } }
    Start-Sleep 1
    $f = Get-Fps $g.Id
    Check 'Auto limits the game by itself' ([math]::Abs($f - 60) -lt 0.6) "$f FPS"
    Save-Shot $a 'limiting'
    Stop-Hard $a
    Start-Sleep 1
    $f = Get-Fps $g.Id
    Check 'game keeps running when Cadence is killed' (-not $g.HasExited -and $f -gt 55) "$f FPS"
    $a = Start-App
    Start-Sleep 4
    $f = Get-Fps $g.Id
    Check 'a new Cadence works with the running game' ((Test-App $a) -and [math]::Abs($f - 60) -lt 0.6) "$f FPS"
    Stop-Hard $g; Start-Sleep 3
    Check 'Cadence survives the game being killed' (Test-App $a)
    for ($i = 0; $i -lt 3; $i++) { $g = Start-Game $game; Start-Sleep 5; Stop-Hard $g }
    Check 'Cadence survives three more game starts' (Test-App $a)
    $g = Start-Game $game @('--seconds', '8')
    $done = $g.WaitForExit(30000)
    Check 'game with Cadence exits by itself' ($done -and $g.ExitCode -eq 0) $(if ($done) { "exit $($g.ExitCode)" } else { 'hung' })
    $c = Stop-App $a
    Check 'Cadence closes cleanly afterwards' ($c -eq 0) "exit $c"
    Check 'log has no freeze' (-not ((Get-Content $log -Raw) -match 'NOT RESPONDING'))
    Save-Log 'life'
    Stop-Tracked

    # Two games at once.
    $x = Start-Game (New-Game 'pacetest_m'); $y = Start-Game (New-Game 'pacetest_n')
    $null = Ctl @('attach', '--mode', 'precision', '--fps', '60', '--pid', "$($x.Id)")
    $null = Ctl @('attach', '--mode', 'precision', '--fps', '30', '--pid', "$($y.Id)")
    $f1 = Get-Fps $x.Id; $f2 = Get-Fps $y.Id
    Check 'two games with different limits' ([math]::Abs($f1 - 60) -lt 0.6 -and [math]::Abs($f2 - 30) -lt 0.3) "$f1 and $f2 FPS"
    Stop-Tracked

    # Anti-cheat rule: running = refused, installed only = needs the user's confirmation. No real anti-cheat involved:
    # a folder and a renamed copy of the test game stand in for it.
    $dir = Join-Path $work 'StoryGame'
    New-Item -ItemType Directory -Force (Join-Path $dir 'BattlEye') | Out-Null
    $game = New-Game 'pacetest_s' $dir
    $guard = New-Game 'pacetest_s_BE' $dir
    $loaded = { param($p) $p.Refresh(); @($p.Modules | Where-Object { $_.ModuleName -match '^cadence' }).Count }
    $g = Start-Game $game
    $null = Ctl @('attach', '--mode', 'precision', '--fps', '60', '--pid', "$($g.Id)")
    Check 'anti-cheat installed: asks before loading' ((& $loaded $g) -eq 0)
    $be = Start-Game $guard
    $null = Ctl @('attach', '--single-player', '--mode', 'precision', '--fps', '60', '--pid', "$($g.Id)")
    Check 'anti-cheat running: refused even when confirmed' ((& $loaded $g) -eq 0)
    Stop-Hard $be
    $null = Ctl @('attach', '--single-player', '--mode', 'precision', '--fps', '60', '--pid', "$($g.Id)")
    $f = Get-Fps $g.Id
    Check 'anti-cheat off and confirmed: works' ((& $loaded $g) -eq 1 -and [math]::Abs($f - 60) -lt 0.6) "$f FPS"
}

function Test-Soak {
    Reset-Settings "[game]`nexe=pacetest_k.exe`nname=Test`nauto_attach=1`nmode=precision`nplacement=predictive`nfps=60`n" "overlay=2`noverlay_graph=1`nadvanced=1"
    $a = Start-App
    $g = Start-Game (New-Game 'pacetest_k')
    Start-Sleep 60  # caches and history buffers fill up first
    $snap = { param($p) $p.Refresh(); [pscustomobject]@{ mb = $p.PrivateMemorySize64 / 1MB; handles = $p.HandleCount; cpu = $p.TotalProcessorTime.TotalSeconds; at = Get-Date } }
    $a0 = & $snap $a; $g0 = & $snap $g
    $end = (Get-Date).AddMinutes($Minutes)
    $worst = 0
    while ((Get-Date) -lt $end) {
        $f = Get-Fps $g.Id 10
        $worst = [math]::Max($worst, [math]::Abs($f - 60))
        Start-Sleep 5
    }
    $a1 = & $snap $a; $g1 = & $snap $g
    Check 'limit held the whole time' ($worst -lt 0.6) ("worst 10 s average {0:0.000} FPS off, {1} min" -f $worst, $Minutes)
    Check 'Cadence does not leak' ($a1.mb - $a0.mb -lt 12 -and $a1.handles - $a0.handles -lt 25) ("{0:0.0} -> {1:0.0} MB, {2} -> {3} handles" -f $a0.mb, $a1.mb, $a0.handles, $a1.handles)
    Check 'the game does not leak' ($g1.mb - $g0.mb -lt 12 -and $g1.handles - $g0.handles -lt 25) ("{0:0.0} -> {1:0.0} MB, {2} -> {3} handles" -f $g0.mb, $g1.mb, $g0.handles, $g1.handles)
    $cpu = 100 * ($a1.cpu - $a0.cpu) / ($a1.at - $a0.at).TotalSeconds
    Write-Host ("info  Cadence used {0:0.0} % of one processor core, window and overlay open" -f $cpu)
    Save-Shot $a 'soak'
    $c = Stop-App $a
    Check 'closes cleanly after the long run' ($c -eq 0) "exit $c"
    Check 'log has no freeze' (-not ((Get-Content $log -Raw) -match 'NOT RESPONDING'))
    Save-Log 'soak'
}

try {
    switch ($Part) { 'start' { Test-Start } 'limit' { Test-Limit } 'life' { Test-Life } 'soak' { Test-Soak } }
} catch {
    Check 'test script' $false "$($_.Exception.Message) (line $($_.InvocationInfo.ScriptLineNumber))"
} finally {
    Stop-Tracked
    Remove-Item $ini, $profilesIni -ErrorAction SilentlyContinue
    Start-Sleep -Milliseconds 500
    Remove-Item $work -Recurse -Force -ErrorAction SilentlyContinue
}
$bad = @($script:rows | Where-Object { -not $_.ok })
if ($env:GITHUB_STEP_SUMMARY) {
    $md = "### $Part`: $($script:rows.Count - $bad.Count) of $($script:rows.Count) passed`n`n| | Check | |`n|---|---|---|`n"
    foreach ($r in $script:rows) { $md += "| $(if ($r.ok) { 'ok' } else { '**FAIL**' }) | $($r.name) | $($r.detail) |`n" }
    [IO.File]::AppendAllText($env:GITHUB_STEP_SUMMARY, "$md`n")
}
Write-Host "`n$($script:rows.Count) checks, $($bad.Count) failed"
exit [int]($bad.Count -gt 0)
