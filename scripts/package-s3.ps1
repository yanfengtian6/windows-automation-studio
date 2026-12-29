[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$S0Report,
    [Parameter(Mandatory)][string]$S3Report
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 's0-common.ps1')
$head = & git -C $S0Root rev-parse HEAD
if ($LASTEXITCODE -or (& git -C $S0Root status --porcelain)) { throw 'Package from a clean committed tree.' }
$reports = [ordered]@{'s0-report.json' = $S0Report; 's3-report.json' = $S3Report}
foreach ($entry in $reports.GetEnumerator()) {
    $record = Get-Content -LiteralPath $entry.Value -Raw | ConvertFrom-Json
    if ($record.acceptance -ne 'PASS' -or $record.gitHead -ne $head -or $record.sourceHasChanges -ne $false) {
        throw "$($entry.Key) did not pass on this clean commit."
    }
    foreach ($arch in 'x86','x64') {
        foreach ($config in 'Debug','Release') {
            if (!($record.results | Where-Object { $_.name -eq 'build' -and $_.architecture -eq $arch -and
                    $_.configuration -eq $config -and $_.status -eq 'PASS' })) {
                throw "$($entry.Key) does not cover $arch $config."
            }
        }
    }
}
$platform = Get-Content -LiteralPath $S3Report -Raw | ConvertFrom-Json
foreach ($case in 'tcp-client','workflow-notepad','platform-studio','platform-example') {
    if (!($platform.results | Where-Object { $_.name -eq $case -and $_.status -eq 'PASS' })) {
        throw "S3 report is missing a passing $case."
    }
}

$cmake = Get-Content -LiteralPath (Join-Path $S0Root 'CMakeLists.txt') -Raw
if ($cmake -notmatch '(?m)^project\(WindowsAutomationStudio VERSION (\d+\.\d+\.\d+)\s') {
    throw 'Cannot read the product version from CMakeLists.txt.'
}
$productVersion = $Matches[1]
$version = "v$productVersion"
$destination = Join-Path $S0Root "out\releases\$version\$($head.Substring(0, 12))"
$null = New-Item -ItemType Directory -Path $destination -Force
$artifacts = @(
    foreach ($arch in 'x86','x64') {
        $binaryDir = Join-Path $destination $arch
        $null = New-Item -ItemType Directory -Path $binaryDir -Force
        foreach ($name in 'AutomationStudio.exe','AutomationAgent.exe','AutomationWorker.exe','AutomationCLI.exe','AutomationMockTarget.exe') {
            $source = Get-Item -LiteralPath (Join-Path $S0Root "out\$arch\Release\$name")
            if ($source.VersionInfo.ProductVersion -ne $productVersion) { throw "Rerun S3 to refresh $($source.FullName)." }
            $target = Join-Path $binaryDir $name
            Copy-Item -LiteralPath $source.FullName -Destination $target -Force
            [ordered]@{path = "$arch/$name"; bytes = $source.Length
                sha256 = (Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash.ToLowerInvariant()}
        }
    }
)
$files = [ordered]@{
    'README.md' = (Join-Path $S0Root 'README.md')
    'USER-GUIDE.md' = (Join-Path $S0Root 'docs\USER-GUIDE.md')
    'mock-project.json' = (Join-Path $S0Root 'examples\mock-project.json')
    'platform-project.json' = (Join-Path $S0Root 'examples\platform-project.json')
    'TCP-PROTOCOL.md' = (Join-Path $S0Root 'docs\TCP-PROTOCOL.md')
}
foreach ($entry in $reports.GetEnumerator()) { $files[$entry.Key] = $entry.Value }
foreach ($entry in $files.GetEnumerator()) {
    $target = Join-Path $destination $entry.Key
    Copy-Item -LiteralPath $entry.Value -Destination $target -Force
    $artifacts += [ordered]@{path = $entry.Key; bytes = (Get-Item -LiteralPath $target).Length
        sha256 = (Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash.ToLowerInvariant()}
}
$restart = $platform.results | Where-Object name -eq 'windows-restart'
[ordered]@{version = $version; gitHead = $head; windowsRestart = $restart.status; artifacts = $artifacts} |
    ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $destination 'manifest.json') -Encoding UTF8

$checksums = foreach ($arch in 'x86','x64') {
    $name = "WindowsAutomationStudio-$version-windows-$arch.zip"
    $zip = Join-Path $destination $name
    $packageFiles = @(Get-ChildItem -LiteralPath (Join-Path $destination $arch) -File | Select-Object -ExpandProperty FullName)
    foreach ($file in 'USER-GUIDE.md','mock-project.json','platform-project.json') {
        $packageFiles += Join-Path $destination $file
    }
    Compress-Archive -LiteralPath $packageFiles -DestinationPath $zip -Force
    '{0}  {1}' -f (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash.ToLowerInvariant(), $name
}
$checksums | Set-Content -LiteralPath (Join-Path $destination 'SHA256SUMS.txt') -Encoding ASCII
Write-Host "Release directory $destination"
