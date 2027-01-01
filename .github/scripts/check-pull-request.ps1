# Checks what a pull request says about its testing. CI runs the copy from the target
# branch, so a pull request cannot loosen its own check.
#   changes to hardware code   say "Hardware: tested" with proof, or "Hardware: untested"
#   changes to code            come with a test, or say why not
[CmdletBinding()]
param(
    [string]$Base,
    [string]$Head,
    [AllowEmptyString()] [string]$Body = $env:PR_BODY,
    [switch]$SelfTest
)
$ErrorActionPreference = 'Stop'

# The same sequence as proof_steps in hardware.blood.
function Get-ProofText([string]$Code) {
    [uint64]$h = 2166136261
    foreach ($c in $Code.ToLowerInvariant().Substring(0, 7).ToCharArray()) { $h = (($h -bxor [uint64][int]$c) * 16777619) -band 0xFFFFFFFFL }
    $names = 'RED', 'GREEN', 'BLUE', 'WHITE'
    $said = @('(dark)')
    [uint64]$last = 0
    for ($i = 0; $i -lt 8; $i++) {
        $h = (($h -bxor [uint64]$i) * 16777619) -band 0xFFFFFFFFL
        $pick = $h -shr 16
        $last = if ($i -eq 0) { $pick % 4 } else { ($last + 1 + $pick % 3) % 4 }
        $said += $names[$last]
    }
    $said -join ' '
}
if ((Get-ProofText '0123abc') -ne '(dark) RED GREEN BLUE RED GREEN BLUE GREEN RED') { throw 'Get-ProofText no longer matches hardware.blood.' }

$hardware = '^(vendor/(app|bus|nvbus|hid|serial|rawusb|rjs|winrt|native|providers)[^/]*\.[ch]|(hardware|hid|bus|smbus|nvbus|gpubus|serial|rawusb|netleds|gigabyte|sonix|g502|drivers|dynamic_lighting|outputs|engine|qjs|native|services_net|mdns)\.blood)$'
$safety = '^(hardware(_tests)?\.blood|vendor/(bus|nvbus)_win\.c|\.github/.*)$'
$code = '^([^/]+\.blood|vendor/[^/]+\.[ch])$'

# Returns what is wrong; adds what a reviewer should know to $Notes.
function Test-PullRequest([string[]]$Files, [string]$Text, [string[]]$Commits, [scriptblock]$ChangedSince, [Collections.Generic.List[string]]$Notes) {
    # Comments are the template's instructions, not answers.
    $Text = [regex]::Replace("$Text", '(?s)<!--.*?-->', '')
    $say = { param($Name) if ($Text -match "(?im)^[ \t]*$Name[ \t]*:[ \t]*(\S.*?)[ \t]*\r?$") { $Matches[1] } else { '' } }
    $wrong = @()

    if (@($Files -match $safety).Count) { $Notes.Add("**Changes safety limits or checks.** Read these line by line: $(@($Files -match $safety) -join ', ')") }
    if (@($Files -match $code -notmatch '_tests\.blood$').Count -and -not @($Files -match '_tests\.blood$').Count) {
        $why = & $say 'No tests because'
        if ($why) { $Notes.Add("No tests changed. Reason given: $why") }
        else { $wrong += 'Code changed but no *_tests.blood file did. Add a test that fails without the change, or a line "No tests because: <reason>".' }
    }
    if (-not @($Files -match $hardware).Count) { return $wrong }

    $claim = (& $say 'Hardware').ToLowerInvariant()
    if ($claim -eq 'untested') { $Notes.Add('**Not tested on real hardware.** That is allowed; nothing may be listed as tested.'); return $wrong }
    if ($claim -ne 'tested') { return $wrong + 'This changes code that talks to hardware. Write "Hardware: tested" (with Device, Code and Video) or "Hardware: untested". Both are fine; it has to be true.' }

    if (-not (& $say 'Device')) { $wrong += 'Device: write the exact model and its id, like "Rival 650 (1038:172b)".' }
    $video = & $say 'Video'
    if ($video -notmatch '^\S*https://\S+') { $wrong += 'Video: link a video of the device showing the colours of "bloodrgb prove".' }
    $tested = & $say 'Code'
    $commit = if ($tested -match '^[0-9a-fA-F]{7,40}$') { @($Commits | Where-Object { $_.StartsWith($tested, 'OrdinalIgnoreCase') })[0] }
    if (-not $commit) { return $wrong + 'Code: write the commit you tested. It must be a commit of this pull request.' }
    $since = @(@(& $ChangedSince $commit) -match $hardware)
    if ($since.Count) { $wrong += "Hardware code changed after the tested commit ($($since -join ', ')). Test the newest commit again." }
    $Notes.Add("**Says it was tested on $(& $say 'Device').** Watch the video ($video): it must show ``$(Get-ProofText $tested)``. This check cannot watch it for you.")
    $wrong
}

