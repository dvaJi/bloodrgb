# Checks a package made by package.ps1: the hashes, the files and the version. -Sha256 is
# the one of SHA256SUMS.txt, which holds the others. With -Run it also starts the program,
# and with -Install it installs and removes it, which needs Windows but no build tools.
[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string]$Dir,
    [Parameter(Mandatory)] [string]$Version,
    [Parameter(Mandatory)] [string]$Sha256,
    [switch]$Run,
    [switch]$Install
)
$ErrorActionPreference = 'Stop'
$Dir = (Resolve-Path $Dir).Path
$name = "bloodrgb-$Version-windows-x64"
$setup = "bloodrgb-$Version-setup.exe"
$files = (Get-ChildItem $Dir -File | Sort-Object Name).Name -join ' '
if ($files -ne "$setup $name.zip SHA256SUMS.txt") { throw "Unexpected files in the package folder: $files" }
$hash = (Get-FileHash "$Dir/SHA256SUMS.txt" -Algorithm SHA256).Hash.ToLower()
if ($hash -ne $Sha256) { throw "SHA256SUMS.txt has SHA-256 $hash, but the build reported $Sha256." }
$real = foreach ($file in $setup, "$name.zip") { "$((Get-FileHash "$Dir/$file" -Algorithm SHA256).Hash.ToLower())  $file" }
if (((Get-Content "$Dir/SHA256SUMS.txt") -join ' ') -ne ($real -join ' ')) { throw 'SHA256SUMS.txt does not match.' }

$inside = 'bloodrgb.exe', 'LICENSE', 'README.txt', 'THIRD-PARTY-NOTICES.txt', 'vcruntime140.dll'
$archive = [IO.Compression.ZipFile]::OpenRead("$Dir/$name.zip")
try { $entries = ($archive.Entries.FullName | Sort-Object) -join ' ' } finally { $archive.Dispose() }
if ($entries -ne (($inside | ForEach-Object { "$name/$_" } | Sort-Object) -join ' ')) { throw "Unexpected files in the zip: $entries" }
Write-Output "ok - the files have the reported hashes and the zip has only the expected ones"

function Test-Program($exe) {
    # A windowed program: PowerShell waits for it and reads it only in a pipeline.
    $said = & $exe version | Out-String
    if ($LASTEXITCODE -ne 0 -or "$said" -notmatch "^bloodrgb $([regex]::Escape($Version)) ") { throw "'bloodrgb version' said '$said' (exit $LASTEXITCODE)." }
    $info = (Get-Item $exe).VersionInfo
    if ($info.ProductName -ne 'bloodrgb' -or "$($info.FileVersion)" -notmatch "^$([regex]::Escape($Version))(\.0)?$") { throw "The exe says it is '$($info.ProductName)' $($info.FileVersion)." }
}
function Invoke-Setup($exe, $more) {
    $p = Start-Process $exe -Wait -PassThru -ArgumentList (@('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART') + $more)
    if ($p.ExitCode -ne 0) { throw "$(Split-Path -Leaf $exe) failed ($($p.ExitCode))." }
}

$work = Join-Path ([IO.Path]::GetTempPath()) "bloodrgb-verify-$PID"
try {
    if ($Run) {
        [IO.Compression.ZipFile]::ExtractToDirectory("$Dir/$name.zip", $work)
        Test-Program "$work/$name/bloodrgb.exe"
        & "$work/$name/bloodrgb.exe" sysinfo | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "'bloodrgb sysinfo' failed ($LASTEXITCODE)." }
        Write-Output "ok - it runs and reports $Version"
    }
    if ($Install) {
        $app = "$work\installed"
        $entry = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\{6B5D5C0E-0C5B-4D7E-9A43-7B1D0D6F2A51}_is1'
        $link = Join-Path ([Environment]::GetFolderPath('Programs')) 'bloodrgb.lnk'
        if (Test-Path $entry) { throw 'bloodrgb is installed here. This test would remove it.' }
        Invoke-Setup "$Dir\$setup" "/DIR=`"$app`""
        $got = (Get-ChildItem $app -File | Where-Object Name -notlike 'unins*' | Sort-Object Name).Name -join ' '
        if ($got -ne (($inside | Sort-Object) -join ' ')) { throw "Unexpected installed files: $got" }
        Test-Program "$app\bloodrgb.exe"
        if (-not (Test-Path $link) -or (Get-ItemProperty $entry).DisplayVersion -ne $Version) { throw 'The Start menu or the list of apps is missing bloodrgb.' }
        # Again over the first one, as an update does.
        Invoke-Setup "$Dir\$setup" "/DIR=`"$app`""
        Invoke-Setup "$app\unins000.exe"
        # The uninstaller finishes from a copy of itself.
        for ($i = 0; $i -lt 50 -and (Test-Path $app); $i++) { Start-Sleep -Milliseconds 200 }
        if ((Test-Path $app) -or (Test-Path $link) -or (Test-Path $entry)) { throw 'Uninstalling left something behind.' }
        Write-Output 'ok - it installs, updates and uninstalls'
    }
} finally { if (Test-Path $work) { Remove-Item -Recurse -Force $work } }
