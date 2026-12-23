# Packages a release: renamed exe, zip (exe + LICENSE + README + third-party notices), SHA256SUMS.txt, SHA512SUMS.txt
# (sha256sum format: "<hash>  <file>") and release-notes.md with the checksums.
# Used by .github/workflows/release.yml; can also be run locally.
param(
    [Parameter(Mandatory)] [string]$Tag,      # e.g. v0.3
    [Parameter(Mandatory)] [string]$Exe,      # built NativeExplorer.exe
    [Parameter(Mandatory)] [string]$License,  # LICENSE file
    [Parameter(Mandatory)] [string]$Readme,   # README.md file
    [Parameter(Mandatory)] [string]$OutDir,
    [string]$Notices                          # THIRD-PARTY-NOTICES.md (tags before v0.4 have none)
)
$ErrorActionPreference = 'Stop'

if (Test-Path $OutDir) { Remove-Item -Recurse -Force $OutDir }
New-Item -ItemType Directory -Force $OutDir | Out-Null
$OutDir = (Resolve-Path $OutDir).Path

$base = "NativeExplorer-$Tag-x64"
$exeOut = Join-Path $OutDir "$base.exe"
Copy-Item $Exe $exeOut

# Zip: exe under its usual name, plus the license and the README.
$staging = Join-Path ([IO.Path]::GetTempPath()) ("ne-pkg-" + [Guid]::NewGuid())
New-Item -ItemType Directory $staging | Out-Null
try {
    Copy-Item $Exe (Join-Path $staging 'NativeExplorer.exe')
    Copy-Item $License (Join-Path $staging 'LICENSE.txt')
    Copy-Item $Readme (Join-Path $staging 'README.md')
    $notice = $Notices -and (Test-Path $Notices)
    if ($notice) { Copy-Item $Notices (Join-Path $staging 'THIRD-PARTY-NOTICES.md') }
    Compress-Archive -Path (Join-Path $staging '*') -DestinationPath (Join-Path $OutDir "$base.zip")
} finally {
    Remove-Item -Recurse -Force $staging
}

$files = @("$base.exe", "$base.zip")
$utf8 = New-Object System.Text.UTF8Encoding($false)
$hashes = @{}
foreach ($alg in 'SHA256', 'SHA512') {
    $lines = foreach ($f in $files) {
        $h = (Get-FileHash -Algorithm $alg (Join-Path $OutDir $f)).Hash.ToLowerInvariant()
        $hashes["$alg|$f"] = $h
        "$h  $f"
    }
    [IO.File]::WriteAllText((Join-Path $OutDir "${alg}SUMS.txt"), (($lines -join "`n") + "`n"), $utf8)
}

$version = $Tag.TrimStart('v')
$notes = @"
Native Explorer $version for Windows 10/11 x64. Single executable, no installer.
$(if ($notice) { "Browsing archives other than ``.rpa`` needs an installed 7-Zip. Contains bit7z (MPL-2.0); its source code is in ``third_party/bit7z`` of this repository." })

Built by GitHub Actions from tag ``$Tag``.

## Files

| File | Contents |
|---|---|
| ``$base.exe`` | the application |
| ``$base.zip`` | the application, ``LICENSE.txt``, ``README.md``$(if ($notice) { " and ``THIRD-PARTY-NOTICES.md``" }) |
| ``SHA256SUMS.txt``, ``SHA512SUMS.txt`` | checksums of the two files above |

## Checksums

| File | SHA256 |
|---|---|
$(($files | ForEach-Object { "| ``$_`` | ``$($hashes["SHA256|$_"])`` |" }) -join "`n")

| File | SHA512 |
|---|---|
$(($files | ForEach-Object { "| ``$_`` | ``$($hashes["SHA512|$_"])`` |" }) -join "`n")

## Verify the download

``````powershell
Get-FileHash .\$base.exe -Algorithm SHA256
Get-FileHash .\$base.exe -Algorithm SHA512
``````

The hash shown must be identical to the one above and in ``SHA256SUMS.txt`` / ``SHA512SUMS.txt``.
The executable is not code-signed, so Windows SmartScreen may show a warning on first start.
"@
[IO.File]::WriteAllText((Join-Path $OutDir 'release-notes.md'), $notes, $utf8)

Get-ChildItem $OutDir | Select-Object Name, Length | Format-Table -AutoSize | Out-String | Write-Host
