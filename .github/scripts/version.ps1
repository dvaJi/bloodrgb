# Prints the version in package.blood, after checking that the program reports the
# same one (APP_VERSION in mcp.blood).
$ErrorActionPreference = 'Stop'
$root = Resolve-Path "$PSScriptRoot/../.."
function Read-Version([string]$File, [string]$Pattern) {
    $found = [regex]::Matches((Get-Content -Raw "$root/$File"), $Pattern)
    if ($found.Count -ne 1) { throw "Expected one version in $File, found $($found.Count)." }
    $found[0].Groups[1].Value
}
$package = Read-Version 'package.blood' '(?m)^    version: "([^"]*)"'
$program = Read-Version 'mcp.blood' 'APP_VERSION: str = "([^"]*)"'
if ($package -notmatch '^\d+\.\d+\.\d+$') { throw "The version must look like 1.2.3, not '$package'." }
if ($package -ne $program) { throw "package.blood says $package but mcp.blood says $program." }
$package
