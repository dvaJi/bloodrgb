# Stops a release early when it could not be published: wrong branch, no release
# notes, or a version that is already tagged. A check only warns about the last two.
[CmdletBinding()]
param([Parameter(Mandatory)] [ValidateSet('check', 'stable')] [string]$Channel)
$ErrorActionPreference = 'Stop'
if ($env:GITHUB_REF -ne 'refs/heads/main') { throw "Releases run from main, not $env:GITHUB_REF." }
$version = & "$PSScriptRoot/version.ps1"
$problems = @()

$notes = "$PSScriptRoot/../../changelog/$version.md"
if (-not (Test-Path $notes) -or -not "$(Get-Content -Raw $notes)".Trim()) { $problems += "Add release notes in changelog/$version.md." }

$refs = gh api "repos/$env:GITHUB_REPOSITORY/git/matching-refs/tags/v$version" --jq '.[].ref'
if ($LASTEXITCODE -ne 0) { throw 'Could not read the tags.' }
if (@($refs) -contains "refs/tags/v$version") { $problems += "v$version is already released. Raise the version in package.blood and mcp.blood." }

if ($problems -and $Channel -eq 'stable') { throw ($problems -join ' ') }
$problems | ForEach-Object { Write-Output "::warning::$_" }
$line = "bloodrgb $version ($Channel) from $env:GITHUB_SHA"
Write-Output $line
if ($env:GITHUB_STEP_SUMMARY) { $line | Add-Content $env:GITHUB_STEP_SUMMARY }
