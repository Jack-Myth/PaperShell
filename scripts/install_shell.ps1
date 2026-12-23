param(
    [string]$SourceExe = "",
    [string]$InstallPath = "C:\Windows\PaperShell.exe",
    [string]$BootSourceExe = "",
    [string]$BootInstallPath = "C:\Windows\PaperShellBoot.exe"
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
if (-not $SourceExe) {
    $SourceExe = Join-Path $root "build\Release\PaperShell.exe"
}
if (-not $BootSourceExe) {
    $BootSourceExe = Join-Path $root "build\Release\PaperShellBoot.exe"
}
if (-not (Test-Path $SourceExe)) {
    throw "PaperShell.exe not found at $SourceExe. Run scripts/build.ps1 first."
}
if (-not (Test-Path $BootSourceExe)) {
    throw "PaperShellBoot.exe not found at $BootSourceExe. Run scripts/build.ps1 first."
}

$needAdmin = ($InstallPath -like "$env:SystemRoot*") -or ($BootInstallPath -like "$env:SystemRoot*")
$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)

$escSrc     = $SourceExe.Replace("'", "''")
$escDst     = $InstallPath.Replace("'", "''")
$escBootSrc = $BootSourceExe.Replace("'", "''")
$escBootDst = $BootInstallPath.Replace("'", "''")

$logFile = Join-Path $env:TEMP "papershell_install.log"
$escLog = $logFile.Replace("'", "''")

$adminBody = @"
`$ErrorActionPreference = 'Stop'
Start-Transcript -Path '$escLog' -Force | Out-Null
try {

function Install-LockedFile([string]`$src, [string]`$dst) {
    `$old = "`$dst.old"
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
}

# 1. Copy PaperShell.exe and PaperShellBoot.exe
Write-Host 'Step 1: Copying binaries...'
Install-LockedFile '$escSrc' '$escDst'
Install-LockedFile '$escBootSrc' '$escBootDst'

# 2. Ensure local self-signed Code Signing certificate exists and is trusted
Write-Host 'Step 2: Ensuring code signing cert...'
`$subject = 'CN=PaperShell Local Code Signing'
`$cert = Get-ChildItem -Path Cert:\LocalMachine\My -CodeSigningCert -ErrorAction SilentlyContinue |
    Where-Object { `$_.Subject -eq `$subject -and `$_.NotAfter -gt (Get-Date).AddMonths(1) } |
    Sort-Object NotAfter -Descending |
    Select-Object -First 1

if (-not `$cert) {
    `$cert = New-SelfSignedCertificate -Type CodeSigningCert -Subject `$subject -CertStoreLocation Cert:\LocalMachine\My -HashAlgorithm SHA256 -NotAfter (Get-Date).AddYears(10)
}
Write-Host "Cert thumbprint: `$(`$cert.Thumbprint)"

