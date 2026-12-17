[CmdletBinding()]
param(
    [Parameter(Mandatory)] [ValidateSet('5E','6','7B.2B','02A','7D.2')] [string] $Version,
    [Parameter(Mandatory)] [string] $Log
)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
$logPath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Log)
$ref = (Get-Content -LiteralPath (Join-Path $PSScriptRoot 'protected-references.json') -Raw |
    ConvertFrom-Json -AsHashtable)[$Version]
$source = if ($Version -eq '7D.2') { $root } else { Join-Path $PSScriptRoot "references/$Version" }
$files = if ($Version -eq '7D.2') {
    Get-ChildItem -LiteralPath (Join-Path $source 'src/core') -File -Recurse -Force
    Get-Item -LiteralPath ($ref.files.Keys | Where-Object { $_ -like 'src/plugin/*' } |
        ForEach-Object { Join-Path $source $_ })
} else {
    Get-ChildItem -LiteralPath $source -File -Recurse -Force
}
$paths = @($files | ForEach-Object { [IO.Path]::GetRelativePath($source, $_.FullName).Replace('\','/') })
if (!$paths.Count -or (Compare-Object @($ref.files.Keys) $paths -CaseSensitive)) {
    throw "Reference $Version file inventory mismatch"
}
# The four edited paths are doubly pinned. Check the reviewed B bytes
# before feeding the unmodified A copies through the original 7D.2 checks.
$reviewedB = Get-Content -Raw -LiteralPath (Join-Path $PSScriptRoot 'phase7e-reviewed.json') | ConvertFrom-Json -AsHashtable
if ($Version -eq '7D.2') {
    # Verify live files before tracing the exact frozen 7E.2 bytes through
    # every prior gate. The unchanged model header also builds the B oracle.
    $live = Get-Content -Raw -LiteralPath (Join-Path $PSScriptRoot 'phase7e5-reviewed.json') | ConvertFrom-Json -AsHashtable
    $expectedLive = @('src/core/SaturationBank.h','src/core/SaturationModels.h',
                      'src/plugin/Processor.cpp','src/plugin/SaturationDiagnostic.h')
    $baseline = Join-Path $PSScriptRoot 'references/7E.2'
    $savedB = @(Get-ChildItem -LiteralPath $baseline -File -Recurse -Force | ForEach-Object {
        [IO.Path]::GetRelativePath($baseline, $_.FullName).Replace('\','/')
    })
    if ((Compare-Object $expectedLive @($live.Keys) -CaseSensitive) -or
        (Compare-Object $expectedLive $savedB -CaseSensitive) -or
        $live['src/core/SaturationModels.h'] -cne $reviewedB['src/core/SaturationModels.h']) {
        throw 'Unexpected 7E.5 review inventory or model change'
    }
    $expectedB = @('src/core/SaturationBank.h','src/core/SaturationModels.h',
                   'src/plugin/SaturationClipboard.h','src/plugin/SaturationDiagnostic.h')
    $frozen = Join-Path $PSScriptRoot 'references/7D.5'
    $saved = @(Get-ChildItem -LiteralPath $frozen -File -Recurse -Force | ForEach-Object {
        [IO.Path]::GetRelativePath($frozen, $_.FullName).Replace('\','/')
    })
    if ((Compare-Object $expectedB @($reviewedB.Keys) -CaseSensitive) -or
        (Compare-Object $expectedB $saved -CaseSensitive)) { throw 'Unexpected 7E.2 review inventory' }
}
foreach ($path in $paths) {
    $file = Join-Path $source $path
    if ($Version -eq '7D.2' -and $live.ContainsKey($path)) {
        if ((Get-FileHash -LiteralPath $file).Hash.ToLowerInvariant() -cne $live[$path]) {
            throw "Phase 7E.5 reviewed SHA-256 mismatch for $path"
        }
        $file = Join-Path $baseline $path
    }
    if ($Version -eq '7D.2' -and $reviewedB.ContainsKey($path)) {
        if ((Get-FileHash -LiteralPath $file).Hash.ToLowerInvariant() -cne $reviewedB[$path]) {
            throw "Phase 7E.2 reviewed SHA-256 mismatch for $path"
        }
        $file = Join-Path $frozen $path
    }
    if ($Version -eq '7D.2' -and $path -ceq 'src/plugin/SaturationDiagnostic.h') {
        # Pin the complete reviewed 356e8fe header AND verify the original 7D.2 bytes.
        $bytes = [IO.File]::ReadAllBytes($file)
        $reviewed = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($bytes)).ToLowerInvariant()
        if ($reviewed -cne 'ce5ad2191085a1f12cf33d8a363c519352abf424701fc1fca14a61efbcd4aa38') {
            throw "Reference $Version reviewed A/B header SHA-256 mismatch for $path"
        }
        # Latin-1 maps bytes one-to-one. Undo only the literal LF-delimited identity edit in memory.
        $identity = @(
            '#if WFAW_SLOT_A'
            'inline constexpr char product[] = "WfaW Vibe Q A";'
            '#elif WFAW_SLOT_B'
            'inline constexpr char product[] = "WfaW Vibe Q B";'
            '#elif WFAW_SATURATION_CANDIDATES'
        ) -join "`n"
        $header = [Text.Encoding]::Latin1.GetString($bytes)
        $original = $header.Replace($identity, '#if WFAW_SATURATION_CANDIDATES')
        $digest = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData(
            [Text.Encoding]::Latin1.GetBytes($original))).ToLowerInvariant()
    } else {
        $digest = (Get-FileHash -LiteralPath $file).Hash.ToLowerInvariant()
    }
    if ($digest -cne $ref.files[$path]) { throw "Reference $Version SHA-256 mismatch for $path" }
}
"Phase $Version verified $($paths.Count) protected source files" >> $logPath
if ($Version -eq '7D.2') { return }
if ($Version -eq '5E') {
    "WFAW_PHASE5E_CORE=$(Join-Path $source 'src/core')" >> $env:GITHUB_ENV
    return
}

$juce = Join-Path $root '.deps/JUCE'
$revision = git -C $juce rev-parse HEAD
if ($LASTEXITCODE -ne 0 -or $revision -ne '654bdbc7a9db0dae90849b44abe91f339e9f0768') {
    throw 'Pinned JUCE checkout unavailable for reference rebuild'
}
$folder = Join-Path $env:RUNNER_TEMP "wfaw-reference-$Version"
if (Test-Path -LiteralPath $folder) { throw "Reference build directory already exists for $Version" }
Copy-Item -LiteralPath $source -Destination $folder -Recurse
"Phase $Version rebuilding its frozen source with JUCE $revision" >> $logPath
$target = if ($Version -eq '6') { 'WfaWVibeQ' } else { 'WfaWSaturationDiagnostic' }
Push-Location $folder
try {
    $options = @('-DBUILD_TESTING=OFF', "-DWFAW_JUCE_DIR=$juce")
    if ($Version -ne '6') { $options += '-DWFAW_SATURATION_DIAGNOSTIC=ON' }
    if ($Version -eq '02A') { $options += '-DWFAW_LIFECYCLE_TELEMETRY=ON' }
    cmake --preset windows-x64 @options 2>&1 | Tee-Object -Append $logPath
    if ($LASTEXITCODE) { throw "Reference $Version configure failed" }
    cmake --build --preset windows-x64 --parallel 2 --target "${target}_VST3" 2>&1 |
        Tee-Object -Append $logPath
    if ($LASTEXITCODE) { throw "Reference $Version build failed" }
} finally { Pop-Location }

$bundle = Join-Path $folder "build/windows-x64/${target}_artefacts/Release/VST3/$($ref.product).vst3"
$module = Join-Path $bundle "Contents/x86_64-win/$($ref.product).vst3"
$manifest = Join-Path $bundle 'Contents/Resources/moduleinfo.json'
foreach ($file in @($module, $manifest)) {
    if (!(Test-Path -LiteralPath $file -PathType Leaf) -or !(Get-Item -LiteralPath $file).Length) {
        throw "Reference $Version bundle missing $file"
    }
}
$moduleDigest = (Get-FileHash -LiteralPath $module).Hash.ToLowerInvariant()
"Phase $Version rebuilt module SHA-256 $moduleDigest (original $($ref.originalModuleSha256))" >> $logPath
"$($ref.variable)=$bundle" >> $env:GITHUB_ENV
