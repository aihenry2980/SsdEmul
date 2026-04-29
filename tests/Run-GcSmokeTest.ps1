param(
    [switch]$SkipBuild
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

function Get-MSBuildPath {
    $candidates = @(
        'C:\Program Files\Microsoft Visual Studio\2022\Community\MSBuild\Current\Bin\MSBuild.exe',
        'C:\Program Files\Microsoft Visual Studio\2022\Professional\MSBuild\Current\Bin\MSBuild.exe',
        'C:\Program Files\Microsoft Visual Studio\2022\Enterprise\MSBuild\Current\Bin\MSBuild.exe',
        'C:\Program Files\Microsoft Visual Studio\18\Insiders\MSBuild\Current\Bin\MSBuild.exe'
    )

    foreach ($candidate in $candidates) {
        if (Test-Path -LiteralPath $candidate) {
            return $candidate
        }
    }

    throw 'MSBuild.exe not found. Install Visual Studio build tools or update tests/Run-GcSmokeTest.ps1.'
}

function Require-Match {
    param(
        [string]$Text,
        [string]$Pattern,
        [string]$Message
    )

    $match = [regex]::Match($Text, $Pattern, [System.Text.RegularExpressions.RegexOptions]::Multiline)
    if (-not $match.Success) {
        throw $Message
    }

    return $match
}

function Require-Count {
    param(
        [string]$Text,
        [string]$Pattern,
        [int]$Expected,
        [string]$Message
    )

    $matches = [regex]::Matches($Text, $Pattern, [System.Text.RegularExpressions.RegexOptions]::Multiline)
    if ($matches.Count -ne $Expected) {
        throw "$Message Expected=$Expected Actual=$($matches.Count)"
    }
}

$repoRoot = Split-Path -Parent $PSScriptRoot
$projectPath = Join-Path $repoRoot 'SsdEmul.vcxproj'
$exePath = Join-Path $repoRoot 'x64\Debug\SsdEmul.exe'

if (-not $SkipBuild) {
    $msbuild = Get-MSBuildPath
    & $msbuild $projectPath /p:Configuration=Debug /p:Platform=x64 | Out-Host
    if ($LASTEXITCODE -ne 0) {
        throw "Build failed with exit code $LASTEXITCODE"
    }
}

if (-not (Test-Path -LiteralPath $exePath)) {
    throw "Executable not found: $exePath"
}

# This workload is sized to force GC with a tiny geometry:
# - 2 blocks * 4 pages/block * 16 KiB/page => 8 total physical pages.
# - With 512-byte LBAs and explicit 4 KiB mapping, 8 LBAs = 1 logical page.
# - First write fills 4 physical pages.
# - Second write overwrites half the LBAs and creates 2 physical pages of invalid data.
# - Third write needs new pages while free space is below the GC watermark,
#   forcing relocation of the remaining live pages and block erase.
$commands = @"
write 0 128 0xA1
write 0 64 0xB2
write 128 64 0xC3
read 0 64
read 64 64
read 128 64
stats
"@

$output = $commands | & $exePath --mapping-kib 4 --nand tlc --channels 1 --luns 1 --blocks 2 --pages 4 --overprovision 0 2>&1
$outputText = ($output | Out-String).Trim()

if ($LASTEXITCODE -ne 0) {
    throw "SSD emulator exited with code $LASTEXITCODE.`n$outputText"
}

Require-Count -Text $outputText -Pattern '^LBA ([0-9]|[1-5][0-9]|6[0-3]) checksum=0x[0-9a-f]+ preview=b2 b2 b2 b2' -Expected 64 `
    -Message 'Expected readback pattern 0xB2 for LBAs 0-63 after overwrite.'
Require-Count -Text $outputText -Pattern '^LBA (6[4-9]|[7-9][0-9]|1[01][0-9]|12[0-7]) checksum=0x[0-9a-f]+ preview=a1 a1 a1 a1' -Expected 64 `
    -Message 'Expected preserved pattern 0xA1 for LBAs 64-127 after GC relocation.'
Require-Count -Text $outputText -Pattern '^LBA (12[8-9]|1[3-8][0-9]|19[01]) checksum=0x[0-9a-f]+ preview=c3 c3 c3 c3' -Expected 64 `
    -Message 'Expected new pattern 0xC3 for LBAs 128-191 after GC-triggering allocation.'

$gcRunsMatch = Require-Match -Text $outputText -Pattern 'gc runs\s*:\s*(\d+)' `
    -Message 'Could not find gc runs statistic in emulator output.'
$gcRuns = [int]$gcRunsMatch.Groups[1].Value
if ($gcRuns -lt 1) {
    throw "GC did not trigger. gc runs=$gcRuns"
}

$gcMovedMatch = Require-Match -Text $outputText -Pattern 'gc moved pages\s*:\s*(\d+)' `
    -Message 'Could not find gc moved pages statistic in emulator output.'
$gcMovedPages = [int]$gcMovedMatch.Groups[1].Value
if ($gcMovedPages -lt 1) {
    throw "GC did not relocate any valid pages. gc moved pages=$gcMovedPages"
}

$eraseMatch = Require-Match -Text $outputText -Pattern 'nand block erases\s*:\s*(\d+)' `
    -Message 'Could not find nand block erases statistic in emulator output.'
$nandBlockErases = [int]$eraseMatch.Groups[1].Value
if ($nandBlockErases -lt 1) {
    throw "GC did not erase any block. nand block erases=$nandBlockErases"
}

Write-Host 'GC smoke test passed.'
Write-Host "gc runs=$gcRuns gc moved pages=$gcMovedPages nand block erases=$nandBlockErases"
