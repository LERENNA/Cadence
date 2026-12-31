<#
  Integration test: runs paceprobe (windowed) under each Cadence mode and records in-game
  telemetry with cadencectl. Application-side numbers only (no PresentMon, no admin).

    powershell -ExecutionPolicy Bypass -File tests\integration.ps1 [-Bin build\x64-release\bin] [-Fps 60]
#>
param(
    [string]$Bin = 'build\x64-release\bin',
    [double]$Fps = 60,
    [int]$Seconds = 8,
    # Name for the test game. Use another one when an installed Cadence auto-attaches paceprobe.exe.
    [string]$ProbeName = 'paceprobe',
    [string]$Out = '',
    # Run only these cases, e.g. -Only front,vrr. Lets several runs share the work, each with its own -ProbeName.
    [string]$Only = ''
)
$ErrorActionPreference = 'Stop'
$Bin = (Resolve-Path $Bin).Path
$ctl = Join-Path $Bin 'cadencectl.exe'
if (-not $Out) { $Out = Join-Path $env:TEMP "cadence-it-$(Get-Date -Format yyyyMMdd-HHmmss)" }
New-Item -ItemType Directory -Force $Out | Out-Null
$probe = Join-Path $Bin 'paceprobe.exe'
if ($ProbeName -ne 'paceprobe') { $copy = Join-Path $Bin "$ProbeName.exe"; Copy-Item $probe $copy -Force; $probe = $copy }
$fail = 0
$ran = 0
$names = @($Only -split '[, ]+' -ne '')
function Wanted([string]$name) { $names.Count -eq 0 -or $names -contains $name }

function Stop-Probe { Get-Process $ProbeName -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $probe } | Stop-Process -Force -ErrorAction SilentlyContinue }

function Run-Case([string]$name, [string[]]$ctlArgs, [string]$probeArgs = '', [scriptblock]$check) {
    if (-not (Wanted $name)) { return }
    $script:ran++
    Stop-Probe
    Write-Host "== $name" -ForegroundColor Cyan
    $life = $Seconds + 6
    & $ctl run @ctlArgs -- "$probe" --windowed --seconds $life @($probeArgs -split ' ' -ne '') | Out-Host
    Start-Sleep -Seconds 2
    $csv = Join-Path $Out "$name.csv"
    $txt = & $ctl record --seconds $Seconds --out $csv --name "$ProbeName.exe"
    $txt | Out-Host
    $status = & $ctl status --name "$ProbeName.exe"
    $status | Out-Host
    if ($check) {
        $ok = & $check ($txt -join "`n") ($status -join "`n")
        if (-not $ok) { Write-Host "  FAIL $name" -ForegroundColor Red; $script:fail++ } else { Write-Host "  ok" -ForegroundColor Green }
    }
    Stop-Probe
}

function Avg([string]$t) { if ($t -match 'avg ([\d.]+) fps') { [double]$Matches[1] } else { -1 } }
function Within([string]$t) { if ($t -match 'within \+-0\.25 ms ([\d.]+)%') { [double]$Matches[1] } else { -1 } }
$near = { param($t, $s) [math]::Abs((Avg $t) - $Fps) -lt 0.05 -and (Within $t) -gt 98 }

Run-Case 'off'        @('--mode', 'off') '' { param($t, $s) (Avg $t) -gt $Fps }
Run-Case 'front'      @('--mode', 'precision', '--placement', 'front', '--fps', $Fps) '' $near
Run-Case 'predictive' @('--mode', 'precision', '--placement', 'predictive', '--fps', $Fps) '' $near
Run-Case 'back'       @('--mode', 'precision', '--placement', 'back', '--fps', $Fps) '' { param($t, $s) [math]::Abs((Avg $t) - $Fps) -lt 0.05 }
Run-Case 'baseline-sleep' @('--mode', 'precision', '--placement', 'front', '--wait', 'sleep', '--fps', $Fps) '' { param($t, $s) [math]::Abs((Avg $t) - $Fps) -lt 0.5 }
Run-Case 'vrr'        @('--mode', 'vrr', '--placement', 'predictive', '--headroom', 'auto') '' { param($t, $s) $s -match 'applied (\d+)' -and [double]$Matches[1] -gt 0 }
# A game that needs 22 ms per frame under a 60 FPS cap: the cap must drop to a rate it can hold.
Run-Case 'steady'     @('--mode', 'precision', '--placement', 'predictive', '--steady', '--fps', 60) '--cpu-ms 22 --jitter-ms 2' { param($t, $s) $s -match 'applied ([\d.]+)' -and [double]$Matches[1] -gt 35 -and [double]$Matches[1] -lt 46 }
# Limiter types that use the graphics driver. Without an NVIDIA card they run on Cadence's own timing.
Run-Case 'reflex'     @('--mode', 'reflex', '--fps', $Fps) '' $near
Run-Case 'reflex-game' @('--mode', 'reflex', '--fps', $Fps) '--reflex' { param($t, $s) [math]::Abs((Avg $t) - $Fps) -lt 0.5 }
Run-Case 'framegen'   @('--mode', 'framegen', '--fg', '2', '--fps', 120) '--fakegen 2' { param($t, $s) [math]::Abs((Avg $t) - 120) -lt 0.6 -and $s -match 'frame generation: 2x' }
Run-Case 'framegen-reflex' @('--mode', 'framegen', '--fg', '2', '--fps', 120) '--fakegen 2 --reflex --jitter-ms 0 --spike-ms 0' { param($t, $s) [math]::Abs((Avg $t) - 120) -lt 1 }
Run-Case 'refresh'    @('--mode', 'refresh', '--fps', $Fps) '' { param($t, $s) $s -match 'refresh model: (locked|learning|unstable)' }
Run-Case 'd3d12-front' @('--mode', 'precision', '--placement', 'front', '--fps', $Fps) '--d3d12' $near

# Attach to an already running game + live mode change.
if (Wanted 'attach') {
    $ran++
    Stop-Probe
    Write-Host '== attach + live set' -ForegroundColor Cyan
    $p = Start-Process $probe -ArgumentList "--windowed --seconds $($Seconds + 10)" -PassThru
    Start-Sleep -Seconds 2
    & $ctl attach --mode precision --placement front --fps $Fps --pid $p.Id | Out-Host
    Start-Sleep -Seconds 1
    & $ctl set --fps 45 --pid $p.Id | Out-Host
    $t = & $ctl record --seconds 4 --pid $p.Id
    $t | Out-Host
    if ([math]::Abs((Avg ($t -join "`n")) - 45) -gt 0.1) { Write-Host '  FAIL attach/set' -ForegroundColor Red; $fail++ } else { Write-Host '  ok' -ForegroundColor Green }
    Stop-Probe
}

Write-Host ''
Write-Host "CSV files: $Out"
if (-not $ran) { Write-Host "no case matches '$Only'" -ForegroundColor Red; exit 1 }
if ($fail) { Write-Host "$fail case(s) FAILED" -ForegroundColor Red; exit 1 }
Write-Host "$ran integration case(s) passed" -ForegroundColor Green
