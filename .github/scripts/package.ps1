# Builds the release program and packs it: <Out>/bloodrgb-<version>-windows-x64.zip
# and <Out>/SHA256SUMS.txt. Needs blood.exe and LLVM on PATH, and Visual Studio.
[CmdletBinding()]
param([Parameter(Mandatory)] [string]$Out)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot/../..").Path
$version = & "$PSScriptRoot/version.ps1"
$name = "bloodrgb-$version-windows-x64"
if (Test-Path $Out) { throw "$Out already exists." }
$stage = Join-Path $Out $name
New-Item -ItemType Directory $stage | Out-Null
$Out = (Resolve-Path $Out).Path

Push-Location $root
try {
    blood build bloodrgb.main --release -o (Join-Path $stage 'bloodrgb.exe')
    if ($LASTEXITCODE -ne 0) { throw "The build failed ($LASTEXITCODE)." }
} finally { Pop-Location }
# Only the program ships; drop anything the linker left beside it.
Get-ChildItem $stage | Where-Object Name -ne 'bloodrgb.exe' | Remove-Item -Recurse

# A fresh Windows has no Visual C++ runtime, so its one DLL ships beside the program.
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$runtime = & $vswhere -latest -products '*' -find 'VC\Redist\MSVC\*\x64\Microsoft.VC*.CRT\vcruntime140.dll' | Select-Object -Last 1
if (-not $runtime) { throw 'vcruntime140.dll was not found in Visual Studio.' }
if ((Get-AuthenticodeSignature $runtime).Status -ne 'Valid') { throw "$runtime is not validly signed." }
Copy-Item $runtime $stage

# Every other DLL the program loads at start must be part of Windows.
$known = 'advapi32 bcrypt d3d12 dcomp dwmapi dwrite dxgi gdi32 hid imm32 kernel32 ole32 oleaut32 setupapi shell32 user32 vcruntime140 winhttp winmm ws2_32' -split ' '
$dump = llvm-objdump -p "$stage/bloodrgb.exe"
if ($LASTEXITCODE -ne 0) { throw "llvm-objdump failed ($LASTEXITCODE)." }
$needs = @($dump | Select-String 'DLL Name: (\S+)\.dll' | ForEach-Object { $_.Matches[0].Groups[1].Value.ToLower() } | Sort-Object -Unique)
$new = @($needs | Where-Object { $_ -notin $known -and $_ -notlike 'api-ms-win-*' })
if ($needs -notcontains 'kernel32') { throw 'Could not read which DLLs the program needs.' }
if ($new) { throw "The program now needs $($new -join ', '). If Windows includes it, add it to the list in package.ps1; if not, pack it." }

Copy-Item "$root/README.md", "$root/PARITY.md" $stage
$blood = Split-Path (Split-Path (Get-Command blood.exe).Source)
$notices = [ordered]@{
    'QuickJS-ng' = "$root/vendor/quickjs/LICENSE"
    'Anton' = "$root/vendor/fonts/anton-OFL.txt"
    'OpenMono' = "$root/vendor/fonts/OpenMono-OFL.txt"
    'Blood' = "$blood/LICENSE"
    'Blood: third-party notices' = "$blood/THIRD-PARTY-NOTICES.md"
    'Blood: Unicode data' = "$blood/UNICODE-LICENSE.txt"
}
$text = foreach ($part in $notices.GetEnumerator()) {
    '=' * 78; $part.Key; '=' * 78; ''; (Get-Content -Raw $part.Value).TrimEnd(); ''
}
$text | Set-Content "$stage/THIRD-PARTY-NOTICES.txt"

[IO.Compression.ZipFile]::CreateFromDirectory($stage, "$Out/$name.zip", 'Optimal', $true)
Remove-Item -Recurse $stage
$hash = (Get-FileHash "$Out/$name.zip" -Algorithm SHA256).Hash.ToLower()
"$hash  $name.zip" | Set-Content "$Out/SHA256SUMS.txt"
Write-Output "$name.zip $hash"
if ($env:GITHUB_OUTPUT) { "version=$version", "sha256=$hash" | Add-Content $env:GITHUB_OUTPUT }
