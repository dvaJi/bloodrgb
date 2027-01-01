# Installs the pinned Blood compiler and, on GitHub, puts it and clang on PATH.
# The archive's SHA-256 is checked before anything is unpacked. To move to a new
# Blood release, change both values below and the version in docs/development.md.
[CmdletBinding()]
param(
    [string]$Dest = (Join-Path ($env:RUNNER_TEMP ?? [IO.Path]::GetTempPath()) 'blood-toolchain'),
    [string]$Archive = '' # an already downloaded zip
)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$version = '0.0.28'
$sha256 = '096ab95093b94792736121437f43f5eed7a240d14030196c126db79dd1f6aa0b'

New-Item -ItemType Directory -Force $Dest | Out-Null
if (-not $Archive) {
    $Archive = Join-Path $Dest 'blood.zip'
    $url = "https://github.com/anomalyco/blood/releases/download/v$version/blood-$version-windows-x86_64.zip"
    Invoke-WebRequest $url -OutFile $Archive -MaximumRetryCount 3 -RetryIntervalSec 5
}
$actual = (Get-FileHash -LiteralPath $Archive -Algorithm SHA256).Hash
if ($actual -ne $sha256) { throw "Blood $version has SHA-256 $actual, expected $sha256." }

$root = Join-Path $Dest $version
if (Test-Path $root) { throw "$root already exists." }
[IO.Compression.ZipFile]::ExtractToDirectory($Archive, $root)
$blood = @(Get-ChildItem $root -Recurse -Filter blood.exe)
if ($blood.Count -ne 1) { throw "Expected one blood.exe in the archive, found $($blood.Count)." }
$bin = $blood[0].DirectoryName

# clang 19 is the first with #embed, which vendor/fonts_win.c uses.
$llvm = @("$env:ProgramFiles\LLVM\bin", (Split-Path ((Get-Command clang.exe -ErrorAction Ignore)?.Source ?? 'none\none'))) |
    Where-Object { $_ -and (Test-Path "$_\clang.exe") -and (Test-Path "$_\lld-link.exe") } | Select-Object -First 1
if (-not $llvm) { throw 'clang.exe and lld-link.exe were not found.' }
$banner = (& "$llvm\clang.exe" --version | Select-Object -First 1)
if ($banner -notmatch 'version (\d+)\.' -or [int]$Matches[1] -lt 19) { throw "clang 19 or newer is needed, found: $banner" }

if ($env:GITHUB_PATH) {
    $bin, $llvm | Add-Content $env:GITHUB_PATH
    "BLOOD_CC=$llvm\clang.exe" | Add-Content $env:GITHUB_ENV
}
& $blood[0].FullName --version
if ($LASTEXITCODE -ne 0) { throw "blood --version failed ($LASTEXITCODE)." }
Write-Output $banner
Write-Output "BLOOD_BIN=$bin"
