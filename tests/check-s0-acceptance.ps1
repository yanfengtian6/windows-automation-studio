$ErrorActionPreference = 'Stop'
. (Join-Path (Split-Path -Parent $PSScriptRoot) 'scripts\s0-common.ps1')

$mandatory = [pscustomobject]@{ required = $true; status = 'PASS' }
$deferred = [pscustomobject]@{ required = $false; status = 'NOT_RUN' }
if ((Get-RequiredAcceptance @()) -ne 'INCOMPLETE') { throw 'An empty report passed acceptance.' }
if ((Get-RequiredAcceptance @($mandatory, $deferred)) -ne 'PASS') { throw 'Deferred case blocked acceptance.' }
$mandatory.status = 'NOT_RUN'
if ((Get-RequiredAcceptance @($mandatory, $deferred)) -ne 'INCOMPLETE') { throw 'Missing required case passed.' }
$deferred.status = 'FAIL'
if ((Get-RequiredAcceptance @($mandatory, $deferred)) -ne 'FAIL') { throw 'Actual failure was ignored.' }
'PASS'
