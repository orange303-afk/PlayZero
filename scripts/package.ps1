# Packages the Release build into dist\PlayZero and dist\PlayZero-0.1.0-win64.zip.
# Usage: powershell -ExecutionPolicy Bypass -File scripts\package.ps1
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$release = Join-Path $root 'build\Release'
$dist = Join-Path $root 'dist\PlayZero'
$zipPath = Join-Path $root 'dist\PlayZero-0.1.0-win64.zip'

if (-not (Test-Path (Join-Path $release 'PlayZero.exe'))) { throw 'Run scripts\build.ps1 first.' }
if (Test-Path $dist) { Remove-Item $dist -Recurse -Force }
New-Item -ItemType Directory -Force -Path $dist | Out-Null

$files = @(
    'PlayZero.exe',
    'avcodec-62.dll',
    'avformat-62.dll',
    'avutil-60.dll',
    'swresample-6.dll',
    'FFmpeg-LICENSE.txt'
)
foreach ($file in $files) {
    Copy-Item (Join-Path $release $file) (Join-Path $dist $file) -Force
}
Copy-Item (Join-Path $root 'THIRD_PARTY_NOTICES.txt') (Join-Path $dist 'THIRD_PARTY_NOTICES.txt') -Force
Copy-Item (Join-Path $root 'packaging\install.ps1') $dist -Force
Copy-Item (Join-Path $root 'packaging\Uninstall.ps1') $dist -Force
Copy-Item (Join-Path $root 'packaging\Install.cmd') $dist -Force
Copy-Item (Join-Path $root 'packaging\Uninstall.cmd') $dist -Force
Copy-Item (Join-Path $root 'README.md') (Join-Path $dist 'README.md') -Force
Copy-Item (Join-Path $root 'TESTING.md') (Join-Path $dist 'TESTING.md') -Force

if (Test-Path $zipPath) { Remove-Item $zipPath -Force }
Compress-Archive -Path (Join-Path $dist '*') -DestinationPath $zipPath -CompressionLevel Optimal
Write-Host "Portable folder: $dist"
Write-Host "Archive: $zipPath"
