# Per-user uninstaller for PlayZero. Removes the app, its registry entries and its shortcut.
$ErrorActionPreference = 'SilentlyContinue'
$dest = Join-Path $env:LOCALAPPDATA 'Programs\PlayZero'

Get-Process PlayZero -ErrorAction SilentlyContinue | ForEach-Object { $null = $_.CloseMainWindow() }
Start-Sleep -Milliseconds 500
Get-Process PlayZero -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
Start-Sleep -Milliseconds 250

$exe = Join-Path $dest 'PlayZero.exe'
if (Test-Path $exe) {
    Start-Process -FilePath $exe -ArgumentList '--unregister' -Wait -ErrorAction SilentlyContinue
}

$startMenuShortcut = Join-Path $env:APPDATA 'Microsoft\Windows\Start Menu\Programs\PlayZero.lnk'
if (Test-Path $startMenuShortcut) { Remove-Item $startMenuShortcut -Force }

Remove-Item 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\PlayZero' -Recurse -Force
Remove-Item 'HKCU:\Software\PlayZero' -Recurse -Force -ErrorAction SilentlyContinue

if (Test-Path $dest) {
    Remove-Item $dest -Recurse -Force -ErrorAction SilentlyContinue
}

Write-Host 'PlayZero has been removed.'
