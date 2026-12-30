<#
  Cadence frame-pacing benchmark.

  Runs paceprobe.exe (identical, seeded workload every run) under each limiter at each
  target rate and records PresentMon + paceprobe's own timing logs.

    Cadence     : fully automatic
    RTSS        : limit set automatically through RTSS's API; you pick the limiting
                  mode (Front edge / Async) in RTSS once per block when prompted
    framepacer  : no automation interface, so you set the FPS when prompted

  Usage (from the Cadence folder):
    powershell -ExecutionPolicy Bypass -File bench\bench.ps1
    ... -Fps 60,144 -Seconds 20 -Limiters cadence-balanced,rtss-front
#>
param(
    [string[]]$Fps = @('30', '40', '60', '90', '120', '144'),
    [int]$Seconds = 30,
    [int]$Warmup = 5,
    [string[]]$Limiters = @('cadence-balanced', 'cadence-front', 'cadence-latency', 'uncapped',
                            'rtss-front', 'rtss-async', 'framepacer'),
    [string]$ProbeArgs = '',
    [string]$PresentMon = '',
    [switch]$NoPrompt
)
$ErrorActionPreference = 'Stop'
# Accept "60,144" style lists (needed when relaunched elevated via -File).
$Fps = @($Fps | ForEach-Object { $_ -split ',' } | Where-Object { $_ } | ForEach-Object { [int]$_ })
$Limiters = @($Limiters | ForEach-Object { $_ -split ',' } | Where-Object { $_ } | ForEach-Object { $_.Trim() })
$Root = Split-Path -Parent $PSScriptRoot
$Bin = Join-Path $Root 'bin'
$Probe = Join-Path $Bin 'paceprobe.exe'
$Cadence = Join-Path $Bin 'cadence.exe'
$RtssCtl = Join-Path $Bin 'rtssctl.exe'

