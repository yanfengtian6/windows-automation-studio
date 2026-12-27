[CmdletBinding()]
param(
    [ValidateSet('Debug','Release')][string[]]$Configuration = @('Debug','Release'),
    [ValidateRange(1,2)][int]$Jobs = 2
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 's0-common.ps1')
foreach ($config in $Configuration) {
    Invoke-S0Build -Architecture x86 -Configuration $config -Jobs $Jobs
}
