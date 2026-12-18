# Opens an issue when the copy of bit7z in third_party/ is outdated or has a published vulnerability.
# Used by .github/workflows/check-bit7z.yml. Locally (needs gh), without opening anything:
#   pwsh .github/scripts/check-bit7z.ps1 -DryRun [-Version 4.0.10]
param(
    [string]$Repository,                                                             # owner/name that gets the issues
    [string]$Table = (Join-Path $PSScriptRoot '../../third_party/README.md'),
    [string]$Version,                                                                # replaces the version of the table
    [switch]$DryRun
)
$ErrorActionPreference = 'Stop'
$upstream = 'rikyoz/bit7z'
if (-not $DryRun -and -not $Repository) { throw 'Give -Repository or -DryRun' }

# Never returns a partial or failed answer: an error must not look like "nothing to report".
function Get-GitHub([string]$Path) {
    $json = gh api --paginate $Path
    if ($LASTEXITCODE -ne 0) { throw "GitHub API failed: $Path" }
    $json | ConvertFrom-Json
}

function ConvertTo-Version([string]$Text) {
    if ($Text -notmatch '^v?(\d{1,6})\.(\d{1,6})(?:\.(\d{1,6}))?$') { return $null }
    [version]::new([int]$Matches[1], [int]$Matches[2], [int]($Matches[3] ?? 0))
}

# Range such as "<= 4.0.11" or ">= 4.0.0, < 4.0.12". A range that cannot be read counts as affected.
function Test-Affected([version]$Current, [string]$Range) {
    foreach ($part in $Range -split ',') {
        if ($part.Trim() -notmatch '^(<=|>=|<|>|=)\s*(\S+)$') { return $true }
        $operator = $Matches[1]
        $limit = ConvertTo-Version $Matches[2]
        if (-not $limit) { return $true }
        $inside = switch ($operator) {
            '<'  { $Current -lt $limit }
            '<=' { $Current -le $limit }
            '>'  { $Current -gt $limit }
            '>=' { $Current -ge $limit }
            '='  { $Current -eq $limit }
        }
        if (-not $inside) { return $false }
    }
    $true
}

if (-not $Version) {
    $row = Get-Content $Table | Where-Object { $_ -match '^\| `bit7z` \|.*\| (\d+\.\d+\.\d+), commit ' }
    if (@($row).Count -ne 1) { throw "bit7z version not found in $Table" }
    $Version = [regex]::Match($row, '\| (\d+\.\d+\.\d+), commit ').Groups[1].Value
}
$current = ConvertTo-Version $Version
if (-not $current) { throw "Unreadable version: $Version" }

# Only checked values from bit7z go into the issues (numbers, identifiers), never its free text.
$issues = @()
$release = Get-GitHub "repos/$upstream/releases/latest"
$latest = ConvertTo-Version $release.tag_name
if (-not $latest) { throw 'Unreadable tag of the latest release' }
"bit7z in third_party: $current, latest release: $latest"
if ($latest -gt $current) {
    $issues += @{
        Title = "bit7z $latest is available"
        Body  = "``third_party/bit7z`` contains version $current.`n`nRelease: https://github.com/$upstream/releases/tag/$($release.tag_name)`n`n" +
                'How to update: see `third_party/README.md`. Then run the tests and publish a new version.'
    }
}

$advisories = @(Get-GitHub "repos/$upstream/security-advisories?per_page=100" | Where-Object { $_.state -eq 'published' })
"Published advisories: $($advisories.Count)"
foreach ($a in $advisories) {
    if ($a.ghsa_id -notmatch '^GHSA(-[0-9a-z]{4}){3}$') { throw 'Unreadable advisory identifier' }
    $ranges = @($a.vulnerabilities | ForEach-Object { $_.vulnerable_version_range })
    $affected = $ranges.Count -eq 0 -or @($ranges | Where-Object { Test-Affected $current $_ }).Count -gt 0
    "  $($a.ghsa_id): $(if ($affected) { 'AFFECTED' } else { 'not affected' })"
    if ($affected) {
        $severity = if ($a.severity -in 'low', 'medium', 'high', 'critical') { $a.severity } else { 'unknown' }
        $issues += @{
            Title = "Security: bit7z $current is affected by $($a.ghsa_id)"
            Body  = "Severity: $severity`n`nAdvisory: https://github.com/$upstream/security/advisories/$($a.ghsa_id)`n`n" +
                    'Check whether Native Explorer uses the affected function, then update bit7z (see `third_party/README.md`) and publish a new version.'
        }
    }
}

if ($issues.Count -eq 0) { 'Nothing to report'; return }
# One issue per subject, even after it is closed. Only issues opened by this workflow count.
$known = if ($DryRun) { @() } else {
    @(Get-GitHub "repos/$Repository/issues?state=all&creator=github-actions%5Bbot%5D&per_page=100" | ForEach-Object { $_.title })
}
foreach ($i in $issues) {
    if ($i.Title -in $known) { "Already reported: $($i.Title)"; continue }
    if ($DryRun) { "Would open: $($i.Title)"; continue }
    $i.Body | gh issue create --repo $Repository --title $i.Title --body-file -
    if ($LASTEXITCODE -ne 0) { throw "Could not open the issue: $($i.Title)" }
}
