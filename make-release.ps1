<#
  Builds the tester zip: dist\release\Cadence-<version>-win64.zip (+ .sha256.txt).

    powershell -ExecutionPolicy Bypass -File make-release.ps1            # uses existing Release builds
    powershell -ExecutionPolicy Bypass -File make-release.ps1 -Build     # build x64 + x86 first

  Contents: both apps, CLI, hook DLLs, 32-bit helper, TESTERS.md, third-party notices, and the
  user-facing docs. Benchmark tools (paceprobe, rtssctl, bench\) are left out.
#>
param([switch]$Build)
$ErrorActionPreference = 'Stop'
$Root = $PSScriptRoot
if ($Build) {
    powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $Root 'build.ps1') -Config Release
    if ($LASTEXITCODE) { throw 'build failed' }
}
$version = (Select-String -Path (Join-Path $Root 'CMakeLists.txt') -Pattern 'project\(Cadence VERSION ([\d.]+)').Matches[0].Groups[1].Value
$name = "Cadence-$version-win64"
$out = Join-Path $Root 'dist\release'
$stage = Join-Path $out $name
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
New-Item -ItemType Directory -Force $stage, (Join-Path $stage 'docs') | Out-Null

$b64 = Join-Path $Root 'build\x64-release\bin'
$b32 = Join-Path $Root 'build\x86-release\bin'
$files = @(
    @("$b64\cadence.exe", 'cadence.exe'), @("$b64\cadence-classic.exe", 'cadence-classic.exe'), @("$b64\cadencectl.exe", 'cadencectl.exe'),
    @("$b64\cadence64.dll", 'cadence64.dll'), @("$b32\cadence32.dll", 'cadence32.dll'),
    @("$b32\cadence-inject32.exe", 'cadence-inject32.exe'),
    @("$Root\LICENSE", 'LICENSE.txt'), @("$Root\release\TESTERS.md", 'TESTERS.md'), @("$Root\release\THIRD-PARTY-NOTICES.txt", 'THIRD-PARTY-NOTICES.txt'),
    @("$Root\docs\MODES.md", 'docs\MODES.md'), @("$Root\docs\LIMITATIONS.md", 'docs\LIMITATIONS.md')
)
foreach ($f in $files) {
    if (-not (Test-Path $f[0])) { throw "missing $($f[0]) - build first (-Build)" }
    Copy-Item $f[0] (Join-Path $stage $f[1])
}

$zip = Join-Path $out "$name.zip"
if (Test-Path $zip) { Remove-Item -Force $zip }
# .NET writer (standard '/' entry names; Windows PowerShell 5.1's Compress-Archive writes '\').
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
$zs = [IO.Compression.ZipFile]::Open($zip, [IO.Compression.ZipArchiveMode]::Create)
try {
    Get-ChildItem $stage -Recurse -File | ForEach-Object {
        $rel = $name + '/' + $_.FullName.Substring($stage.Length + 1).Replace('\', '/')
        [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zs, $_.FullName, $rel, [IO.Compression.CompressionLevel]::Optimal)
    }
} finally { $zs.Dispose() }
$hash = (Get-FileHash $zip -Algorithm SHA256).Hash
Set-Content -Encoding ascii -Path "$zip.sha256.txt" -Value "$hash  $name.zip"
Write-Host "Release: $zip" -ForegroundColor Green
Write-Host "SHA-256: $hash"