if ($SelfTest) {
    $id = '0123abcdef0123abcdef0123abcdef0123abcdef'
    $proof = "Hardware: tested`r`nDevice: Mouse (0001:0002)`r`nCode: 0123abc`r`nVideo: https://github.com/user-attachments/assets/1`r`n"
    $none = { @() }
    $cases = @(
        @('docs only', @('README.md'), '', $none, 0),
        @('code without tests', @('ui.blood'), '', $none, 1),
        @('code without tests, explained', @('ui.blood'), 'No tests because: only a label', $none, 0),
        @('code with tests', @('ui.blood', 'ui_tests.blood'), '', $none, 0),
        @('hardware, silent', @('hid.blood', 'io_tests.blood'), '', $none, 1),
        @('hardware, untested', @('hid.blood', 'io_tests.blood'), 'Hardware: untested', $none, 0),
        @('hardware, template left as is', @('hid.blood', 'io_tests.blood'), '<!-- Hardware: untested -->', $none, 1),
        @('hardware, proof', @('vendor/bus_win.c', 'io_tests.blood'), $proof, $none, 0),
        @('hardware, no video', @('hid.blood', 'io_tests.blood'), $proof.Replace('https://', ''), $none, 1),
        @('hardware, foreign commit', @('hid.blood', 'io_tests.blood'), $proof.Replace('0123abc', '9999999'), $none, 1),
        @('hardware, bare claim', @('hid.blood', 'io_tests.blood'), 'Hardware: tested', $none, 3),
        @('hardware, changed later', @('hid.blood', 'io_tests.blood'), $proof, { @('hid.blood') }, 1),
        @('hardware, only docs changed later', @('hid.blood', 'io_tests.blood'), $proof, { @('README.md') }, 0)
    )
    foreach ($c in $cases) {
        $got = @(Test-PullRequest $c[1] $c[2] @($id) $c[3] ([Collections.Generic.List[string]]::new()))
        if ($got.Count -ne $c[4]) { throw "Self-test '$($c[0])' found $($got.Count) problems, not $($c[4]): $($got -join ' | ')" }
    }
    Write-Output "ok - $($cases.Count) cases"
    return
}

$files = @(git diff --name-only "$Base...$Head")
if ($LASTEXITCODE) { throw 'git diff failed.' }
$commits = @(git rev-list "$Base..$Head")
if ($LASTEXITCODE) { throw 'git rev-list failed.' }
$notes = [Collections.Generic.List[string]]::new()
$wrong = @(Test-PullRequest $files $Body $commits { param($c) git diff --name-only $c $Head } $notes)
$out = @('## For the reviewer') + @($notes | ForEach-Object { "- $_" }) + @($wrong | ForEach-Object { "- :x: $_" })
if ($out.Count -eq 1) { $out += '- Nothing here talks to hardware.' }
if ($env:GITHUB_STEP_SUMMARY) { $out | Add-Content $env:GITHUB_STEP_SUMMARY }
$out | Write-Output
if ($wrong.Count) { throw "Edit the pull request's description: $($wrong -join ' ')" }
