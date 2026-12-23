$ErrorActionPreference = "Stop"

$winlogonKey = "HKCU:\Software\Microsoft\Windows NT\CurrentVersion\Winlogon"
if (Test-Path $winlogonKey) {
    Remove-ItemProperty -Path $winlogonKey -Name "Shell" -ErrorAction SilentlyContinue
}

Write-Host "Restored default Windows Explorer shell setting (HKCU Winlogon\Shell removed)." -ForegroundColor Green

$explorer = Get-Process explorer -ErrorAction SilentlyContinue
if (-not $explorer) {
    Start-Process "explorer.exe"
    Write-Host "Started explorer.exe." -ForegroundColor Cyan
}
