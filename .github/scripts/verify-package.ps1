# Checks a package made by package.ps1: its hash, its files and its version. With
# -Run it also starts the program, which needs Windows but no build tools.
[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string]$Dir,
    [Parameter(Mandatory)] [string]$Version,
    [Parameter(Mandatory)] [string]$Sha256,
    [switch]$Run
)
$ErrorActionPreference = 'Stop'
$name = "bloodrgb-$Version-windows-x64"
$zip = Join-Path (Resolve-Path $Dir) "$name.zip"
$files = (Get-ChildItem $Dir -File | Sort-Object Name).Name -join ' '
if ($files -ne "$name.zip SHA256SUMS.txt") { throw "Unexpected files in the package folder: $files" }
$hash = (Get-FileHash $zip -Algorithm SHA256).Hash.ToLower()
if ($hash -ne $Sha256) { throw "$name.zip has SHA-256 $hash, but the build reported $Sha256." }
if ((Get-Content -Raw "$Dir/SHA256SUMS.txt").Trim() -ne "$hash  $name.zip") { throw 'SHA256SUMS.txt does not match.' }

$archive = [IO.Compression.ZipFile]::OpenRead($zip)
try { $entries = ($archive.Entries.FullName | Sort-Object) -join ' ' } finally { $archive.Dispose() }
$expected = ('bloodrgb.exe', 'PARITY.md', 'README.md', 'THIRD-PARTY-NOTICES.txt', 'vcruntime140.dll' | ForEach-Object { "$name/$_" } | Sort-Object) -join ' '
if ($entries -ne $expected) { throw "Unexpected files in the zip: $entries" }
Write-Output "ok - $name.zip has the reported hash and only the expected files"
if (-not $Run) { return }

$work = Join-Path ([IO.Path]::GetTempPath()) "bloodrgb-verify-$PID"
try {
    [IO.Compression.ZipFile]::ExtractToDirectory($zip, $work)
    $exe = "$work/$name/bloodrgb.exe"
    # A windowed program: PowerShell waits for it and reads it only in a pipeline.
    $said = & $exe version | Out-String
    if ($LASTEXITCODE -ne 0 -or "$said" -notmatch "^bloodrgb $([regex]::Escape($Version)) ") { throw "'bloodrgb version' said '$said' (exit $LASTEXITCODE)." }
    $info = (Get-Item $exe).VersionInfo
    if ($info.ProductName -ne 'bloodrgb' -or "$($info.FileVersion)" -notmatch "^$([regex]::Escape($Version))(\.0)?$") { throw "The exe says it is '$($info.ProductName)' $($info.FileVersion)." }
    & $exe sysinfo | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "'bloodrgb sysinfo' failed ($LASTEXITCODE)." }
    Write-Output "ok - it runs and reports $Version"
} finally { if (Test-Path $work) { Remove-Item -Recurse -Force $work } }
