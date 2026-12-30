<#
  Cadence frame-pacing benchmark.

  Runs paceprobe.exe (an identical, seeded game workload every run) under each limiter at each
  target rate, several times, and records:
    probe_<limiter>_<fps>_r<n>.csv    paceprobe's own frame log (sim / Present call / return)
    pm_<limiter>_<fps>_r<n>.csv       PresentMon capture (display ground truth; admin)
    cadence_<limiter>_<fps>_r<n>.csv  Cadence in-game telemetry (Cadence runs only)
  then writes summary.csv / summary.md with mean +- sd across repeats (cadencectl analyze).

  Limiters:
    uncapped            no limiter (baseline 1)
    baseline-sleep      conventional deadline limiter: Sleep() at 1 ms resolution (baseline 2)
    cadence-front       Cadence precision limiter, front edge (RTSS front-edge equivalent)
    cadence-predictive  Cadence precision limiter, predictive release
    cadence-back        Cadence precision limiter, back edge
    cadence-refresh     Cadence refresh-aligned (experimental; meaningful on fixed refresh)
    rtss-front / rtss-async / rtss-back
                        RTSS, limit + mode set through its profile API; your values restored
    framepacer          third-party framepacer; set manually when prompted

  Usage (from the Cadence folder):
    powershell -ExecutionPolicy Bypass -File bench\bench.ps1
    ... -Fps 60,144 -Seconds 20 -Repeats 3 -Limiters cadence-front,cadence-predictive,rtss-front
    ... -NoPresentMon            application-side only, no admin rights needed
    ... -Windowed                1280x720 window instead of borderless fullscreen
    ... -GSync on -DriverVsync on   record test conditions (not detectable by software)
#>
param(
    [string[]]$Fps = @('30', '40', '60', '90', '120', '144'),
    [int]$Seconds = 20,
    [int]$Warmup = 4,
    [int]$Repeats = 3,
    [string[]]$Limiters = @('uncapped', 'baseline-sleep', 'cadence-front', 'cadence-predictive', 'cadence-back',
                            'cadence-refresh', 'rtss-front', 'rtss-async'),
    [string]$ProbeArgs = '',
    [string]$PresentMon = '',
    [switch]$NoPresentMon,
    [switch]$Windowed,
    [ValidateSet('on', 'off', 'unknown')][string]$GSync = 'unknown',
    [ValidateSet('on', 'off', 'unknown')][string]$DriverVsync = 'unknown',
    [string]$Notes = '',
    [string]$OutDir = '',
    [switch]$NoPrompt,
    # Interleaved A/B: every repeat runs all limiters at each rate (order rotated per repeat),
    # RTSS stays loaded throughout (limit 0 for non-RTSS runs). Removes session-time bias.
    [switch]$Interleave
)
$ErrorActionPreference = 'Stop'
$Fps = @($Fps | ForEach-Object { $_ -split ',' } | Where-Object { $_ } | ForEach-Object { [double]$_ })
$Limiters = @($Limiters | ForEach-Object { $_ -split ',' } | Where-Object { $_ } | ForEach-Object { $_.Trim() })
$Root = Split-Path -Parent $PSScriptRoot
$Bin = if (Test-Path (Join-Path $Root 'cadencectl.exe')) { $Root } else { Join-Path $Root 'build\x64-release\bin' }
$Probe = Join-Path $Bin 'paceprobe.exe'
$Ctl = Join-Path $Bin 'cadencectl.exe'
$RtssCtl = Join-Path $Bin 'rtssctl.exe'
foreach ($f in $Probe, $Ctl) { if (-not (Test-Path $f)) { throw "$f not found - build first (build.ps1)" } }

# ---------------------------------------------------------------- elevation (PresentMon only)
if (-not $NoPresentMon) {
    $id = [Security.Principal.WindowsIdentity]::GetCurrent()
    $isAdmin = (New-Object Security.Principal.WindowsPrincipal $id).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
    if (-not $isAdmin) {
        Write-Host 'PresentMon needs administrator rights. Relaunching elevated (use -NoPresentMon to skip display capture)...' -ForegroundColor Yellow
        $argList = @('-NoExit', '-ExecutionPolicy', 'Bypass', '-File', "`"$PSCommandPath`"")
        foreach ($k in $PSBoundParameters.Keys) {
            $v = $PSBoundParameters[$k]
            if ($v -is [switch]) { if ($v) { $argList += "-$k" } }
            elseif ($v -is [array]) { $argList += "-$k"; $argList += ($v -join ',') }
            else { $argList += "-$k"; $argList += "`"$v`"" }
        }
        Start-Process powershell -Verb RunAs -ArgumentList $argList
        exit
    }
}