function Ensure-CertInStore([System.Security.Cryptography.X509Certificates.X509Certificate2]`$c, [string]`$storeName) {
    `$store = New-Object System.Security.Cryptography.X509Certificates.X509Store(`$storeName, 'LocalMachine')
    `$store.Open('ReadWrite')
    try {
        `$exists = `$store.Certificates | Where-Object { `$_.Thumbprint -eq `$c.Thumbprint } | Select-Object -First 1
        if (-not `$exists) {
            `$pub = New-Object System.Security.Cryptography.X509Certificates.X509Certificate2(,[byte[]]`$c.RawData)
            `$store.Add(`$pub)
        }
    } finally {
        `$store.Close()
    }
}

Ensure-CertInStore `$cert 'Root'
Ensure-CertInStore `$cert 'TrustedPublisher'

# 3. Sign both binaries (required for uiAccess="true" on PaperShell.exe)
Write-Host 'Step 3: Signing binaries...'
`$sigMain = Set-AuthenticodeSignature -FilePath '$escDst' -Certificate `$cert -HashAlgorithm SHA256
Write-Host "Main sig: `$(`$sigMain.Status) | `$(`$sigMain.StatusMessage)"
if (`$sigMain.Status -ne 'Valid') {
    throw "PaperShell.exe signature verification failed: `$(`$sigMain.Status) - `$(`$sigMain.StatusMessage)"
}
`$sigBoot = Set-AuthenticodeSignature -FilePath '$escBootDst' -Certificate `$cert -HashAlgorithm SHA256
Write-Host "Boot sig: `$(`$sigBoot.Status) | `$(`$sigBoot.StatusMessage)"
if (`$sigBoot.Status -ne 'Valid') {
    throw "PaperShellBoot.exe signature verification failed: `$(`$sigBoot.Status) - `$(`$sigBoot.StatusMessage)"
}

# 4. Declare HandlesShellDesktopSwitchEvent=1 so userinit.exe waits for PaperShell
# to paint its first frame before switching away from the logon screen (eliminates gray flash).
Write-Host 'Step 4: Registering Winlogon\ShellPrograms entries...'
`$shellProgramsBase = 'HKLM:\Software\Microsoft\Windows NT\CurrentVersion\Winlogon\ShellPrograms'
foreach (`$exe in @('PaperShellBoot.exe', 'PaperShell.exe')) {
    `$key = Join-Path `$shellProgramsBase `$exe
    if (-not (Test-Path `$key)) {
        New-Item -Path `$key -Force | Out-Null
    }
    Set-ItemProperty -Path `$key -Name 'HandlesShellDesktopSwitchEvent' -Type DWord -Value 1
    Write-Host "Set HandlesShellDesktopSwitchEvent=1 under `$key"
}

} finally {
    Stop-Transcript | Out-Null
}
"@

if ($needAdmin -and -not $isAdmin) {
    if (Test-Path $logFile) { Remove-Item -LiteralPath $logFile -Force -ErrorAction SilentlyContinue }
    Write-Host "Requesting administrator permission to install, trust certificate, and sign PaperShell ..." -ForegroundColor Yellow
    $encoded = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($adminBody))
    $p = Start-Process powershell.exe -Verb RunAs -ArgumentList @("-NoProfile", "-ExecutionPolicy", "Bypass", "-EncodedCommand", $encoded) -Wait -PassThru
    if (Test-Path $logFile) {
        Get-Content $logFile | Write-Host
    }
    if ($p.ExitCode -ne 0 -or -not (Test-Path $InstallPath) -or -not (Test-Path $BootInstallPath)) {
        throw "Failed to install and sign PaperShell (exit code $($p.ExitCode))."
    }
} else {
    Invoke-Expression $adminBody
}

# Configure per-user Windows Shell (HKCU Winlogon\Shell) to point to the safe boot trampoline
$winlogonKey = "HKCU:\Software\Microsoft\Windows NT\CurrentVersion\Winlogon"
if (-not (Test-Path $winlogonKey)) {
    New-Item -Path $winlogonKey -Force | Out-Null
}
# Use bare filename when installed in %SystemRoot% so userinit.exe matches
# HKLM\...\Winlogon\ShellPrograms\PaperShellBoot.exe\HandlesShellDesktopSwitchEvent=1
# (userinit.exe passes the raw unstripped Shell registry string to RegGetValueW!).
$bootDir = Split-Path -Parent $BootInstallPath
$bootName = Split-Path -Leaf $BootInstallPath
$shellRegValue = if ($bootDir -ieq $env:SystemRoot) { $bootName } else { "`"$BootInstallPath`" --shell" }
Set-ItemProperty -Path $winlogonKey -Name "Shell" -Value $shellRegValue

Write-Host "Installed & signed PaperShell: $InstallPath" -ForegroundColor Green
Write-Host "Installed & signed Boot Launcher: $BootInstallPath" -ForegroundColor Green
Write-Host "Configured per-user Windows Shell (HKCU Winlogon\Shell): $shellRegValue" -ForegroundColor Green
Write-Host "Reboot or sign out & sign back in to launch PaperShell with UIAccess=1." -ForegroundColor Yellow
Write-Host "To restore Explorer at any time: run scripts\restore_explorer.ps1 (or press Ctrl+Alt+Shift+E)." -ForegroundColor Cyan
