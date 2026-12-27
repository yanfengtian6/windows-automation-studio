[CmdletBinding()]
param(
    [ValidateSet('x86','x64')][string[]]$Architecture = @('x86','x64'),
    [ValidateSet('Debug','Release')][string[]]$Configuration = @('Debug','Release'),
    [ValidateRange(1,2)][int]$Jobs = 2
)

& (Join-Path $PSScriptRoot 'run-s1-tests.ps1') -Architecture $Architecture -Configuration $Configuration -Jobs $Jobs -Workflow
exit $LASTEXITCODE
