[CmdletBinding()]
param([switch] $IncludeReferences)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
$juce = Join-Path $root '.deps/JUCE'
$revision = git -C $root rev-parse HEAD
if ($LASTEXITCODE -or $revision -cne $env:GITHUB_SHA -or $revision -cnotmatch '^[a-f0-9]{40}$') {
    throw 'Packaging requires the exact public workflow commit'
}
$juceRevision = git -C $juce rev-parse HEAD
if ($LASTEXITCODE -or $juceRevision -cne $env:JUCE_REVISION -or $juceRevision -cnotmatch '^[a-f0-9]{40}$') {
    throw 'Packaging requires the pinned JUCE checkout'
}
$projectUrl = "https://github.com/$env:GITHUB_REPOSITORY"
$juceUrl = 'https://github.com/juce-framework/JUCE'
$projectZip = "$projectUrl/archive/$revision.zip"
$juceZip = "$juceUrl/archive/$juceRevision.zip"
foreach ($url in @($projectZip, $juceZip)) {
    $result = Invoke-WebRequest -Method Head -Uri $url -TimeoutSec 20 -MaximumRetryCount 1
    if ($result.StatusCode -ne 200) { throw "Public corresponding source is unavailable at $url" }
}

$source = @"
Corresponding Source under GNU AGPL version 3, section 6(d)

Project (exact workflow commit): $revision
$projectZip
Build and installation instructions: $projectUrl/blob/$revision/README.md
Build recipes: $projectUrl/blob/$revision/.github/workflows/phase7d3.yml
Reference build flags: $projectUrl/blob/$revision/ci/resolve-tape-reference.ps1

Pinned JUCE: $juceRevision
$juceZip

Both source archives are available at no charge. The project archive contains
the build scripts, the Airwindows code and the frozen source trees under
ci/references for the Phase 6, 7B.2B and Engineering 02A qualification binaries.
The JUCE archive contains the embedded VST3 SDK and other bundled libraries.
For build metadata matching the published commit, use a Git checkout at the
exact revision. This package was built by Actions run $env:GITHUB_RUN_ID,
attempt $env:GITHUB_RUN_ATTEMPT.
"@
$noticeFiles = [ordered]@{
    'AGPL-3.0.txt' = Join-Path $root 'LICENSE'
    'THIRD-PARTY-NOTICES.md' = Join-Path $root 'THIRD_PARTY_NOTICES.md'
    'AIRWINDOWS-LICENSE.txt' = Join-Path $root 'third_party/airwindows/AIRWINDOWS-LICENSE.txt'
    'AIRWINDOWS-UPSTREAM.json' = Join-Path $root 'third_party/airwindows/UPSTREAM.json'
    'JUCE-LICENSE.md' = Join-Path $juce 'LICENSE.md'
    'JUCE.spdx.json' = Join-Path $juce 'JUCE.spdx.json'
    'VST3-SDK-LICENSE.txt' = Join-Path $juce 'modules/juce_audio_processors_headless/format_types/VST3_SDK/LICENSE.txt'
    'zlib-LICENSE.txt' = Join-Path $juce 'modules/juce_core/zip/zlib/LICENSE'
    'HarfBuzz-COPYING.txt' = Join-Path $juce 'modules/juce_graphics/fonts/harfbuzz/COPYING'
    'SheenBidi-LICENSE.txt' = Join-Path $juce 'modules/juce_graphics/unicode/sheenbidi/LICENSE'
    'LunaSVG-LICENSE.txt' = Join-Path $juce 'modules/juce_graphics/drawables/lunasvg/LICENSE'
    'PlutoVG-LICENSE.txt' = Join-Path $juce 'modules/juce_graphics/drawables/lunasvg/plutovg/LICENSE'
    'libpng-LICENSE.txt' = Join-Path $juce 'modules/juce_graphics/image_formats/pnglib/LICENSE'
    'IJG-README.txt' = Join-Path $juce 'modules/juce_graphics/image_formats/jpglib/README'
    'libwebp-COPYING.txt' = Join-Path $juce 'modules/juce_graphics/image_formats/libwebp/COPYING'
    'libwebp-PATENTS.txt' = Join-Path $juce 'modules/juce_graphics/image_formats/libwebp/PATENTS'
}

