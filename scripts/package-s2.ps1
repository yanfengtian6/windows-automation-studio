[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$S0Report,
    [Parameter(Mandatory)][string]$S2Report,
    [ValidateRange(1,2)][int]$Jobs = 2
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 's0-common.ps1')
$head = & git -C $S0Root rev-parse HEAD
if ($LASTEXITCODE -or (& git -C $S0Root status --porcelain)) { throw 'Package from a clean committed tree.' }
foreach ($suite in @(@('S0', $S0Report), @('S2', $S2Report))) {
    $record = Get-Content -LiteralPath $suite[1] -Raw | ConvertFrom-Json
    if ($record.acceptance -ne 'PASS' -or $record.gitHead -ne $head -or $record.sourceHasChanges -ne $false) {
        throw "$($suite[0]) report did not pass on the clean packaging commit."
    }
    foreach ($architecture in 'x86', 'x64') {
        foreach ($config in 'Debug', 'Release') {
            if (!($record.results | Where-Object { $_.name -eq 'build' -and $_.architecture -eq $architecture -and
                    $_.configuration -eq $config -and $_.status -eq 'PASS' })) {
                throw "$($suite[0]) report does not cover $architecture $config."
            }
        }
    }
    if ($suite[0] -eq 'S2' -and !($record.results | Where-Object { $_.name -eq 'workflow-notepad' -and $_.status -eq 'PASS' })) {
        throw 'The real application workflow is missing from the S2 report.'
    }
}

$version = 'v0.2.0'
$destination = Join-Path $S0Root "out\releases\$version\$($head.Substring(0, 12))"
$null = New-Item -ItemType Directory -Path $destination -Force
$artifacts = @(
    foreach ($architecture in 'x86', 'x64') {
        Invoke-S0Build -Architecture $architecture -Configuration Release -Jobs $Jobs | Out-Host
        $source = Join-Path $S0Root "out\$architecture\Release"
        $binaryDir = Join-Path $destination $architecture
        $null = New-Item -ItemType Directory -Path $binaryDir -Force
        foreach ($name in 'AutomationStudio.exe', 'AutomationAgent.exe', 'AutomationWorker.exe', 'AutomationMockTarget.exe') {
            $artifact = Get-Item -LiteralPath (Join-Path $source $name)
            if ($artifact.VersionInfo.ProductVersion -ne '0.2.0') { throw "Unexpected version in $($artifact.FullName)" }
            $target = Join-Path $binaryDir $name
            Copy-Item -LiteralPath $artifact.FullName -Destination $target -Force
            [ordered]@{
                path = "$architecture/$name"
                bytes = $artifact.Length
                sha256 = (Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash.ToLowerInvariant()
            }
        }
    }
)
Copy-Item -LiteralPath (Join-Path $S0Root 'README.md') -Destination $destination -Force
Copy-Item -LiteralPath (Join-Path $S0Root 'examples\mock-project.json') -Destination $destination -Force
foreach ($name in 'README.md', 'mock-project.json') {
    $artifact = Get-Item -LiteralPath (Join-Path $destination $name)
    $artifacts += [ordered]@{path = $name; bytes = $artifact.Length
        sha256 = (Get-FileHash -LiteralPath $artifact.FullName -Algorithm SHA256).Hash.ToLowerInvariant()}
}
Copy-Item -LiteralPath $S0Report -Destination (Join-Path $destination 's0-report.json') -Force
Copy-Item -LiteralPath $S2Report -Destination (Join-Path $destination 's2-report.json') -Force
[ordered]@{version = $version; gitHead = $head; artifacts = $artifacts} |
    ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $destination 'manifest.json') -Encoding UTF8
Write-Host "Candidate directory $destination"
