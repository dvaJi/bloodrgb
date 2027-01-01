# Unpacks the pinned Inno Setup, which makes the installer, and puts it on PATH on
# GitHub. Its SHA-256 is checked before it runs. It leaves nothing outside <Dest>.
[CmdletBinding()]
param([string]$Dest = (Join-Path ($env:RUNNER_TEMP ?? [IO.Path]::GetTempPath()) 'inno-setup'))
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$version = '7.1.1'
$sha256 = '8a5a6711c3766a6e5fb74f280ba0e3551e719ce94538d901fdbd1f8f9920b3f0'

if (Test-Path $Dest) { throw "$Dest already exists." }
New-Item -ItemType Directory $Dest | Out-Null
$setup = Join-Path $Dest 'setup.exe'
$tag = "is-$($version -replace '\.', '_')"
Invoke-WebRequest "https://github.com/jrsoftware/issrc/releases/download/$tag/innosetup-$version-x64.exe" -OutFile $setup -MaximumRetryCount 3 -RetryIntervalSec 5
$actual = (Get-FileHash -LiteralPath $setup -Algorithm SHA256).Hash
if ($actual -ne $sha256) { throw "Inno Setup $version has SHA-256 $actual, expected $sha256." }

$bin = Join-Path $Dest 'bin'
$run = Start-Process $setup -Wait -PassThru -ArgumentList '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', '/CURRENTUSER', '/PORTABLE=1', "/DIR=`"$bin`""
if ($run.ExitCode -ne 0) { throw "Inno Setup could not be unpacked ($($run.ExitCode))." }
if (-not (Test-Path "$bin/ISCC.exe")) { throw 'ISCC.exe is missing.' }
if ($env:GITHUB_PATH) { $bin | Add-Content $env:GITHUB_PATH }
Write-Output "INNO_BIN=$bin"
