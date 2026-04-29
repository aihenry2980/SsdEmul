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

    throw 'MSBuild.exe not found. Install Visual Studio build tools or update tests/Run-SequentialRandomReadPreset.ps1.'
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

function Require-Equal {
    param(
        $Actual,
        $Expected,
        [string]$Message
    )

    if ($Actual -ne $Expected) {
        throw "$Message Expected=$Expected Actual=$Actual"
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

$lbasPerWriteChunk = 32      # 16 KiB mapping / 512-byte LBA
$totalRangeLbas = 0x1000     # Covers LBA 0 through 0x0FFF
$readSeed = 0x5EED
$rng = [System.Random]::new($readSeed)

$readBands = @(
    @{ Name = 'lt4k'; MinLbas = 1;  MaxLbas = 7;  Iterations = 5 },
    @{ Name = '4k_to_8k'; MinLbas = 8;  MaxLbas = 16; Iterations = 5 },
    @{ Name = 'gt8k'; MinLbas = 17; MaxLbas = 40; Iterations = 5 }
)

$expectedBytes = New-Object byte[] $totalRangeLbas
$writeCommands = New-Object System.Collections.Generic.List[string]
$readCommands = New-Object System.Collections.Generic.List[string]
$readPlans = New-Object System.Collections.Generic.List[pscustomobject]

for ($slba = 0; $slba -lt $totalRangeLbas; $slba += $lbasPerWriteChunk) {
    $chunkIndex = [int]($slba / $lbasPerWriteChunk)
    $lbaCount = [Math]::Min($lbasPerWriteChunk, $totalRangeLbas - $slba)
    $patternByte = [byte](($chunkIndex * 37 + 0x11) % 256)
    $patternToken = ('0x{0:X2}' -f $patternByte)

    $writeCommands.Add("write $slba $lbaCount $patternToken")
    for ($offset = 0; $offset -lt $lbaCount; ++$offset) {
        $expectedBytes[$slba + $offset] = $patternByte
    }
}

foreach ($band in $readBands) {
    for ($iteration = 0; $iteration -lt $band.Iterations; ++$iteration) {
        $lbaCount = $rng.Next($band.MinLbas, $band.MaxLbas + 1)
        $slba = $rng.Next(0, $totalRangeLbas - $lbaCount + 1)

        $readCommands.Add("read $slba $lbaCount")
        $readPlans.Add([pscustomobject]@{
            Band = $band.Name
            Slba = $slba
            LbaCount = $lbaCount
        })
    }
}

$allCommands = New-Object System.Collections.Generic.List[string]
$allCommands.Add('identify')
foreach ($command in $writeCommands) {
    $allCommands.Add($command)
}
foreach ($command in $readCommands) {
    $allCommands.Add($command)
}
$allCommands.Add('stats')

$output = ($allCommands -join [Environment]::NewLine) | & $exePath 2>&1
$outputText = ($output | Out-String).Trim()

if ($LASTEXITCODE -ne 0) {
    throw "SSD emulator exited with code $LASTEXITCODE.`n$outputText"
}

$null = Require-Match -Text $outputText -Pattern 'namespace lba size\s*:\s*512 B' `
    -Message 'Preset test did not run with the default 512-byte LBA size.'
$null = Require-Match -Text $outputText -Pattern 'mapping page size\s*:\s*16384 B' `
    -Message 'Preset test did not run with the default 16 KiB FTL mapping size.'

$readLineMatches = [regex]::Matches(
    $outputText,
    '^LBA (\d+) checksum=0x[0-9a-f]+ preview=([0-9a-f]{2}) ([0-9a-f]{2}) ([0-9a-f]{2}) ([0-9a-f]{2})',
    [System.Text.RegularExpressions.RegexOptions]::Multiline)

$expectedReadLineCount = 0
foreach ($plan in $readPlans) {
    $expectedReadLineCount += $plan.LbaCount
}

Require-Equal -Actual $readLineMatches.Count -Expected $expectedReadLineCount `
    -Message 'Unexpected number of LBA lines returned by the preset random reads.'

foreach ($match in $readLineMatches) {
    $lba = [int]$match.Groups[1].Value
    if ($lba -lt 0 -or $lba -ge $totalRangeLbas) {
        throw "Read returned an out-of-range LBA: $lba"
    }

    $expectedHex = ('{0:x2}' -f $expectedBytes[$lba])
    for ($groupIndex = 2; $groupIndex -le 5; ++$groupIndex) {
        $previewHex = $match.Groups[$groupIndex].Value.ToLowerInvariant()
        if ($previewHex -ne $expectedHex) {
            throw "LBA $lba returned unexpected data. Expected leading byte $expectedHex, got $previewHex"
        }
    }
}

$hostWriteCommands = [int](Require-Match -Text $outputText -Pattern 'host write commands\s*:\s*(\d+)' `
    -Message 'Could not find host write commands statistic in preset output.').Groups[1].Value
$hostReadCommands = [int](Require-Match -Text $outputText -Pattern 'host read commands\s*:\s*(\d+)' `
    -Message 'Could not find host read commands statistic in preset output.').Groups[1].Value
$mappedPages = [int](Require-Match -Text $outputText -Pattern 'mapped logical pages\s*:\s*(\d+)' `
    -Message 'Could not find mapped logical pages statistic in preset output.').Groups[1].Value

Require-Equal -Actual $hostWriteCommands -Expected $writeCommands.Count `
    -Message 'Unexpected number of sequential write commands reported by the emulator.'
Require-Equal -Actual $hostReadCommands -Expected $readPlans.Count `
    -Message 'Unexpected number of random read commands reported by the emulator.'
Require-Equal -Actual $mappedPages -Expected ($totalRangeLbas / $lbasPerWriteChunk) `
    -Message 'Unexpected number of mapped logical pages after the preset sequential write.'

Write-Host 'Sequential/random read preset passed.'
Write-Host "seed=$readSeed rangeLbas=0x$('{0:X}' -f $totalRangeLbas) writeCommands=$($writeCommands.Count) readCommands=$($readPlans.Count)"
foreach ($plan in $readPlans) {
    $bytes = $plan.LbaCount * 512
    Write-Host ("  {0,-9} slba=0x{1:X4} lbas={2,2} bytes={3,5}" -f $plan.Band, $plan.Slba, $plan.LbaCount, $bytes)
}