# ---------------------------------------------------------------- elevation
$id = [Security.Principal.WindowsIdentity]::GetCurrent()
$isAdmin = (New-Object Security.Principal.WindowsPrincipal $id).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin) {
    Write-Host 'PresentMon needs administrator rights. Relaunching elevated...' -ForegroundColor Yellow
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

function Pause-For([string]$msg) {
    Write-Host ''
    Write-Host $msg -ForegroundColor Cyan
    if (-not $NoPrompt) { [void](Read-Host 'Press Enter when ready') }
}

# ---------------------------------------------------------------- PresentMon
function Find-PresentMon {
    if ($PresentMon -and (Test-Path $PresentMon)) { return (Resolve-Path $PresentMon).Path }
    $local = Get-ChildItem (Join-Path $Root 'tools') -Filter 'PresentMon*.exe' -ErrorAction SilentlyContinue |
             Sort-Object Name -Descending | Select-Object -First 1
    if ($local) { return $local.FullName }
    $cmd = Get-Command PresentMon*.exe -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($cmd) { return $cmd.Source }
    return $null
}
$pm = Find-PresentMon
if (-not $pm) {
    $ver = '2.6.0'
    $url = "https://github.com/GameTechDev/PresentMon/releases/download/v$ver/PresentMon-$ver-x64.exe"
    Write-Host "PresentMon not found. Official download: $url" -ForegroundColor Yellow
    $ans = Read-Host 'Download it into .\tools now? [y/N]'
    if ($ans -match '^[yY]') {
        New-Item -ItemType Directory -Force (Join-Path $Root 'tools') | Out-Null
        $dest = Join-Path $Root "tools\PresentMon-$ver-x64.exe"
        try { Invoke-WebRequest -Uri $url -OutFile $dest -UseBasicParsing; $pm = $dest }
        catch { Write-Host "Download failed: $_" -ForegroundColor Red }
    }
    if (-not $pm) {
        Write-Host 'Get the console PresentMon .exe from https://github.com/GameTechDev/PresentMon/releases and put it in .\tools' -ForegroundColor Red
        exit 1
    }
}
Write-Host "PresentMon: $pm"

# ---------------------------------------------------------------- output + system info
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$Out = Join-Path $Root "results\$stamp"
New-Item -ItemType Directory -Force $Out | Out-Null
$gpu = Get-CimInstance Win32_VideoController | Select-Object Name, DriverVersion, CurrentRefreshRate, CurrentHorizontalResolution, CurrentVerticalResolution
$cpu = (Get-CimInstance Win32_Processor | Select-Object -First 1).Name
$os = Get-CimInstance Win32_OperatingSystem | Select-Object Caption, BuildNumber
$hags = (Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\GraphicsDrivers' -Name HwSchMode -ErrorAction SilentlyContinue).HwSchMode
$plan = (powercfg /getactivescheme) -join ' '
@{ gpu = $gpu; cpu = $cpu; os = $os; hags = $hags; power_plan = $plan; fps = $Fps; seconds = $Seconds;
   warmup = $Warmup; limiters = $Limiters; probe_args = $ProbeArgs; presentmon = $pm } |
    ConvertTo-Json -Depth 4 | Set-Content (Join-Path $Out 'sysinfo.json')

# ---------------------------------------------------------------- one run
function Stop-Probe { Get-Process paceprobe -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue }

function Invoke-Run([string]$limiter, [int]$fps) {
    $tag = "{0}_{1:D3}" -f $limiter, $fps
    $probeLog = Join-Path $Out "probe_$tag.csv"
    $pmCsv = Join-Path $Out "pm_$tag.csv"
    $total = $Warmup + $Seconds + 4
    $pargs = "--seconds $total --log `"$probeLog`" $ProbeArgs"
    Stop-Probe
    Write-Host ("  {0,-18} {1,3} fps  " -f $limiter, $fps) -NoNewline

    if ($limiter -like 'cadence-*') {
        $mode = $limiter.Substring(8)
        $p = Start-Process $Cadence -ArgumentList "run --fps $fps --mode $mode --wait -- `"$Probe`" $pargs" -PassThru -WindowStyle Hidden
    } else {
        $p = Start-Process $Probe -ArgumentList $pargs -PassThru
    }
    Start-Sleep -Seconds $Warmup
    & $pm --process_name paceprobe.exe --output_file $pmCsv --timed $Seconds --terminate_after_timed `
          --v1_metrics --qpc_time --no_console_stats --stop_existing_session --session_name CadenceBench | Out-Null
    $p | Wait-Process -Timeout ($total + 20) -ErrorAction SilentlyContinue
    Stop-Probe
    if (Test-Path $pmCsv) { $n = (Get-Content $pmCsv | Measure-Object -Line).Lines - 1; Write-Host "$n frames" -ForegroundColor Green }
    else { Write-Host 'no PresentMon data!' -ForegroundColor Red }
    Start-Sleep -Seconds 2
}

# ---------------------------------------------------------------- blocks
$cad = $Limiters | Where-Object { $_ -like 'cadence-*' -or $_ -eq 'uncapped' }
if ($cad) {
    Pause-For @"
CADENCE + UNCAPPED BLOCK
 - Exit RivaTuner Statistics Server (tray icon > Exit) and Afterburner overlays
 - Disable/exit framepacer
 - Don't touch the mouse/keyboard while paceprobe is on screen (Esc aborts a run)
"@
    foreach ($l in $cad) {
        if ($l -eq 'uncapped') { Invoke-Run 'uncapped' 0 }
        else { foreach ($f in $Fps) { Invoke-Run $l $f } }
    }
}

$rtss = $Limiters | Where-Object { $_ -like 'rtss-*' }
if ($rtss) {
    $prev = (& $RtssCtl get) 2>$null
    foreach ($l in $rtss) {
        $modeName = if ($l -eq 'rtss-front') { 'Front edge sync' } elseif ($l -eq 'rtss-back') { 'Back edge sync' } else { 'Async' }
        Pause-For @"
RTSS BLOCK ($l)
 - Start RivaTuner Statistics Server
 - RTSS > Setup > 'Framerate limiting mode' = $modeName ; leave the limit field alone
   (this script sets the limit through RTSS's API each run)
 - Make sure framepacer is disabled
"@
        foreach ($f in $Fps) {
            & $RtssCtl set $f | Out-Null
            if ($LASTEXITCODE -ne 0) { Pause-For "Could not set RTSS limit automatically. Set Global framerate limit to $f in RTSS." }
            Invoke-Run $l $f
        }
    }
    & $RtssCtl set ([int]($prev | Select-Object -First 1)) | Out-Null
    Write-Host "RTSS limit restored to $prev"
}

if ($Limiters -contains 'framepacer') {
    Pause-For @"
FRAMEPACER BLOCK
 - Exit RTSS (or at least make sure its limit is 0)
 - Start framepacer; target it at paceprobe.exe (or globally)
 You'll be asked to set the FPS before each run.
"@
    foreach ($f in $Fps) {
        Pause-For "Set framepacer to $f FPS"
        Invoke-Run 'framepacer' $f
    }
}

Write-Host ''
Write-Host "Done. Results: $Out" -ForegroundColor Green
Write-Host "Tell Claude the results are in, and it will analyze them." -ForegroundColor Green
