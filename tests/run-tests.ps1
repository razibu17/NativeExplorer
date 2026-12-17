# Builds and runs the file operations test bench (FileOps / ShellOps / Lang).
# Usage: powershell -ExecutionPolicy Bypass -File tests\run-tests.ps1 [-OtherVolume E:\]
#   -OtherVolume: folder on another volume, to test copy/move between volumes.
# The tests create random files in %TEMP%, check their SHA-256 hashes, then clean up.
# Note: the Recycle Bin tests leave a few small test files in the Recycle Bin.
param([string]$OtherVolume = "")
$ErrorActionPreference = "Stop"
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$root = Split-Path $PSScriptRoot -Parent
$src = Join-Path $root "src"
$out = Join-Path $env:TEMP "NativeExplorerTests"
New-Item -ItemType Directory $out -Force | Out-Null

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
$vcvars = Join-Path $vs "VC\Auxiliary\Build\vcvars64.bat"
$exe = Join-Path $out "FileOpsTest.exe"
$cl = "cl /nologo /std:c++20 /EHsc /utf-8 /W3 /O2 /DFILEOPS_TEST /I`"$src`" `"$PSScriptRoot\FileOpsTest.cpp`" `"$src\FileOps.cpp`" `"$src\ShellOps.cpp`" `"$src\Lang.cpp`" /Fo`"$out\\`" /Fe`"$exe`""
cmd /c "`"$vcvars`" >nul 2>&1 && $cl" | Select-String -Pattern "error|warning"
if (-not (Test-Path $exe)) { throw "Build failed" }

$work = Join-Path $out ("run-" + [guid]::NewGuid().ToString("N").Substring(0, 8))
New-Item -ItemType Directory $work | Out-Null
$other = $null
if ($OtherVolume) {
    $other = Join-Path $OtherVolume ("__nativeexplorer_test_" + [guid]::NewGuid().ToString("N").Substring(0, 8))
    New-Item -ItemType Directory $other | Out-Null
}
try {
    if ($other) { & $exe $work $other } else { & $exe $work }
    $code = $LASTEXITCODE
} finally {
    Remove-Item $work -Recurse -Force -ErrorAction SilentlyContinue
    if ($other) { Remove-Item $other -Recurse -Force -ErrorAction SilentlyContinue }
}
exit $code
