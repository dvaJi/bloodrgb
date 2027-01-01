# Publishes a verified package as the GitHub release v<Version> of this commit. gh
# keeps the release a draft, without a tag, until every file is uploaded.
[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string]$Dir,
    [Parameter(Mandatory)] [string]$Version,
    [Parameter(Mandatory)] [string]$Sha256
)
$ErrorActionPreference = 'Stop'
& "$PSScriptRoot/verify-package.ps1" -Dir $Dir -Version $Version -Sha256 $Sha256
gh release create "v$Version" "$Dir/bloodrgb-$Version-setup.exe" "$Dir/bloodrgb-$Version-windows-x64.zip" "$Dir/SHA256SUMS.txt" `
    --repo $env:GITHUB_REPOSITORY --target $env:GITHUB_SHA --title "bloodrgb $Version" `
    --notes-file "$PSScriptRoot/../../changelog/$Version.md"
if ($LASTEXITCODE -ne 0) { throw "gh release create failed ($LASTEXITCODE)." }
