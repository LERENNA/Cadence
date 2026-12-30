<#
  Integration test: runs paceprobe (windowed) under each Cadence mode and records in-game
  telemetry with cadencectl. Application-side numbers only (no PresentMon, no admin).

    powershell -ExecutionPolicy Bypass -File tests\integration.ps1 [-Bin build\x64-release\bin] [-Fps 60]
#>
param(
    [string]$Bin = 'build\x64-release\bin',
    [double]$Fps = 60,
    [int]$Seconds = 8,
    [string]$Out = ''
)
$ErrorActionPreference = 'Stop'
$Bin = (Resolve-Path $Bin).Path
$ctl = Join-Path $Bin 'cadencectl.exe'
$probe = Join-Path $Bin 'paceprobe.exe'
if (-not $Out) { $Out = Join-Path $env:TEMP "cadence-it-$(Get-Date -Format yyyyMMdd-HHmmss)" }
New-Item -ItemType Directory -Force $Out | Out-Null
$fail = 0

function Stop-Probe { Get-Process paceprobe -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue }

function Run-Case([string]$name, [string[]]$ctlArgs, [string]$probeArgs = '', [scriptblock]$check) {
    Stop-Probe
    Write-Host "== $name" -ForegroundColor Cyan
    $life = $Seconds + 6
    & $ctl run @ctlArgs -- "$probe" --windowed --seconds $life $probeArgs | Out-Host
    Start-Sleep -Seconds 2
    $csv = Join-Path $Out "$name.csv"
    $txt = & $ctl record --seconds $Seconds --out $csv --name paceprobe.exe
    $txt | Out-Host
    $status = & $ctl status --name paceprobe.exe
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
Run-Case 'refresh'    @('--mode', 'refresh', '--fps', $Fps) '' { param($t, $s) $s -match 'refresh model: (locked|learning|unstable)' }
Run-Case 'd3d12-front' @('--mode', 'precision', '--placement', 'front', '--fps', $Fps) '--d3d12' $near

# Attach to an already running game + live mode change.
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

Write-Host ''
Write-Host "CSV files: $Out"
if ($fail) { Write-Host "$fail case(s) FAILED" -ForegroundColor Red; exit 1 }
Write-Host 'all integration cases passed' -ForegroundColor Green
