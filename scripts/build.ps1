# Builds PlayZero (Release, x64). Requires CMake and Visual Studio 2022 C++ tools.
# Usage: powershell -ExecutionPolicy Bypass -File scripts\build.ps1
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Push-Location $root
try {
    $ffmpeg = Get-ChildItem (Join-Path $root 'third_party') -Directory -Filter 'ffmpeg-*' -ErrorAction SilentlyContinue |
        Where-Object { Test-Path (Join-Path $_.FullName 'include\libavformat\avformat.h') } |
        Select-Object -First 1
    if (-not $ffmpeg) {
        & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $root 'scripts\fetch-ffmpeg.ps1')
        if ($LASTEXITCODE -ne 0) { throw 'Failed to fetch FFmpeg.' }
    }
    & cmake -S . -B build -G 'Visual Studio 17 2022' -A x64
    if ($LASTEXITCODE -ne 0) { throw 'CMake configure failed.' }
    & cmake --build build --config Release --parallel
    if ($LASTEXITCODE -ne 0) { throw 'Build failed.' }
    Write-Host ''
    Write-Host "Build ready: $root\build\Release\PlayZero.exe"
}
finally {
    Pop-Location
}
