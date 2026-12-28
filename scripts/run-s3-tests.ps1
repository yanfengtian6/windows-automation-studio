[CmdletBinding()]
param(
    [ValidateSet('x86','x64')][string[]]$Architecture = @('x86','x64'),
    [ValidateSet('Debug','Release')][string[]]$Configuration = @('Debug','Release'),
    [ValidateRange(1,2)][int]$Jobs = 2,
    [string]$RestartEvidence
)

& (Join-Path $PSScriptRoot 'run-s0-tests.ps1') -Architecture $Architecture -Configuration $Configuration -Jobs $Jobs
$s0 = $LASTEXITCODE
& (Join-Path $PSScriptRoot 'run-s1-tests.ps1') -Architecture $Architecture -Configuration $Configuration -Jobs $Jobs -Platform -RestartEvidence $RestartEvidence
$s3 = $LASTEXITCODE
if ($s0 -eq 1 -or $s3 -eq 1) { exit 1 }
if ($s0 -ne 0 -or $s3 -ne 0) { exit 2 }
exit 0
