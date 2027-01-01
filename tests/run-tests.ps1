# Builds and runs the test benches: FileOpsTest (file operations), ToolsTest (hashes, programs), ArchiveTest,
# SyncTest (folder synchronization, media columns, scripts), ListTest (sorting, search, date filter),
# RenameTest (batch rename), ViewTest (folder views, address bar, photo layout, menu messages),
# AnimationTest (animated WebP and GIF) and VideoTest.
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
# Test programs, built and run at the same time.
$opt = "/nologo /std:c++20 /EHsc /utf-8 /W3 /Od /MP /DFILEOPS_TEST /I`"$src`""
$libs = "user32.lib gdi32.lib shell32.lib shlwapi.lib ole32.lib oleaut32.lib uuid.lib comctl32.lib uxtheme.lib dwmapi.lib advapi32.lib mpr.lib propsys.lib windowscodecs.lib userenv.lib"
$programs = [ordered]@{
    FileOpsTest = 'FileOps.cpp', 'RenamePlan.cpp', 'ShellOps.cpp', 'DateFilter.cpp', 'Sorting.cpp', 'MediaInfo.cpp', 'Lang.cpp'
    ListTest    = 'IconLoader.cpp', 'ShellOps.cpp', 'DateFilter.cpp', 'Sorting.cpp', 'MediaInfo.cpp', 'Lang.cpp'
    ToolsTest   = 'Tools.cpp', 'UpdateCheck.cpp', 'Hash.cpp', 'Dialogs.cpp', 'Theme.cpp', 'ShellOps.cpp', 'DateFilter.cpp', 'Sorting.cpp', 'MediaInfo.cpp', 'Lang.cpp'
    SyncTest    = 'FolderSync.cpp', 'FileOps.cpp', 'RenamePlan.cpp', 'Tools.cpp', 'ShellOps.cpp', 'DateFilter.cpp', 'Sorting.cpp', 'MediaInfo.cpp', 'Lang.cpp'
    RenameTest  = 'RenamePlan.cpp', 'FileOps.cpp', 'ShellOps.cpp', 'DateFilter.cpp', 'Sorting.cpp', 'MediaInfo.cpp', 'Lang.cpp'
    ViewTest    = 'FolderViews.cpp', 'Breadcrumb.cpp', 'PhotoLayout.cpp', 'PictureLoader.cpp', 'MenuHost.cpp', 'HelperProcess.cpp', 'Theme.cpp', 'ShellOps.cpp', 'DateFilter.cpp', 'Sorting.cpp', 'MediaInfo.cpp', 'Lang.cpp'
    AnimationTest = 'Animation.cpp', 'VideoSource.cpp', 'PictureLoader.cpp', 'ShellOps.cpp', 'DateFilter.cpp', 'Sorting.cpp', 'MediaInfo.cpp', 'Lang.cpp'
    VideoTest   = 'VideoPlayer.cpp', 'SilentVideo.cpp', 'VideoSource.cpp', 'Animation.cpp', 'PictureLoader.cpp', 'ShellOps.cpp', 'DateFilter.cpp', 'Sorting.cpp', 'MediaInfo.cpp', 'Lang.cpp'
    ArchiveTest = 'Archive.cpp', 'RpaArchive.cpp', 'ArchiveHost.cpp', 'PictureLoader.cpp', 'SevenZipReader.cpp', 'HelperProcess.cpp', 'ArchiveJobs.cpp', 'FileOps.cpp', 'RenamePlan.cpp', 'Tools.cpp', 'Hash.cpp', 'Dialogs.cpp', 'Theme.cpp', 'ShellOps.cpp', 'DateFilter.cpp', 'Sorting.cpp', 'MediaInfo.cpp', 'Lang.cpp'
}
# For ViewTest: a picture taken with the camera held upright (EXIF orientation 6).
Add-Type -AssemblyName System.Drawing
$env:NE_TEST_TURNED = Join-Path $out 'turned.jpg'
$picture = New-Object System.Drawing.Bitmap 60, 40
$tag = [Runtime.Serialization.FormatterServices]::GetUninitializedObject([System.Drawing.Imaging.PropertyItem])
$tag.Id = 0x112; $tag.Type = 3; $tag.Len = 2; $tag.Value = [byte[]](6, 0)
$picture.SetPropertyItem($tag)
$picture.Save($env:NE_TEST_TURNED, [System.Drawing.Imaging.ImageFormat]::Jpeg)
$picture.Dispose()

$builds = foreach ($name in $programs.Keys) {
    $exe = Join-Path $out "$name.exe"
    if (Test-Path $exe) { Remove-Item $exe -Force }  # a failed build must never run an old program
    $obj = Join-Path $out "obj-$name"
    New-Item -ItemType Directory $obj -Force | Out-Null
    $files = "`"$PSScriptRoot\$name.cpp`" " + (($programs[$name] | ForEach-Object { "`"$src\$_`"" }) -join ' ')
    $before = ''
    $extra = ''
    $extraLibs = ''
    if ($name -eq 'ArchiveTest') {
        # bit7z is compiled separately, with its own definitions and without its warnings.
        $bit7z = Join-Path $root 'third_party\bit7z'
        $zipInc = "/I`"$bit7z\include`" /I`"$root\third_party\7zip\CPP`""
        $lib = Join-Path $obj 'bit7z.lib'
        New-Item -ItemType Directory "$obj\bit7z" -Force | Out-Null
        $newest = (Get-ChildItem (Join-Path $root 'third_party') -Recurse -File | Measure-Object LastWriteTime -Maximum).Maximum
        $before = if ((Test-Path $lib) -and (Get-Item $lib).LastWriteTime -gt $newest) { '' } else { "@cl /nologo /c /w /std:c++20 /EHsc /utf-8 /O2 /MP /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN /DNOMINMAX /DBIT7Z_USE_NATIVE_STRING " +
            "$zipInc /I`"$bit7z\include\bit7z`" /I`"$bit7z\src`" `"$bit7z\src\*.cpp`" `"$bit7z\src\internal\*.cpp`" /Fo`"$obj\bit7z\\`"`r`n" +
            "@lib /nologo /out:`"$lib`" `"$obj\bit7z\*.obj`"`r`n" }
        $extra = "/DBIT7Z_USE_NATIVE_STRING $zipInc"
        # DLLs loaded on demand, as in the application: some of them cannot start in the sandbox of the reader.
        $delayed = ('comctl32', 'dwmapi', 'uxtheme', 'mpr', 'bcrypt', 'winhttp', 'version', 'propsys', 'userenv', 'windowscodecs', 'ws2_32' | ForEach-Object { "/DELAYLOAD:$_.dll" }) -join ' '
        $extraLibs = "`"$lib`" delayimp.lib $delayed /IGNORE:4199"
    }
    $cmdFile = Join-Path $obj 'build.cmd'  # UTF-8 without BOM: the paths may contain any character
    [IO.File]::WriteAllText($cmdFile, "@chcp 65001 >nul`r`n@call `"$vcvars`" >nul 2>&1`r`n$before@cl $opt $extra $files /Fo`"$obj\\`" /Fe`"$exe`" /link $libs $extraLibs`r`n")
    $log = Join-Path $obj 'build.log'
    $p = Start-Process cmd.exe -ArgumentList "/d /c `"$cmdFile`"" -PassThru -NoNewWindow -RedirectStandardOutput $log
    [pscustomobject]@{ Name = $name; Exe = $exe; Log = $log; Process = $p }
}
foreach ($b in $builds) {
    $b.Process.WaitForExit()
    Get-Content $b.Log -Encoding UTF8 | Select-String -Pattern "(error|warning) [A-Z]+[0-9]+"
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
    # Current folder of the test: never the one this script is started from, which may hold files of the user.
    $current = Join-Path $out "cwd-$name-$id"
    New-Item -ItemType Directory $current | Out-Null
    Set-Content (Join-Path $current 'keep.txt') 'keep'
    $log = Join-Path $out "$name.log"
    $argList = "`"$work`"" + $(if ($other -and $name -eq 'FileOpsTest') { " `"$other`"" })
    $p = Start-Process (Join-Path $out "$name.exe") -ArgumentList $argList -WorkingDirectory $current -PassThru -NoNewWindow -RedirectStandardOutput $log
    $null = $p.Handle  # keeps ExitCode readable
    [pscustomobject]@{ Name = $name; Work = $work; Current = $current; Log = $log; Process = $p }
}
$code = 0
try {
    foreach ($r in $runs) {
        $r.Process.WaitForExit()
        "=== $($r.Name)"
        Get-Content $r.Log -Encoding UTF8
        if (-not (Test-Path (Join-Path $r.Current 'keep.txt'))) { $code = 1; "$($r.Name): deleted files of the current folder" }
        if ($r.Process.ExitCode -ne 0) { $code = 1; "$($r.Name): exit code $($r.Process.ExitCode)" }
    }
} finally {
    foreach ($r in $runs) { Remove-Item $r.Work, $r.Current -Recurse -Force -ErrorAction SilentlyContinue }
    if ($other) { Remove-Item $other -Recurse -Force -ErrorAction SilentlyContinue }
}
exit $code