function Pause-For([string]$msg) {
    Write-Host ''
    Write-Host $msg -ForegroundColor Cyan
    if (-not $NoPrompt) { [void](Read-Host 'Press Enter when ready') }
}

# ---------------------------------------------------------------- PresentMon
$pm = $null
if (-not $NoPresentMon) {
    if ($PresentMon -and (Test-Path $PresentMon)) { $pm = (Resolve-Path $PresentMon).Path }
    if (-not $pm) {
        $local = Get-ChildItem (Join-Path $Root 'tools') -Filter 'PresentMon*.exe' -ErrorAction SilentlyContinue |
                 Sort-Object Name -Descending | Select-Object -First 1
        if ($local) { $pm = $local.FullName }
    }
    if (-not $pm) {
        Write-Host 'PresentMon (console) not found. Get PresentMon-<version>-x64.exe from' -ForegroundColor Yellow
        Write-Host '  https://github.com/GameTechDev/PresentMon/releases' -ForegroundColor Yellow
        Write-Host "and put it in $(Join-Path $Root 'tools'), or pass -PresentMon <path>, or run with -NoPresentMon." -ForegroundColor Yellow
        exit 1
    }
    Write-Host "PresentMon: $pm"
}

# ---------------------------------------------------------------- output + test conditions
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$Out = if ($OutDir) { $OutDir } else { Join-Path $Root "results\$stamp" }
New-Item -ItemType Directory -Force $Out | Out-Null
$gpu = Get-CimInstance Win32_VideoController | Select-Object Name, DriverVersion, CurrentRefreshRate, CurrentHorizontalResolution, CurrentVerticalResolution
$cpu = (Get-CimInstance Win32_Processor | Select-Object -First 1).Name
$os = Get-CimInstance Win32_OperatingSystem | Select-Object Caption, BuildNumber
$hags = (Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\GraphicsDrivers' -Name HwSchMode -ErrorAction SilentlyContinue).HwSchMode
$plan = (powercfg /getactivescheme) -join ' '
$displays = (& $Ctl displays) -join "`n"
$rtssVer = (Get-Item 'C:\Program Files (x86)\RivaTuner Statistics Server\RTSS.exe' -ErrorAction SilentlyContinue).VersionInfo.FileVersion
@{ gpu = $gpu; cpu = $cpu; os = $os; hags = $hags; power_plan = $plan; displays = $displays; fps = $Fps; seconds = $Seconds;
   warmup = $Warmup; repeats = $Repeats; limiters = $Limiters; probe_args = $ProbeArgs; windowed = [bool]$Windowed;
   presentmon = $pm; gsync = $GSync; driver_vsync = $DriverVsync; in_game_vsync = ($ProbeArgs -match '--vsync');
   rtss_version = $rtssVer; notes = $Notes; workload = 'paceprobe: 1.5 ms + U(0,2) ms CPU, +2.5 ms every 61st frame, seed 1234' } |
    ConvertTo-Json -Depth 4 | Set-Content -Encoding utf8 (Join-Path $Out 'conditions.json')

# ---------------------------------------------------------------- helpers
function Stop-Probe { Get-Process paceprobe -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue }

# Average FPS of a paceprobe log between $from and $to seconds after its first frame.
function Get-ProbeFps([string]$log, [double]$from = 0, [double]$to = 1e9) {
    if (-not (Test-Path $log)) { return -1 }
    $freq = 1e7
    $head = Get-Content $log -TotalCount 1
    if ($head -match 'qpc_freq=(\d+)') { $freq = [double]$Matches[1] }
    $sims = Get-Content $log | Where-Object { $_ -match '^\d+,' } | ForEach-Object { [double]($_.Split(',')[1]) }
    if ($sims.Count -lt 3) { return -1 }
    $t0 = $sims[0]
    $win = @($sims | Where-Object { ($_ - $t0) / $freq -ge $from -and ($_ - $t0) / $freq -le $to })
    if ($win.Count -lt 3) { return -1 }
    return ($win.Count - 1) * $freq / ($win[-1] - $win[0])
}

# ---------------------------------------------------------------- preflight
# Everything a block needs must be running and verified *before* the first run; a long
# benchmark must never discover a missing app or an ignored setting afterwards.
function Invoke-Preflight([string[]]$names) {
    $ok = $true
    Write-Host 'Preflight:' -ForegroundColor Cyan
    function Check([string]$what, [bool]$pass, [string]$fix) {
        if ($pass) { Write-Host "  [ok]   $what" -ForegroundColor Green }
        else { Write-Host "  [FAIL] $what - $fix" -ForegroundColor Red; $script:preflightFailed = $true }
    }
    $script:preflightFailed = $false
    Check 'paceprobe / cadencectl present' ((Test-Path $Probe) -and (Test-Path $Ctl)) 'build first'
    if (-not $NoPresentMon) { Check "PresentMon present ($pm)" ([bool]$pm) 'put PresentMon-<ver>-x64.exe in tools\' }
    if ($names | Where-Object { $_ -like 'rtss-*' }) {
        $rtssUp = [bool](Get-Process RTSS -ErrorAction SilentlyContinue)
        Check 'RTSS is running' $rtssUp 'start RivaTuner Statistics Server, then re-run'
        $isAdm = (New-Object Security.Principal.WindowsPrincipal ([Security.Principal.WindowsIdentity]::GetCurrent())).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
        Check 'elevated (RTSS profiles live under Program Files)' $isAdm 'run elevated'
        if ($rtssUp -and $isAdm) {
            & $RtssCtl set 60 | Out-Null
            Check 'RTSS accepted a 60 FPS limit (read-back)' ($LASTEXITCODE -eq 0) 'rtssctl could not store the limit'
            $log = Join-Path $Out 'preflight_rtss.csv'
            Stop-Probe
            Start-Process $Probe -ArgumentList "--windowed --seconds 10 --log `"$log`"" -PassThru | Wait-Process -Timeout 30
            $fps = Get-ProbeFps $log 2 10
            Check ("RTSS actually caps paceprobe (measured {0:N1} FPS, want 60)" -f $fps) ([math]::Abs($fps - 60) -lt 3) `
                  'RTSS stores the limit but is not applying it: toggle RTSS''s framerate limiter ON (it has an on/off switch/hotkey separate from the limit value); also check that no per-app profile overrides Global'
            & $RtssCtl set 0 | Out-Null
        }
    }
    if ($script:preflightFailed) { throw 'Preflight failed - nothing was benchmarked. Fix the items above and run again.' }
}

# ---------------------------------------------------------------- one run

function Invoke-Run([string]$limiter, [double]$fps, [int]$rep) {
    $tag = '{0}_{1}_r{2}' -f $limiter, $fps, $rep
    $probeLog = Join-Path $Out "probe_$tag.csv"
    $total = $Warmup + $Seconds + 3
    # Argument array (not one string): paths with spaces must survive native-command quoting.
    $pargs = @('--seconds', $total, '--log', $probeLog)
    if ($Windowed) { $pargs += '--windowed' }
    if ($ProbeArgs) { $pargs += ($ProbeArgs -split '\s+' | Where-Object { $_ }) }
    $pargsText = ($pargs | ForEach-Object { if ("$_" -match '\s') { "`"$_`"" } else { "$_" } }) -join ' '
    Stop-Probe
    Write-Host ('  {0,-20} {1,5} fps  r{2}  ' -f $limiter, $fps, $rep) -NoNewline
    $cad = $null
    switch -Wildcard ($limiter) {
        'cadence-front'      { $cad = @('--mode', 'precision', '--placement', 'front', '--fps', $fps) }
        # Diagnostic variants of front edge (A/B of the hook's own per-frame side effects)
        'cadence-front-nofs'   { $cad = @('--mode', 'precision', '--placement', 'front', '--fps', $fps, '--no-frame-stats') }
        'cadence-front-nospin' { $cad = @('--mode', 'precision', '--placement', 'front', '--fps', $fps, '--wait', 'timer') }
        'cadence-front-nopow'  { $cad = @('--mode', 'precision', '--placement', 'front', '--fps', $fps, '--no-power-optout') }
        'cadence-front-bare'   { $cad = @('--mode', 'precision', '--placement', 'front', '--fps', $fps, '--no-frame-stats', '--no-power-optout') }
        'cadence-predictive' { $cad = @('--mode', 'precision', '--placement', 'predictive', '--fps', $fps) }
        'cadence-back'       { $cad = @('--mode', 'precision', '--placement', 'back', '--fps', $fps) }
        'cadence-refresh'    { $cad = @('--mode', 'refresh', '--fps', $fps) }
        'baseline-sleep'     { $cad = @('--mode', 'precision', '--placement', 'front', '--wait', 'sleep', '--fps', $fps) }
        'uncapped'           { $cad = @('--mode', 'off') }  # Cadence loaded as pass-through: same hook overhead
    }
    if ($cad) { & $Ctl run @cad -- "$Probe" @pargs | Out-Null }
    else { Start-Process $Probe -ArgumentList $pargsText | Out-Null }
    Start-Sleep -Seconds $Warmup
    $jobs = @()
    if ($pm) {
        $pmCsv = Join-Path $Out "pm_$tag.csv"
        $jobs += Start-Process $pm -ArgumentList @('--process_name', 'paceprobe.exe', '--output_file', "`"$pmCsv`"", '--timed', $Seconds,
                 '--terminate_after_timed', '--v1_metrics', '--qpc_time', '--no_console_stats', '--stop_existing_session',
                 '--session_name', 'CadenceBench') -PassThru -WindowStyle Hidden
    }
    if ($cad) { & $Ctl record --seconds $Seconds --out (Join-Path $Out "cadence_$tag.csv") --name paceprobe.exe | Out-Null }
    else { Start-Sleep -Seconds $Seconds }
    $jobs | Wait-Process -Timeout 30 -ErrorAction SilentlyContinue
    Get-Process paceprobe -ErrorAction SilentlyContinue | Wait-Process -Timeout 15 -ErrorAction SilentlyContinue
    Stop-Probe
    $n = if (Test-Path $probeLog) { (Get-Content $probeLog | Measure-Object -Line).Lines - 2 } else { 0 }
    $pmN = if ($pm -and (Test-Path (Join-Path $Out "pm_$tag.csv"))) { ', PresentMon ok' } elseif ($pm) { ', NO PresentMon data' } else { '' }
    # Validity: a limited run must actually run at its target (refresh-aligned may snap to Hz/N,
    # so it is only checked for "not uncapped").
    $fps_meas = Get-ProbeFps $probeLog $Warmup ($Warmup + $Seconds)
    $valid = $true
    if ($limiter -ne 'uncapped' -and $fps -gt 0) {
        $valid = if ($limiter -eq 'cadence-refresh') { $fps_meas -le $fps * 1.05 } else { [math]::Abs($fps_meas - $fps) / $fps -le 0.05 }
    }
    if ($valid) { Write-Host ("$n frames, {0:N2} FPS$pmN" -f $fps_meas) -ForegroundColor Green }
    else {
        Write-Host ("$n frames, {0:N2} FPS - INVALID: target $fps not applied$pmN" -f $fps_meas) -ForegroundColor Red
        Add-Content -Path (Join-Path $Out 'invalid_runs.txt') -Value ("{0} measured {1:N2} FPS" -f $tag, $fps_meas)
    }
    Start-Sleep -Seconds 1
    return $valid
}

function Invoke-Block([string[]]$names) {
    for ($r = 1; $r -le $Repeats; $r++) {
        foreach ($l in $names) {
            $rates = if ($l -eq 'uncapped') { @(0) } else { $Fps }
            foreach ($f in $rates) { [void](Invoke-Run $l $f $r) }
        }
    }
}

# ---------------------------------------------------------------- blocks
$rtssModes = @{ 'rtss-async' = 0; 'rtss-front' = 1; 'rtss-back' = 2 }
$own = $Limiters | Where-Object { $_ -like 'cadence-*' -or $_ -eq 'uncapped' -or $_ -eq 'baseline-sleep' }
$rtss = $Limiters | Where-Object { $rtssModes.ContainsKey($_) }

$rtssPrevLimit = $null; $rtssPrevMode = $null
if ($rtss -or $own) {
    $rtssPrevLimit = (& $RtssCtl get 2>$null | Select-Object -First 1)
    $rtssPrevMode = (& $RtssCtl getprop SyncLimiter 2>$null | Select-Object -First 1)
}
try {
    Invoke-Preflight $Limiters
    if ($Interleave) {
        $rtssUp = [bool](Get-Process RTSS -ErrorAction SilentlyContinue)
        Write-Host "INTERLEAVED A/B: $($Limiters -join ', ') at $($Fps -join ', ') FPS, $Repeats repeats$(if ($rtssUp) { ' (RTSS loaded throughout; limit 0 on non-RTSS runs)' })" -ForegroundColor Cyan
        if ($rtssUp) { Write-Host ' Do not open or click the RTSS window or use its hotkeys until this finishes.' -ForegroundColor Yellow }
        for ($r = 1; $r -le $Repeats; $r++) {
            foreach ($f in $Fps) {
                $k = ($r - 1) % $Limiters.Count
                $order = @($Limiters[$k..($Limiters.Count - 1)]) + @(if ($k) { $Limiters[0..($k - 1)] })
                foreach ($l in $order) {
                    if ($rtssModes.ContainsKey($l)) {
                        & $RtssCtl setprop SyncLimiter $rtssModes[$l] | Out-Null
                        & $RtssCtl set ([int][math]::Round($f)) | Out-Null
                        if ($LASTEXITCODE -ne 0) { throw "RTSS did not accept limit $f" }
                    } elseif ($rtssUp) {
                        & $RtssCtl set 0 | Out-Null
                        if ($LASTEXITCODE -ne 0) { throw 'RTSS did not accept limit 0' }
                    }
                    if (-not (Invoke-Run $l $f $r)) { throw "$l did not run at $f FPS - stopping; see invalid_runs.txt" }
                }
            }
        }
        $own = $null; $rtss = $null  # nothing else to run
    }
    if ($own) {
        if ($rtssPrevLimit -and [int]$rtssPrevLimit -ne 0) { & $RtssCtl set 0 | Out-Null }
        Pause-For @"
CADENCE / BASELINE BLOCK
 - Exit RivaTuner Statistics Server (tray > Exit) and other overlays/limiters (framepacer)
 - Close other programs; don't touch mouse/keyboard while paceprobe runs (Esc aborts one run)
"@
        Invoke-Block $own
    }
    foreach ($l in $rtss) {
        $mode = $rtssModes[$l]
        & $RtssCtl setprop SyncLimiter $mode | Out-Null
        if ($LASTEXITCODE -ne 0) { throw "RTSS did not accept SyncLimiter=$mode" }
        Write-Host "RTSS BLOCK ($l): limiting mode set to $(@('Async', 'Front edge sync', 'Back edge sync')[$mode]) (SyncLimiter=$mode, read back OK)." -ForegroundColor Cyan
        Write-Host ' Do not open or click the RTSS window until the block ends: RTSS writes its UI values back to the profile.' -ForegroundColor Yellow
        for ($r = 1; $r -le $Repeats; $r++) {
            foreach ($f in $Fps) {
                & $RtssCtl set ([int][math]::Round($f)) | Out-Null
                if ($LASTEXITCODE -ne 0) { throw "RTSS did not accept limit $f (rtssctl exit $LASTEXITCODE) - stopping instead of recording invalid runs." }
                if (-not (Get-Process RTSS -ErrorAction SilentlyContinue)) { throw 'RTSS exited during the RTSS block - stopping.' }
                if (-not (Invoke-Run $l $f $r)) {
                    throw "RTSS did not cap paceprobe at $f FPS ($l). Was the RTSS window used during the run? Stopping the RTSS block; see invalid_runs.txt."
                }
            }
        }
    }
    if ($Limiters -contains 'framepacer') {
        Pause-For @"
FRAMEPACER BLOCK
 - Exit RTSS (or set its limit to 0); start framepacer and target it at paceprobe.exe
 You will be asked to set the FPS before each run.
"@
        for ($r = 1; $r -le $Repeats; $r++) {
            foreach ($f in $Fps) { Pause-For "Set framepacer to $f FPS"; Invoke-Run 'framepacer' $f $r }
        }
    }
} finally {
    # Restore the user's RTSS settings even if the run was aborted.
    if ($null -ne $rtssPrevLimit -and $rtssPrevLimit -match '^\d+$') { & $RtssCtl set ([int]$rtssPrevLimit) | Out-Null }
    if ($null -ne $rtssPrevMode -and $rtssPrevMode -match '^\d+$') { & $RtssCtl setprop SyncLimiter ([int]$rtssPrevMode) | Out-Null }
    if ($null -ne $rtssPrevLimit) { Write-Host "RTSS restored: limit $rtssPrevLimit, SyncLimiter $rtssPrevMode" }
    Stop-Probe
}

Write-Host ''
& $Ctl analyze $Out
Write-Host ''
Write-Host "Results: $Out (summary.md, summary.csv, conditions.json)" -ForegroundColor Green
