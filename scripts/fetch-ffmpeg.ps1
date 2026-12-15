# Downloads the FFmpeg shared development package used by PlayZero.
# Usage: powershell -ExecutionPolicy Bypass -File scripts\fetch-ffmpeg.ps1
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$third = Join-Path $root 'third_party'
New-Item -ItemType Directory -Force -Path $third | Out-Null

$existing = Get-ChildItem $third -Directory -Filter 'ffmpeg-*' -ErrorAction SilentlyContinue |
    Where-Object { Test-Path (Join-Path $_.FullName 'include\libavformat\avformat.h') } |
    Select-Object -First 1
if ($existing) {
    Write-Host "FFmpeg already present: $($existing.FullName)"
    exit 0
}

$assetName = 'ffmpeg-n8.1-latest-win64-lgpl-shared-8.1.zip'
Write-Host 'Resolving the latest BtbN FFmpeg build...'
$release = Invoke-RestMethod 'https://api.github.com/repos/BtbN/FFmpeg-Builds/releases/latest' -Headers @{ 'User-Agent' = 'PlayZero-build' }
$asset = $release.assets | Where-Object { $_.name -eq $assetName } | Select-Object -First 1
if (-not $asset) { throw "Asset $assetName not found in the latest FFmpeg-Builds release." }

$zip = Join-Path $third 'ffmpeg.zip'
Write-Host "Downloading $($asset.name)..."
& curl.exe -L --fail --retry 3 -o $zip $asset.browser_download_url
if ($LASTEXITCODE -ne 0) { throw 'Failed to download FFmpeg.' }

Write-Host 'Extracting...'
& tar.exe -xf $zip -C $third
if ($LASTEXITCODE -ne 0) { throw 'Failed to extract FFmpeg archive.' }
Get-ChildItem $third -Directory -Filter 'ffmpeg-*' | Select-Object -ExpandProperty FullName
