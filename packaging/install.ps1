# Per-user installer for PlayZero. No administrator rights required.
# Usage: powershell -ExecutionPolicy Bypass -File install.ps1 [-NoShortcuts] [-NoAssociations]
param(
    [switch]$NoShortcuts,
    [switch]$NoAssociations
)
$ErrorActionPreference = 'Stop'
$source = $PSScriptRoot
$dest = Join-Path $env:LOCALAPPDATA 'Programs\PlayZero'
$version = '0.1.0'

if (-not (Test-Path (Join-Path $source 'PlayZero.exe'))) {
    throw 'PlayZero.exe was not found next to install.ps1. Extract the whole archive before installing.'
}

Write-Host "Installing PlayZero $version to $dest ..."

# Ask a running instance to close, then make sure files are free for copying.
Get-Process PlayZero -ErrorAction SilentlyContinue | ForEach-Object {
    $null = $_.CloseMainWindow()
}
Start-Sleep -Milliseconds 500
Get-Process PlayZero -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
Start-Sleep -Milliseconds 250

New-Item -ItemType Directory -Force -Path $dest | Out-Null
$files = @(
    'PlayZero.exe',
    'avcodec-62.dll',
    'avformat-62.dll',
    'avutil-60.dll',
    'swresample-6.dll',
    'FFmpeg-LICENSE.txt',
    'THIRD_PARTY_NOTICES.txt',
    'README.md',
    'TESTING.md',
    'Uninstall.ps1',
    'Uninstall.cmd'
)
foreach ($file in $files) {
    $src = Join-Path $source $file
    if (Test-Path $src) { Copy-Item $src (Join-Path $dest $file) -Force }
}

# Start Menu shortcut (per-user).
if (-not $NoShortcuts) {
    try {
        $startMenu = Join-Path $env:APPDATA 'Microsoft\Windows\Start Menu\Programs'
        New-Item -ItemType Directory -Force -Path $startMenu | Out-Null
        $shell = New-Object -ComObject WScript.Shell
        $shortcut = $shell.CreateShortcut((Join-Path $startMenu 'PlayZero.lnk'))
        $shortcut.TargetPath = Join-Path $dest 'PlayZero.exe'
        $shortcut.WorkingDirectory = $dest
        $shortcut.IconLocation = (Join-Path $dest 'PlayZero.exe') + ',0'
        $shortcut.Description = 'PlayZero - minimal audio player'
        $shortcut.Save()
    } catch {
        Write-Warning "Could not create the Start Menu shortcut: $($_.Exception.Message)"
    }
}

# Register per-user capabilities (Open with / Default apps) for supported formats.
if (-not $NoAssociations) {
    try {
        $proc = Start-Process -FilePath (Join-Path $dest 'PlayZero.exe') -ArgumentList '--register-all' -Wait -PassThru
        if ($proc.ExitCode -ne 0) { Write-Warning 'Could not register file associations automatically.' }
    } catch {
        Write-Warning "Could not register file associations automatically: $($_.Exception.Message)"
    }
}

# Uninstall entry in Apps & features (per-user).
$uninstallKey = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\PlayZero'
New-Item -Path $uninstallKey -Force | Out-Null
Set-ItemProperty -Path $uninstallKey -Name 'DisplayName' -Value 'PlayZero'
Set-ItemProperty -Path $uninstallKey -Name 'DisplayVersion' -Value $version
Set-ItemProperty -Path $uninstallKey -Name 'Publisher' -Value 'Ilya Orange'
Set-ItemProperty -Path $uninstallKey -Name 'InstallLocation' -Value $dest
Set-ItemProperty -Path $uninstallKey -Name 'DisplayIcon' -Value ((Join-Path $dest 'PlayZero.exe') + ',0')
New-ItemProperty -Path $uninstallKey -Name 'NoModify' -Value 1 -PropertyType DWord -Force | Out-Null
New-ItemProperty -Path $uninstallKey -Name 'NoRepair' -Value 1 -PropertyType DWord -Force | Out-Null
Set-ItemProperty -Path $uninstallKey -Name 'UninstallString' -Value ('powershell.exe -NoProfile -ExecutionPolicy Bypass -File "' + (Join-Path $dest 'Uninstall.ps1') + '"')
$sizeKb = [int]((Get-ChildItem $dest -File | Measure-Object Length -Sum).Sum / 1KB)
New-ItemProperty -Path $uninstallKey -Name 'EstimatedSize' -Value $sizeKb -PropertyType DWord -Force | Out-Null

Write-Host ''
Write-Host 'PlayZero is installed.'
Write-Host "  App:        $(Join-Path $dest 'PlayZero.exe')"
Write-Host '  Start menu: PlayZero'
Write-Host ''
Write-Host 'To make PlayZero the default player: right-click its window -> Make default player,'
Write-Host 'or right-click -> File association to choose which formats PlayZero offers to open.'
