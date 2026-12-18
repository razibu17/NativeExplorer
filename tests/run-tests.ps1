# Builds and runs the test benches: FileOpsTest (file operations) and ToolsTest (hashes, programs, archives).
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
# Two test programs, built and run at the same time.
$opt = "/nologo /std:c++20 /EHsc /utf-8 /W3 /O2 /MP /DFILEOPS_TEST /I`"$src`""
$libs = "user32.lib gdi32.lib shell32.lib shlwapi.lib ole32.lib oleaut32.lib uuid.lib comctl32.lib uxtheme.lib dwmapi.lib advapi32.lib mpr.lib"
$programs = [ordered]@{
    FileOpsTest = 'FileOps.cpp', 'ShellOps.cpp', 'Lang.cpp'
    ToolsTest   = 'Tools.cpp', 'Hash.cpp', 'Dialogs.cpp', 'Theme.cpp', 'ShellOps.cpp', 'Lang.cpp'
}
$builds = foreach ($name in $programs.Keys) {
    $exe = Join-Path $out "$name.exe"
    if (Test-Path $exe) { Remove-Item $exe -Force }  # a failed build must never run an old program
    $obj = Join-Path $out "obj-$name"
    New-Item -ItemType Directory $obj -Force | Out-Null
    $files = "`"$PSScriptRoot\$name.cpp`" " + (($programs[$name] | ForEach-Object { "`"$src\$_`"" }) -join ' ')
    $cmdFile = Join-Path $obj 'build.cmd'  # UTF-8 without BOM: the paths may contain any character
    [IO.File]::WriteAllText($cmdFile, "@chcp 65001 >nul`r`n@call `"$vcvars`" >nul 2>&1`r`n@cl $opt $files /Fo`"$obj\\`" /Fe`"$exe`" /link $libs`r`n")
    $log = Join-Path $obj 'build.log'
    $p = Start-Process cmd.exe -ArgumentList "/d /c `"$cmdFile`"" -PassThru -NoNewWindow -RedirectStandardOutput $log
    [pscustomobject]@{ Name = $name; Exe = $exe; Log = $log; Process = $p }
}
foreach ($b in $builds) {
    $b.Process.WaitForExit()
    Get-Content $b.Log -Encoding UTF8 | Select-String -Pattern "error|warning"
    if (-not (Test-Path $b.Exe)) { throw "Build failed: $($b.Name)" }
}

$id = [guid]::NewGuid().ToString("N").Substring(0, 8)
$other = $null
if ($OtherVolume) {
    $other = Join-Path $OtherVolume "__nativeexplorer_test_$id"
    New-Item -ItemType Directory $other | Out-Null
}
$runs = foreach ($name in $programs.Keys) {
    $work = Join-Path $out "run-$name-$id"
    New-Item -ItemType Directory $work | Out-Null
    $log = Join-Path $out "$name.log"
    $argList = "`"$work`"" + $(if ($other -and $name -eq 'FileOpsTest') { " `"$other`"" })
    $p = Start-Process (Join-Path $out "$name.exe") -ArgumentList $argList -PassThru -NoNewWindow -RedirectStandardOutput $log
    $null = $p.Handle  # keeps ExitCode readable
    [pscustomobject]@{ Name = $name; Work = $work; Log = $log; Process = $p }
}
$code = 0
try {
    foreach ($r in $runs) {
        $r.Process.WaitForExit()
        "=== $($r.Name)"
        Get-Content $r.Log -Encoding UTF8
        if ($r.Process.ExitCode -ne 0) { $code = 1; "$($r.Name): exit code $($r.Process.ExitCode)" }
    }
} finally {
    foreach ($r in $runs) { Remove-Item $r.Work -Recurse -Force -ErrorAction SilentlyContinue }
    if ($other) { Remove-Item $other -Recurse -Force -ErrorAction SilentlyContinue }
}
exit $code
