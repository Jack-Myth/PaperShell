param(
    [ValidateSet("Debug", "Release")]
    [string]$Config = "Release",
    [switch]$DisableCustomAltTab,
    [switch]$DisableCustomTaskView
)

$ErrorActionPreference = "Stop"

$vsWhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vsPath = & $vsWhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vsPath) {
    throw "Visual Studio with C++ tools not found."
}

$vcvars = Join-Path $vsPath "VC\Auxiliary\Build\vcvars64.bat"
$cmake = Join-Path $vsPath "Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
$ninja = Join-Path $vsPath "Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe"

$root = Split-Path -Parent $PSScriptRoot
$buildDir = Join-Path $root "build\$Config"

$altTabOpt = if ($DisableCustomAltTab) { "OFF" } else { "ON" }
$taskViewOpt = if ($DisableCustomTaskView) { "OFF" } else { "ON" }

$cmd = "set VSLANG=1033 && `"$vcvars`" && `"$cmake`" -S `"$root`" -B `"$buildDir`" -G Ninja -DCMAKE_MAKE_PROGRAM=`"$ninja`" -DCMAKE_BUILD_TYPE=$Config -DPAPERSHELL_ENABLE_CUSTOM_ALTTAB=$altTabOpt -DPAPERSHELL_ENABLE_CUSTOM_TASKVIEW=$taskViewOpt && `"$cmake`" --build `"$buildDir`" --clean-first"
cmd /c $cmd
if ($LASTEXITCODE -ne 0) {
    exit $LASTEXITCODE
}

Write-Host "Build succeeded: $(Join-Path $buildDir 'PaperShell.exe')" -ForegroundColor Green
