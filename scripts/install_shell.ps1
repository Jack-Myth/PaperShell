param(
    [string]$SourceExe = "",
    [string]$InstallPath = "C:\Windows\PaperShell.exe"
)

$ErrorActionPreference = "Stop"
if (-not $SourceExe) {
    $root = Split-Path -Parent $PSScriptRoot
    $SourceExe = Join-Path $root "build\Release\PaperShell.exe"
}
if (-not (Test-Path $SourceExe)) {
    throw "PaperShell.exe not found at $SourceExe. Run scripts/build.ps1 first."
}

# Copy standalone single-file exe to target path (elevating via UAC if writing into C:\Windows)
$targetDir = Split-Path -Parent $InstallPath
$needAdmin = ($InstallPath -like "$env:SystemRoot*")
$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)

# Helper command that safely replaces even a currently running PaperShell.exe by renaming it to .old first
$replaceScript = @"
`$ErrorActionPreference = 'Stop'
`$src = '$SourceExe'
`$dst = '$InstallPath'
`$old = '$InstallPath.old'
`$dir = Split-Path -Parent `$dst
if (-not (Test-Path `$dir)) { New-Item -ItemType Directory -Path `$dir -Force | Out-Null }
if (Test-Path `$old) { Remove-Item -LiteralPath `$old -Force -ErrorAction SilentlyContinue }
if (Test-Path `$dst) {
    try {
        Copy-Item -LiteralPath `$src -Destination `$dst -Force
    } catch {
        Move-Item -LiteralPath `$dst -Destination `$old -Force
        Copy-Item -LiteralPath `$src -Destination `$dst -Force
    }
} else {
    Copy-Item -LiteralPath `$src -Destination `$dst -Force
}
"@

if ($needAdmin -and -not $isAdmin) {
    Write-Host "Requesting administrator permission to install single-file exe to $InstallPath ..." -ForegroundColor Yellow
    $p = Start-Process powershell.exe -Verb RunAs -ArgumentList @("-NoProfile", "-ExecutionPolicy", "Bypass", "-Command", $replaceScript) -Wait -PassThru
    if ($p.ExitCode -ne 0 -or -not (Test-Path $InstallPath)) {
        throw "Failed to copy PaperShell.exe to $InstallPath (exit code $($p.ExitCode))."
    }
} else {
    Invoke-Expression $replaceScript
}

# Configure per-user Windows Shell (HKCU Winlogon\Shell) safely
$winlogonKey = "HKCU:\Software\Microsoft\Windows NT\CurrentVersion\Winlogon"
if (-not (Test-Path $winlogonKey)) {
    New-Item -Path $winlogonKey -Force | Out-Null
}
Set-ItemProperty -Path $winlogonKey -Name "Shell" -Value "`"$InstallPath`" --shell"

Write-Host "Installed single-file PaperShell to: $InstallPath" -ForegroundColor Green
Write-Host "Configured per-user Windows Shell (HKCU Winlogon\Shell): `"$InstallPath`" --shell" -ForegroundColor Green
Write-Host "Reboot or sign out & sign back in to launch PaperShell as your Windows Shell." -ForegroundColor Yellow
Write-Host "To restore Explorer at any time: run scripts\restore_explorer.ps1 (or press Ctrl+Alt+Shift+E)." -ForegroundColor Cyan