function Write-Notices([string] $Directory) {
    New-Item -ItemType Directory -Path $Directory -Force | Out-Null
    foreach ($entry in $noticeFiles.GetEnumerator()) {
        if (!(Get-Item -LiteralPath $entry.Value).Length) { throw "Empty notice $($entry.Key)" }
        Copy-Item -LiteralPath $entry.Value -Destination (Join-Path $Directory $entry.Key)
    }
    Set-Content -LiteralPath (Join-Path $Directory 'SOURCE.txt') -Value $source -Encoding utf8
}

function Write-Hashes([string] $Directory, [string] $Destination) {
    Get-ChildItem -LiteralPath $Directory -Recurse -File | Sort-Object FullName | ForEach-Object {
        $relative = [IO.Path]::GetRelativePath($Directory, $_.FullName).Replace('\','/')
        "$((Get-FileHash -LiteralPath $_.FullName).Hash)  $relative"
    } | Set-Content -LiteralPath $Destination -Encoding utf8
}

$bundle = Get-Item -LiteralPath "$env:SATURATION_DIR/$env:PRODUCT.vst3"
$notices = Join-Path $bundle.FullName 'Contents/Resources/Notices'
Write-Notices $notices
$expected = @("Contents/x86_64-win/$env:PRODUCT.vst3", 'Contents/Resources/moduleinfo.json')
$expected += @($noticeFiles.Keys) + 'SOURCE.txt' | ForEach-Object { "Contents/Resources/Notices/$_" }
$actual = @(Get-ChildItem -LiteralPath $bundle.FullName -Recurse -File -Force | ForEach-Object {
    [IO.Path]::GetRelativePath($bundle.FullName, $_.FullName).Replace('\','/')
})
if ($actual.Count -ne 19 -or (Compare-Object $expected $actual -CaseSensitive)) {
    throw 'Unexpected 19-file diagnostic bundle inventory'
}
Write-Hashes $bundle.FullName 'out/logs/bundle.sha256'

$release = (New-Item -ItemType Directory -Path 'out/distribution').FullName
$name = "WfaW-Vibe-Q_Phase-7E.2_Win64_Release_$($revision.Substring(0,7))"
$archive = Join-Path $release "$name.zip"
Compress-Archive -LiteralPath $bundle.FullName -DestinationPath $archive
if ((Get-Item -LiteralPath $archive).Length -gt 12MB) { throw 'Diagnostic ZIP exceeds 12 MiB' }
Get-FileHash -LiteralPath $archive | Format-List | Out-File out/logs/package.sha256
Set-Content -LiteralPath (Join-Path $release 'SOURCE.txt') -Value $source -Encoding utf8
Write-Hashes $release (Join-Path $release 'SHA256SUMS')
"release=$name" >> $env:GITHUB_OUTPUT

if ($IncludeReferences) {
    $review = (New-Item -ItemType Directory -Path 'out/reference-review').FullName
    $payload = (New-Item -ItemType Directory -Path (Join-Path $env:RUNNER_TEMP 'wfaw-reference-review')).FullName
    $refs = (New-Item -ItemType Directory -Path (Join-Path $payload 'References')).FullName
    foreach ($reference in @($env:WFAW_PHASE6_VST3, $env:WFAW_PHASE7B2B_VST3, $env:WFAW_ENGINEERING02A_VST3)) {
        Copy-Item -LiteralPath $reference -Destination $refs -Recurse
    }
    foreach ($binary in @('phase6_vst3.exe','lifecycle_vst3.exe')) {
        Copy-Item -LiteralPath "$env:BUILD_DIR/Release/$binary" -Destination $payload
    }
    Write-Notices (Join-Path $payload 'Notices')
    Set-Content -LiteralPath (Join-Path $payload 'SOURCE.txt') -Value $source -Encoding utf8
    Write-Hashes $payload (Join-Path $payload 'SHA256SUMS')
    $referenceZip = Join-Path $review 'reference-review.zip'
    Compress-Archive -Path "$payload/*" -DestinationPath $referenceZip
    if ((Get-Item -LiteralPath $referenceZip).Length -gt 32MB) { throw 'Reference review ZIP exceeds 32 MiB' }
    Set-Content -LiteralPath (Join-Path $review 'SOURCE.txt') -Value $source -Encoding utf8
    Write-Hashes $review (Join-Path $review 'SHA256SUMS')
}

@"
### Corresponding Source for this run

- [Project source at the exact workflow commit]($projectZip)
- [Pinned JUCE source, including the VST3 SDK]($juceZip)

The downloadable packages also contain source directions and license notices.
"@ >> $env:GITHUB_STEP_SUMMARY
