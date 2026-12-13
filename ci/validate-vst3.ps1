[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string] $BundleDirectory,
    [Parameter(Mandatory)] [string] $LogDirectory,
    [string] $ProductName = 'WfaW Vibe Q',
    [int] $ExpectedLatency = 0,
    [string] $NativeLatencyEvidence
)
$ErrorActionPreference = 'Stop'
$fileName = "$ProductName.vst3"
$bundle = (Resolve-Path -LiteralPath (Join-Path $BundleDirectory $fileName)).Path
$module = Join-Path $bundle "Contents/x86_64-win/$fileName"
$manifest = Join-Path $bundle 'Contents/Resources/moduleinfo.json'
foreach ($requiredFile in @($module, $manifest)) {
    if (!(Test-Path -LiteralPath $requiredFile -PathType Leaf) -or
        (Get-Item -LiteralPath $requiredFile).Length -eq 0) {
        throw "Incomplete VST3 bundle. Missing or empty: $requiredFile"
    }
}

$logPath = (New-Item -ItemType Directory -Force -Path $LogDirectory).FullName
$notices = Join-Path $bundle 'Contents/Resources/Notices'
New-Item -ItemType Directory -Path $notices -Force | Out-Null
$juce = Join-Path $PSScriptRoot '../.deps/JUCE'
Copy-Item -LiteralPath (Join-Path $juce 'LICENSE.md') -Destination (Join-Path $notices 'JUCE-LICENSE.md')
Copy-Item -LiteralPath (Join-Path $juce 'JUCE.spdx.json') -Destination $notices
Copy-Item -LiteralPath (Join-Path $juce 'modules/juce_audio_processors_headless/format_types/VST3_SDK/LICENSE.txt') -Destination (Join-Path $notices 'VST3-SDK-LICENSE.txt')
Get-FileHash -LiteralPath $module | Format-List | Out-File (Join-Path $logPath 'module-hash.txt')
# The release URL is public. The qualified SHA-256 below identifies the exact ZIP.
$assetUri = 'https://github.com/Tracktion/pluginval/releases/download/v1.0.4/pluginval_Windows.zip'
$archive = Join-Path $env:RUNNER_TEMP 'wfaw-pluginval-1.0.4.zip'
$validatorDir = Join-Path $env:RUNNER_TEMP 'wfaw-pluginval-1.0.4'
if (!(Test-Path -LiteralPath $archive -PathType Leaf)) {
    Invoke-WebRequest -Uri $assetUri -OutFile $archive -MaximumRetryCount 2 -RetryIntervalSec 4
}
if ((Get-Item -LiteralPath $archive).Length -ne 2408590) { throw 'Unexpected validator archive size' }
$validatorHash = Get-FileHash -LiteralPath $archive
$validatorHash | Format-List | Out-File (Join-Path $logPath 'pluginval-hash.txt')
if ($validatorHash.Hash -ne 'C08E61CE3B96DB41636F8EC7E76F4C7E2C13EBDAC7FA1B5A1F52B4F32EC715AB') {
    throw 'Unexpected pluginval v1.0.4 Windows SHA-256'
}
Expand-Archive -LiteralPath $archive -DestinationPath $validatorDir -Force
$validators = @(Get-ChildItem -LiteralPath $validatorDir -Filter pluginval.exe -Recurse -File)
if ($validators.Count -ne 1) { throw 'Expected one pluginval executable in the release archive' }

& $validators[0].FullName --strictness-level 5 --output-dir $logPath --validate $bundle 2>&1 |
    Tee-Object (Join-Path $logPath 'validation-console.txt')
if ($LASTEXITCODE -ne 0) { throw "pluginval failed with exit code $LASTEXITCODE" }
$validatorLog = Get-Content -LiteralPath (Join-Path $logPath 'validation-console.txt') -Raw
if ($validatorLog -notmatch '(?m)^SUCCESS\s*$' -or $validatorLog -notmatch '(?m)^Strictness level:\s*5\s*$') {
    throw 'Missing pluginval strictness 5 success'
}
if ($ExpectedLatency -eq 0) {
    if ($validatorLog -notmatch '(?m)^Reported latency:\s*0\s*$') {
        throw 'pluginval did not report zero latency for production'
    }
} else {
    # pluginval v1.0.4 prints the embedded host's cached latency before preparing
    # audio. The pinned project host measures both its VST3 latency query and
    # the impulse delay after preparation, including when bypassed.
    if (!$NativeLatencyEvidence) { throw 'Prepared VST3 latency evidence is required' }
    $result = Get-Content -LiteralPath $NativeLatencyEvidence -Raw
    $expected = "24 VST3-hosted diagnostic impulse cases matched $ExpectedLatency reported samples with auxiliary isolation"
    if (!$result.Contains($expected)) { throw "Prepared VST3 latency gate failed for $ExpectedLatency samples" }
    $expected | Set-Content -LiteralPath (Join-Path $logPath 'latency-evidence.txt')
}
