<#
  Builds Cadence with Visual Studio 2022 (Build Tools or any edition) + CMake + Ninja.

    powershell -ExecutionPolicy Bypass -File build.ps1              # Release x64 + x86, run tests
    powershell -ExecutionPolicy Bypass -File build.ps1 -Config Debug
    powershell -ExecutionPolicy Bypass -File build.ps1 -Arch x64 -NoTests
    powershell -ExecutionPolicy Bypass -File build.ps1 -Package     # also assemble dist\Cadence

  Output: build\<arch>-<config>\bin. -Package copies the release set into dist\Cadence.
#>
param(
    [ValidateSet('Release', 'Debug', 'RelWithDebInfo')][string]$Config = 'Release',
    [ValidateSet('all', 'x64', 'x86')][string]$Arch = 'all',
    [switch]$NoTests,
    [switch]$Sanitize,  # unit tests only, with AddressSanitizer (finds memory errors)
    [switch]$Package
)
$ErrorActionPreference = 'Stop'
$Root = $PSScriptRoot

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) { throw 'Visual Studio 2022 (or Build Tools) not found. See README "Building".' }
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'No Visual Studio instance with the C++ x64/x86 tools was found.' }

function Invoke-InDevShell([string]$arch, [string]$script) {
    # A fresh PowerShell per architecture: the dev shell environment cannot be switched in place.
    $cmd = @"
`$ErrorActionPreference = 'Stop'
Import-Module '$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll'
Enter-VsDevShell -VsInstallPath '$vs' -SkipAutomaticLocation -DevCmdArguments '-arch=$arch -host_arch=x64' | Out-Null
Set-Location '$Root'
$script
"@
    powershell -NoProfile -ExecutionPolicy Bypass -Command $cmd
    if ($LASTEXITCODE -ne 0) { throw "build failed for $arch (exit $LASTEXITCODE)" }
}

$arches = if ($Arch -eq 'all') { @('x64', 'x86') } else { @($Arch) }
foreach ($a in $arches) {
    $dir = "build\$a-$($Config.ToLower())$(if ($Sanitize) { '-asan' })"
    $extra = if ($a -eq 'x86') { '-DCADENCE_BUILD_GUI=OFF' } else { '' }
    $target = ''
    if ($Sanitize) { $extra = '-DCADENCE_SANITIZE=ON'; $target = '--target cadence_tests' }
    $test = if ($NoTests) { '' } else { "ctest --test-dir '$dir' --output-on-failure -R core; if (`$LASTEXITCODE) { exit `$LASTEXITCODE }" }
    Write-Host "== $a $Config ==" -ForegroundColor Cyan
    Invoke-InDevShell $a @"
cmake -S . -B '$dir' -G Ninja -DCMAKE_BUILD_TYPE=$Config $extra
if (`$LASTEXITCODE) { exit `$LASTEXITCODE }
cmake --build '$dir' $target
if (`$LASTEXITCODE) { exit `$LASTEXITCODE }
$test
"@
}

if ($Package) {
    # Update dist\Cadence in place: files can be in use (an open Cadence app, or the hook DLL
    # loaded in a running game until it exits). A locked file that is identical to the new build
    # is fine; a locked file that differs is reported instead of aborting the whole package.
    $dist = Join-Path $Root 'dist\Cadence'
    New-Item -ItemType Directory -Force $dist, (Join-Path $dist 'bench'), (Join-Path $dist 'docs') | Out-Null
    $b64 = "build\x64-$($Config.ToLower())\bin"
    $b32 = "build\x86-$($Config.ToLower())\bin"
    $items = @()
    foreach ($f in 'cadence.exe', 'cadence-classic.exe', 'cadencectl.exe', 'cadence64.dll', 'paceprobe.exe', 'rtssctl.exe') { $items += , @("$b64\$f", "$dist\$f") }
    foreach ($f in 'cadence32.dll', 'cadence-inject32.exe') { $items += , @("$b32\$f", "$dist\$f") }
    foreach ($f in 'RUN-BENCHMARK.bat', 'README.md') { $items += , @((Join-Path $Root $f), "$dist\$f") }
    Get-ChildItem (Join-Path $Root 'bench') -File | ForEach-Object { $items += , @($_.FullName, "$dist\bench\$($_.Name)") }
    Get-ChildItem (Join-Path $Root 'docs') -File | ForEach-Object { $items += , @($_.FullName, "$dist\docs\$($_.Name)") }
    $stale = @()
    foreach ($it in $items) {
        $src = $it[0]; $dst = $it[1]
        if (-not (Test-Path $src)) { continue }
        try { Copy-Item $src $dst -Force -ErrorAction Stop }
        catch {
            if ((Test-Path $dst) -and (Get-FileHash $src).Hash -eq (Get-FileHash $dst).Hash) { continue }  # in use but identical
            $stale += (Split-Path $dst -Leaf)
        }
    }
    if ($stale) { Write-Host "Packaged with stale files (in use, close the program using them and re-run -Package): $($stale -join ', ')" -ForegroundColor Yellow }
    else { Write-Host "Packaged: $dist" -ForegroundColor Green }
}
